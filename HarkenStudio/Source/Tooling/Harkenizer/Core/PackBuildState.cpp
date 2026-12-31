#include "Tooling/Harkenizer/Core/PackBuildState.h"

#include "AssetPipeline/BuildSourceInputs.h"
#include "AssetPipeline/SourceFileState.h"
#include "AssetPipeline/PathUtils.h"
#include "ProjectSerializer.h"
#include "Components/VAction.h"
#include "Components/VEffect.h"
#include "Components/VMixNode.h"
#include "PlayablePropertyAuthoringV1.h"
#include "SoundSourceSemantics.h"
#include "Tooling/Harkenizer/Core/CanonicalRuntimeProjectAdapterPrivate.h"
#include "Tooling/Harkenizer/Core/CurrentWorldProjectAdapter.h"
#include "Tooling/Harkenizer/Core/PackBuildPlan.h"
#include "Tooling/Harkenizer/Core/SoundSourceDerivative.h"

#include <harken_pack/PackMedia.h>

#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>

namespace harken::studio {
namespace {

using ExportResult = ProjectPackExporter::ExportResult;
using BuildRecord = ProjectPackExporter::PackBuildRecord;

QString digest(const QJsonObject& object)
{
    return QString::fromLatin1(QCryptographicHash::hash(
        QJsonDocument(object).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
}

QString packMetadataPath(const QString& path)
{
    const QFileInfo file(path);
    return QDir::cleanPath(QDir(file.path()).filePath(file.completeBaseName() + QStringLiteral(".json")));
}

const QString& resourceFormatPrefix()
{
    static const QString prefix = QStringLiteral(HK_RUNTIME_MEDIA_MAGIC "/") + QString::number(HK_RUNTIME_MEDIA_VERSION)
        + QLatin1Char('/') + QString::number(HK_PACK_FORMAT_VERSION) + QLatin1Char('/');
    return prefix;
}

QString fileState(const QString& path)
{
    return QString::fromLatin1(packFileState(path).toHex());
}

bool matches(const QString& path, const QJsonValue& state)
{
    return !state.toString().isEmpty() && fileState(path) == state.toString();
}

QJsonObject withoutMediaGroups(QJsonObject fields)
{
    fields.remove(QStringLiteral("conversion"));
    fields.remove(QStringLiteral("mediaLoading"));
    return fields;
}

QString voiceLimitDigest(const build::VoiceLimitTable& limits)
{
    const auto bytes = build::EncodeVoiceLimits(limits);
    return QString::fromLatin1(QCryptographicHash::hash(
        QByteArrayView(bytes.data(), static_cast<qsizetype>(bytes.size())), QCryptographicHash::Sha256).toHex());
}

// Limits reach a Pack resolved for its platform, so they are tracked there
// instead of through the authored objects.
void removeVoiceLimits(QJsonObject& item)
{
    const auto componentsKey = QStringLiteral("components");
    const auto mixKey = QStringLiteral("mixnode");
    const auto propertiesKey = QStringLiteral("playableProperties");
    const auto overridesKey = QStringLiteral("platformOverrides");
    const auto limitKey = QStringLiteral("voiceLimit");
    auto components = item.value(componentsKey).toObject();
    auto mix = components.value(mixKey).toObject();
    mix.remove(limitKey);
    mix.remove(QStringLiteral("ignoreParentVoiceLimit"));
    if (components.contains(mixKey)) {
        components.insert(mixKey, mix);
        item.insert(componentsKey, components);
    }
    auto properties = item.value(propertiesKey).toObject();
    QJsonArray rows;
    for (const auto& value : properties.value(overridesKey).toArray()) {
        auto row = value.toObject();
        const bool onlyLimit = row.contains(limitKey) && row.size() == 3
            && row.value(QStringLiteral("presence")).toString().toULongLong(nullptr, 16) == 0;
        row.remove(limitKey);
        if (!onlyLimit) rows.append(row);
    }
    if (!properties.contains(overridesKey)) return;
    if (rows.isEmpty()) properties.remove(overridesKey);
    else properties.insert(overridesKey, rows);
    item.insert(propertiesKey, properties);
}

QJsonObject externalMediaState(const QJsonObject& previous, const QJsonObject& packs,
                               const QMap<QString, QJsonObject>& current)
{
    QJsonObject media;
    for (auto pack = packs.begin(); pack != packs.end(); ++pack) {
        const auto planned = current.value(pack.key());
        for (const auto& id : pack.value().toObject().value(QStringLiteral("externalMedia")).toArray()) {
            const auto mediaId = id.toString();
            auto row = media.value(mediaId).toObject();
            if (row.isEmpty()) {
                row = previous.value(mediaId).toObject();
                row.remove(QStringLiteral("packs"));
            }
            if (planned.contains(mediaId)) {
                const auto input = planned.value(mediaId).toObject();
                if (row.value(QStringLiteral("conversionKey")) != input.value(QStringLiteral("conversionKey"))
                    || row.value(QStringLiteral("path")) != input.value(QStringLiteral("path")))
                    row.remove(QStringLiteral("state"));
                row.insert(QStringLiteral("conversionKey"), input.value(QStringLiteral("conversionKey")));
                row.insert(QStringLiteral("path"), input.value(QStringLiteral("path")));
                if (input.contains(QStringLiteral("state"))) row.insert(QStringLiteral("state"), input.value(QStringLiteral("state")));
            }
            auto owners = row.value(QStringLiteral("packs")).toArray();
            owners.append(pack.key());
            row.insert(QStringLiteral("packs"), owners);
            media.insert(mediaId, row);
        }
    }
    return media;
}

}

PackBuildState::PackBuildState(std::shared_ptr<const ProjectBuildSnapshot> snapshot, const QByteArray& compiler)
    : snapshot_(std::move(snapshot)), compiler_(QString::fromLatin1(compiler.toHex()))
{
    cachePath_ = QDir(PathUtils::getDotCacheDir(snapshot_->media.projectRoot))
        .filePath(QStringLiteral("pack/builds.json"));
    QFile file(cachePath_);
    if (file.open(QIODevice::ReadOnly)) {
        const auto state = QJsonDocument::fromJson(file.readAll()).object();
        if (state.value(QStringLiteral("version")).toInt() == kPackBuildStateVersion) {
            legacyCleanup_ = false;
            targets_ = state.value(QStringLiteral("targets")).toObject();
            waveforms_ = state.value(QStringLiteral("waveforms")).toObject();
        }
    }
    persisted_ = targets_;
    persistedWaveforms_ = waveforms_;
}

void PackBuildState::select(const ProjectPackExporter::ExportOptions& options, const QString& outputDirectory)
{
    options_ = options;
    options_.packBuildState.reset();
    outputDirectory_ = QDir(outputDirectory).absolutePath();
    packs_ = targets_.value(outputDirectory_).toObject().value(QStringLiteral("packs")).toObject();
    selectedPackPaths_.clear();
    if (options_.buildPlan)
        for (const auto& unit : options_.buildPlan->units)
            selectedPackPaths_.insert(PackBuildPlanning::packFileName(unit.variant.language, unit.name, QStringLiteral(".bytes")));
    inputs_.clear();
    publicationInputs_.clear();
    metadataInputs_.clear();
    embeddedByPack_.clear();
    externalByPack_.clear();
    residentByPack_.clear();
    packMatches_.clear();
    packMetadataMatches_.clear();
    current_.clear();
    resources_.clear();
    discardedInputs_.clear();
    records_.clear();
    objectCount_ = mediaCount_ = residentMediaCount_ = actionCount_ = 0;
    inputsReady_ = false;
    reusable_ = false;
    writtenPaths_.clear();
    deriveInputs();
    for (auto pack = publicationInputs_.cbegin(); pack != publicationInputs_.cend(); ++pack) {
        savedPackMatches(pack.key());
        savedPackMetadataMatches(pack.key());
    }
}

void PackBuildState::deriveInputs(const QSet<QString>* successfulPaths)
{
    const auto& options = options_;
    reusable_ = !compiler_.isEmpty() && options.currentWorldOutputPath.isEmpty()
        && !options.resourceReuse && options.buildPlan && options.buildContext;
    if (!reusable_) return;
    reusable_ = options.buildPlan->diagnostics.empty();
    const auto& project = snapshot_->project;
    const auto* platform = ProjectPlatformSemantics::find(project.platforms, QUuid(options.platform));
    if (!platform) { reusable_ = false; return; }
    ProjectSerializer serializer;
    if (!serializer.prepareReferenceWrite(project)) { reusable_ = false; return; }
    const auto itemDigest = [&](const ProjectItem* item) {
        const auto cached = objectDigests_.constFind(item);
        if (cached != objectDigests_.cend()) return *cached;
        auto json = serializer.projectItemToJson(*item, false);
        if (json.isEmpty()) return QString();
        if (json.value(QStringLiteral("fieldGroups")).isObject()) {
            auto groups = json.value(QStringLiteral("fieldGroups")).toObject();
            groups.insert(QStringLiteral("shared"), withoutMediaGroups(groups.value(QStringLiteral("shared")).toObject()));
            auto overrides = groups.value(QStringLiteral("platforms")).toObject();
            for (const auto& id : overrides.keys()) {
                const auto fields = withoutMediaGroups(overrides.value(id).toObject());
                if (fields.isEmpty()) overrides.remove(id);
                else overrides.insert(id, fields);
            }
            if (overrides.isEmpty()) groups.remove(QStringLiteral("platforms"));
            else groups.insert(QStringLiteral("platforms"), overrides);
            json.insert(QStringLiteral("fieldGroups"), groups);
        }
        if (item->type == ProjectItem::Type::Sound) {
            auto components = json.value(QStringLiteral("components")).toObject();
            auto sound = components.value(QStringLiteral("sound")).toObject();
            sound.remove(QStringLiteral("sources"));
            components.insert(QStringLiteral("sound"), sound);
            json.insert(QStringLiteral("components"), components);
        }
        if (const auto* mix = item->comp<VMixNode>()) {
            QJsonObject effects;
            bool valid = true;
            const auto addEffects = [&](const EffectChainLedger& chain) {
                for (const auto& entry : chain.entries()) {
                    if (entry.mode == EffectMode::Custom) continue;
                    const auto* effect = EffectChainSemantics::resolve(entry, project);
                    if (!effect) { valid = false; continue; }
                    effects.insert(entry.effectGuid.toString(QUuid::WithoutBraces), effect->toJson());
                }
            };
            if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type)) {
                VisitAuthoredEffectChains(item->fieldGroups, [&](const auto& chain, auto) {
                    addEffects(chain);
                });
            } else {
                addEffects(mix->effects);
                for (const auto& [platform, chain] : mix->effectPlatforms)
                    addEffects(chain);
            }
            if (!valid) return QString();
            if (!effects.isEmpty()) json.insert(QStringLiteral("effectAssets"), effects);
        }
        removeVoiceLimits(json);
        json.remove(QStringLiteral("notes"));
        json.remove(QStringLiteral("color"));
        QJsonArray children;
        for (const auto& child : item->children())
            if (child) children.append(child->guid().toString(QUuid::WithoutBraces));
        json.insert(QStringLiteral("children"), children);
        const auto fingerprint = digest(json);
        objectDigests_.insert(item, fingerprint);
        return fingerprint;
    };
    QJsonObject globals;
    QSet<const ProjectItem*> visited;
    QSet<harken::studio::types::ObjectId> objects, actions;
    QSet<QString> media;
    const auto visit = [&](const auto& self, const ProjectItem* item) -> void {
        if (!item || visited.contains(item)) return;
        visited.insert(item);
        if (item->type == ProjectItem::Type::Bus || item->type == ProjectItem::Type::Variable
            || item->type == ProjectItem::Type::Attenuation
            || item->type == ProjectItem::Type::Effect) {
            const auto fingerprint = itemDigest(item);
            if (fingerprint.isEmpty()) reusable_ = false;
            globals.insert(objectIdString(item->runtimeId()), fingerprint);
            objects.insert(item->runtimeId());
        }
        const auto* mix = item->type == ProjectItem::Type::Layer ? item->comp<VMixNode>() : nullptr;
        if (mix && !mix->bindings.isEmpty()) {
            globals.insert(objectIdString(item->runtimeId()), mix->bindings.toJson());
            objects.insert(item->runtimeId());
        }
        for (const auto& child : item->children()) self(self, child.get());
    };
    if (!successfulPaths) {
        visit(visit, project.root.get());
        for (const auto* binding : project.allFileBindings()) visit(visit, binding->rootItem.get());
    }
    QJsonObject common{
        {QStringLiteral("compiler"), compiler_},
        {QStringLiteral("project"), project.projectId},
        {QStringLiteral("platform"), platform->toJson()},
        {QStringLiteral("sampleRate"), project.sampleRate},
        {QStringLiteral("channels"), static_cast<int>(project.channelConfig)}};
    const auto publicationCommon = digest(common);
    common.insert(QStringLiteral("packMetadata"), project.buildExportPackMetadata);
    common.insert(QStringLiteral("waveforms"), project.buildExportWaveforms);
    if (project.buildExportWaveforms)
        common.insert(QStringLiteral("waveformDirectory"), options.waveformOutputDir.isEmpty()
            ? project.buildWaveformOutputDir : options.waveformOutputDir);
    const auto commonDigest = digest(common);
    QJsonObject unitInputs, publicationUnits;
    BuildRecord init;
    init.packName = QStringLiteral("Init");
    init.unitKey = QStringLiteral("Init");
    init.source = BuildRecord::Source::Init;
    init.outputPath = QDir(outputDirectory_).filePath(QStringLiteral("Init.bytes"));
    records_.push_back(init);
    for (const auto& unit : options.buildPlan->units) {
        const auto path = PackBuildPlanning::packFileName(unit.variant.language, unit.name, QStringLiteral(".bytes"));
        if (successfulPaths && !successfulPaths->contains(path)) continue;
        if (!successfulPaths && options.cancelCheck && options.cancelCheck()) { reusable_ = false; return; }
        QJsonObject definitions, sources, references, embedded, external;
        build::VoiceLimitTable voiceLimits;
        bool valid = true;
        bool hasSteps = false;
        QUuid objectGuid;
        const auto addMember = [&](const ActionClosureMember& member) {
            const auto* item = options.buildContext->closures->findObject(member.guid);
            if (!item) { valid = false; return; }
            if (item->type == ProjectItem::Type::Action) {
                actions.insert(member.stableId);
                const auto* action = item->comp<VAction>();
                if (action && !action->steps.empty()) hasSteps = true;
                if (!unit.grouped && member.stableId == unit.actionStableIds.front()) objectGuid = item->guid();
            } else {
                objects.insert(member.stableId);
            }
            for (; item && item->type != ProjectItem::Type::None; item = item->parent()) {
                if (item->type != ProjectItem::Type::Action) objects.insert(item->runtimeId());
                const auto fingerprint = itemDigest(item);
                valid = valid && !fingerprint.isEmpty();
                definitions.insert(objectIdString(item->runtimeId()), fingerprint);
            }
        };
        PackResidentMedia resident;
        for (const auto& variant : options.buildPlan->variants) {
            if (variant.variant != unit.variant
                || std::find(unit.actionStableIds.begin(), unit.actionStableIds.end(), variant.actionStableId)
                    == unit.actionStableIds.end()) continue;
            valid = valid && variant.closure.ready() && variant.capability.permitted();
            for (const auto* members : {&variant.closure.actions, &variant.closure.objects, &variant.closure.controlObjects})
                for (const auto& member : *members) addMember(member);
            for (const auto* entries : {&variant.closure.media, &variant.closure.controlMedia}) {
                for (const auto& entry : *entries) {
                    const auto sound = objectIdString(entry.soundStableId);
                    media.insert(entry.artifactId);
                    const auto ref = variant.mediaReferences.constFind(entry.soundStableId);
                    if (ref == variant.mediaReferences.cend()) { valid = false; continue; }
                    auto reference = ref->toJson();
                    if (ref->location == PackMediaLocation::SeparateMediaFile)
                        reference.insert(QStringLiteral("externalPath"), externalMediaPath(*ref));
                    sources.insert(sound + QLatin1Char('/') + entry.sourceEntryId.toString(QUuid::WithoutBraces), reference);
                    if (entries != &variant.closure.media) continue;
                    if (const auto* item = project.registry().item(authoringUuid(entry.soundStableId)))
                        voiceLimits.sounds.emplace(entry.soundStableId, voiceLimitRules(*item, platform->id));
                    if (ref->readMode == PackMediaReadMode::Resident) resident.emplace(ref->mediaId, ref->location);
                    auto packageReference = reference;
                    packageReference.remove(QStringLiteral("conversionKey"));
                    packageReference.remove(QStringLiteral("externalPath"));
                    references.insert(sound, packageReference);
                    if (ref->location == PackMediaLocation::SeparateMediaFile)
                        external.insert(ref->mediaId, QJsonObject{
                            {QStringLiteral("conversionKey"), ref->conversionKey},
                            {QStringLiteral("path"), reference.value(QStringLiteral("externalPath"))}});
                    else
                        embedded.insert(ref->mediaId, ref->conversionKey);
                }
            }
        }
        const auto key = unit.grouped ? QStringLiteral("g:") + unit.artifactKey
            : QStringLiteral("a:") + objectIdString(unit.actionStableIds.front());
        QJsonObject identity{
            {QStringLiteral("common"), commonDigest}, {QStringLiteral("key"), key},
            {QStringLiteral("language"), unit.variant.language},
            {QStringLiteral("definitions"), definitions}, {QStringLiteral("sources"), sources},
            {QStringLiteral("voiceLimits"), voiceLimitDigest(voiceLimits)}};
        const auto input = valid ? digest(identity) : QString();
        unitInputs.insert(path, input);
        identity.insert(QStringLiteral("common"), publicationCommon);
        identity.insert(QStringLiteral("sources"), references);
        identity.insert(QStringLiteral("embeddedMedia"), embedded);
        const auto publicationInput = valid ? digest(identity) : QString();
        publicationUnits.insert(path, publicationInput);
        if (hasSteps) {
            residentMediaCount_ += static_cast<int>(resident.size());
            if (!resident.empty()) residentByPack_.insert(path, std::move(resident));
            inputs_.insert(path, input);
            publicationInputs_.insert(path, publicationInput);
            embeddedByPack_.insert(path, embedded);
            externalByPack_.insert(path, external);
        }
        BuildRecord record;
        record.packName = unit.name;
        record.objectGuid = objectGuid;
        record.source = unit.grouped ? BuildRecord::Source::Group : BuildRecord::Source::Action;
        record.outputPath = QDir(outputDirectory_).filePath(path);
        record.language = unit.variant.language;
        record.unitKey = key;
        record.omitted = !hasSteps;
        if (record.omitted)
            record.warnings.append(unit.grouped
                ? QStringLiteral("Pack group has no Actions with steps; nothing to pack")
                : QStringLiteral("Action has no steps; nothing to pack"));
        records_.push_back(std::move(record));
        reusable_ = reusable_ && valid;
    }
    if (!successfulPaths) {
        QJsonObject initIdentity{
            {QStringLiteral("common"), commonDigest}, {QStringLiteral("globals"), globals},
            {QStringLiteral("units"), unitInputs}, {QStringLiteral("partial"), options.updateSelectedOnly},
            {QStringLiteral("language"), options.language},
            {QStringLiteral("defaultLanguage"), project.defaultLanguage},
            {QStringLiteral("globalMaxVoiceInstances"), project.globalMaxVoiceInstancesFor(platform->id)}};
        inputs_.insert(QStringLiteral("Init.bytes"), digest(initIdentity));
        initIdentity.insert(QStringLiteral("common"), publicationCommon);
        initIdentity.insert(QStringLiteral("units"), publicationUnits);
        publicationInputs_.insert(QStringLiteral("Init.bytes"), digest(initIdentity));
    }
    for (auto& record : records_) {
        record.platform = options.platform;
        record.platformName = platform->name;
        record.basePlatform = platform->basePlatform;
        record.platformDefinition = platform->toJson();
    }
    objectCount_ = objects.size();
    mediaCount_ = media.size();
    actionCount_ = actions.size();
    inputsReady_ = true;
    reusable_ = reusable_ && !successfulPaths;
}

bool PackBuildState::savedPackMatches(const QString& path) const
{
    const auto found = packMatches_.constFind(path);
    if (found != packMatches_.cend()) return *found;
    const auto current = matches(QDir(outputDirectory_).filePath(path),
        packs_.value(path).toObject().value(QStringLiteral("state")));
    packMatches_.insert(path, current);
    return current;
}

bool PackBuildState::savedPackMetadataMatches(const QString& path) const
{
    const auto found = packMetadataMatches_.constFind(path);
    if (found != packMetadataMatches_.cend()) return *found;
    const auto current = matches(QDir(outputDirectory_).filePath(packMetadataPath(path)),
        packs_.value(path).toObject().value(QStringLiteral("packMetadataState")));
    packMetadataMatches_.insert(path, current);
    return current;
}

bool PackBuildState::isCurrent(const QString& path) const
{
    const auto found = current_.constFind(path);
    if (found != current_.cend()) return *found;
    const auto check = [&] {
        const auto input = inputs_.value(path);
        const auto row = packs_.value(path).toObject();
        if (input.isEmpty() || row.value(QStringLiteral("input")).toString() != input) return false;
        if (row.value(QStringLiteral("publicationMetadataInput")).toString().isEmpty()) return false;
        if (!row.value(QStringLiteral("media")).isArray()) return false;
        if (!savedPackMatches(path)
            || !savedPackMetadataMatches(path)) return false;
        for (const auto& waveform : row.value(QStringLiteral("waveforms")).toArray())
            if (!isWaveformCurrent(path, waveform.toString())) return false;
        const auto external = externalByPack_.value(path);
        for (auto it = external.begin(); it != external.end(); ++it) {
            const auto media = it.value().toObject();
            if (!isExternalMediaCurrent(it.key(), media.value(QStringLiteral("path")).toString(),
                    media.value(QStringLiteral("conversionKey")).toString())) return false;
        }
        return true;
    };
    const auto current = check();
    current_.insert(path, current);
    return current;
}

bool PackBuildState::isPackBinaryCurrent(const QString& path) const
{
    const auto input = publicationInputs_.value(path);
    if (input.isEmpty()) return false;
    return packs_.value(path).toObject().value(QStringLiteral("publicationInput")).toString() == input
        && savedPackMatches(path)
        && (options_.updateSelectedOnly || isCurrent(path) || !resourceFingerprint(path).isEmpty());
}

QJsonObject PackBuildState::previousExternalMedia(const QString& id) const
{
    return targets_.value(outputDirectory_).toObject()
        .value(QStringLiteral("externalMedia")).toObject().value(id).toObject();
}

QString PackBuildState::externalMediaPath(const PackMediaReference& reference) const
{
    const auto desired = reference.externalPath();
    const auto row = previousExternalMedia(reference.mediaId);
    const auto previous = row.value(QStringLiteral("path")).toString();
    if (previous == desired || QFileInfo(previous).path() != QFileInfo(desired).path()
        || QFileInfo(previous).completeBaseName() != reference.mediaId) return desired;
    for (const auto& owner : row.value(QStringLiteral("packs")).toArray())
        if (!selectedPackPaths_.contains(owner.toString())) return previous;
    return desired;
}

bool PackBuildState::isExternalMediaCurrent(const QString& id, const QString& path, const QString& key) const
{
    const auto previous = previousExternalMedia(id);
    return previous.value(QStringLiteral("conversionKey")).toString() == key
        && previous.value(QStringLiteral("path")).toString() == path
        && matches(QDir(outputDirectory_).filePath(path), previous.value(QStringLiteral("state")));
}

bool PackBuildState::isWaveformCurrent(const QString& packPath, const QString& waveformPath) const
{
    const auto path = QDir::cleanPath(QFileInfo(QDir(outputDirectory_).filePath(packPath))
        .dir().filePath(waveformPath));
    const auto expected = waveforms_.value(path).toString();
    if (expected.isEmpty()) return false;
    auto found = waveformStates_.constFind(path);
    if (found == waveformStates_.cend()) {
        const auto current = fileState(path);
        found = waveformStates_.insert(path, current == expected ? current : QString());
    }
    return *found == expected;
}

void PackBuildState::recordWaveformOutput(const QString& absolutePath)
{
    const auto path = QDir::cleanPath(absolutePath);
    const auto state = fileState(path);
    waveforms_.insert(path, state);
    waveformStates_.insert(path, state);
}

void PackBuildState::applyCounts(ExportResult& result) const
{
    if (!inputsReady_) return;
    result.objectCount = objectCount_;
    result.mediaCount = mediaCount_;
    result.residentMediaCount = residentMediaCount_;
    result.actionCount = actionCount_;
}

void PackBuildState::planPack(const QString& path, const QJsonObject& metadata, bool writePack, bool writeMetadata)
{
    metadataInputs_.insert(path, digest(metadata));
    if (writePack) writtenPaths_.insert(path);
    if (writeMetadata) writtenPaths_.insert(packMetadataPath(path));
}

QJsonObject PackBuildState::publicationPlan() const
{
    QJsonObject packages, media;
    for (auto it = publicationInputs_.cbegin(); it != publicationInputs_.cend(); ++it) {
        const auto& packPath = it.key();
        const auto& fingerprint = it.value();
        if (fingerprint.isEmpty()) continue;
        const bool selectedInit = options_.updateSelectedOnly && packPath == QStringLiteral("Init.bytes");
        if (selectedInit && !metadataInputs_.contains(packPath)) continue;
        const auto previousMetadata = packs_.value(packPath).toObject().value(QStringLiteral("publicationMetadataInput")).toString();
        const auto metadataInput = metadataInputs_.value(packPath, previousMetadata);
        const auto external = externalByPack_.value(packPath);
        QJsonObject pack{
            {QStringLiteral("input"), fingerprint},
            {QStringLiteral("needsWrite"), writtenPaths_.contains(packPath)},
            {QStringLiteral("companion"), QJsonObject{
                {QStringLiteral("path"), packMetadataPath(packPath)},
                {QStringLiteral("input"), metadataInput},
                {QStringLiteral("needsWrite"), writtenPaths_.contains(packMetadataPath(packPath))}}},
            {QStringLiteral("embeddedMedia"), embeddedByPack_.value(packPath)},
            {QStringLiteral("externalMedia"), QJsonArray::fromStringList(external.keys())}};
        QJsonArray paths;
        for (auto entry = external.begin(); entry != external.end(); ++entry) {
            auto row = media.value(entry.key()).toObject();
            if (row.isEmpty()) {
                row = entry.value().toObject();
                row.insert(QStringLiteral("needsWrite"), !isExternalMediaCurrent(entry.key(),
                    row.value(QStringLiteral("path")).toString(), row.value(QStringLiteral("conversionKey")).toString()));
            }
            auto owners = row.value(QStringLiteral("packs")).toArray();
            owners.append(packPath);
            row.insert(QStringLiteral("packs"), owners);
            media.insert(entry.key(), row);
            if (snapshot_->project.buildExportPackMetadata)
                paths.append(row.value(QStringLiteral("path")));
        }
        if (!paths.isEmpty()) pack.insert(QStringLiteral("media"), paths);
        packages.insert(packPath, pack);
    }
    return {{QStringLiteral("packs"), packages}, {QStringLiteral("externalMedia"), media}};
}

bool PackBuildState::restore(ExportResult* result, std::vector<BuildRecord>* records) const
{
    if (!inputsReady_ || !reusable_ || !result || !records || (options_.cancelCheck && options_.cancelCheck())) return false;
    for (auto it = inputs_.cbegin(); it != inputs_.cend(); ++it)
        if (!isCurrent(it.key())) return false;
    ExportResult restored;
    auto restoredRecords = records_;
    restored.outputPath = outputDirectory_;
    applyCounts(restored);
    for (auto& record : restoredRecords) {
        record.success = true;
        record.skipped = true;
        record.elapsedMs = 0;
        if (record.omitted) continue;
        const QFileInfo file(record.outputPath);
        record.fileSize = file.size();
        PackArtifactMetadata artifact;
        artifact.unitKey = record.unitKey;
        artifact.platform = record.platform;
        artifact.language = record.language;
        artifact.packName = record.packName;
        artifact.outputPath = record.outputPath;
        artifact.bytes = record.fileSize;
        artifact.version = HK_PACK_FORMAT_VERSION;
        artifact.modified = file.lastModified();
        restored.artifacts.append(artifact);
        restored.fileSize += record.fileSize;
        if (!options_.updateSelectedOnly || record.source != BuildRecord::Source::Init)
            ++restored.skippedPackCount;
        const auto path = QDir(outputDirectory_).relativeFilePath(record.outputPath);
        const auto row = packs_.value(path).toObject();
        const auto media = row.value(QStringLiteral("media")).toArray();
        const auto resident = residentByPack_.constFind(path);
        if (resident != residentByPack_.cend())
            restored.residentMediaBytes += PackBuildPlanning::residentMediaBytes(media, *resident);
        for (const auto& value : media) {
            auto entry = value.toObject();
            entry.insert(QStringLiteral("pack"), path);
            restored.media.append(entry);
        }
        QJsonArray waveforms;
        for (const auto& path : row.value(QStringLiteral("waveforms")).toArray())
            waveforms.append(QJsonObject{{QStringLiteral("file"), path}});
        QJsonArray externalPaths;
        for (const auto& item : externalByPack_.value(path))
            externalPaths.append(item.toObject().value(QStringLiteral("path")));
        restored.outputs.append(QJsonObject{{QStringLiteral("path"), path},
            {QStringLiteral("externalMedia"), externalPaths},
            {QStringLiteral("key"), record.unitKey},
            {QStringLiteral("media"), media},
            {QStringLiteral("packMetadata"), QJsonObject{{QStringLiteral("waveforms"), waveforms}}}});
    }
    if (options_.updateSelectedOnly)
        std::erase_if(restoredRecords, [](const auto& record) { return record.source == BuildRecord::Source::Init; });
    for (const auto& record : restoredRecords)
        restored.warnings.append(record.warnings);
    restored.success = true;
    *result = std::move(restored);
    *records = std::move(restoredRecords);
    return true;
}

QString PackBuildState::resourceFingerprint(const QString& path) const
{
    const auto fingerprint = packs_.value(path).toObject().value(QStringLiteral("resourceFingerprint")).toString();
    const auto& format = resourceFormatPrefix();
    if (!fingerprint.startsWith(format) || !savedPackMatches(path) || !savedPackMetadataMatches(path))
        return {};
    return fingerprint.mid(format.size());
}

std::optional<QJsonArray> PackBuildState::mediaResults(const QString& path) const
{
    const auto media = packs_.value(path).toObject().value(QStringLiteral("media"));
    if (!media.isArray() || !savedPackMatches(path) || !savedPackMetadataMatches(path))
        return std::nullopt;
    return media.toArray();
}

void PackBuildState::setResourceFingerprint(const QString& path, const QString& fingerprint)
{
    resources_.insert(path, resourceFormatPrefix() + fingerprint);
}

void PackBuildState::discardInputs(const QString& path)
{
    discardedInputs_.insert(path);
}

void PackBuildState::save(const ExportResult& result, const std::vector<BuildRecord>& records)
{
    if (!inputsReady_ && !result.canceled && !result.outputs.isEmpty()) {
        QSet<QString> successfulPaths;
        if (!result.success)
            for (const auto& output : result.outputs)
                successfulPaths.insert(output.toObject().value(QStringLiteral("path")).toString());
        deriveInputs(result.success ? nullptr : &successfulPaths);
    }
    const QDir directory(outputDirectory_);
    QMap<QString, QJsonObject> committedMedia;
    for (const auto& value : result.outputs) {
        const auto output = value.toObject();
        const auto path = output.value(QStringLiteral("path")).toString();
        const auto previous = packs_.value(path).toObject();
        QJsonObject row;
        const bool hasNewPlan = publicationInputs_.contains(path) && !publicationInputs_.value(path).isEmpty()
            && !(path == QStringLiteral("Init.bytes") && (!result.success
                || (options_.updateSelectedOnly && !metadataInputs_.contains(path))));
        if (hasNewPlan) {
            row.insert(QStringLiteral("publicationInput"), publicationInputs_.value(path));
            row.insert(QStringLiteral("publicationMetadataInput"), metadataInputs_.value(path,
                previous.value(QStringLiteral("publicationMetadataInput")).toString()));
            auto media = externalByPack_.value(path);
            for (auto it = media.begin(); it != media.end(); ++it) {
                auto external = it.value().toObject();
                external.insert(QStringLiteral("state"), fileState(directory.filePath(external.value(QStringLiteral("path")).toString())));
                it.value() = external;
            }
            if (!media.isEmpty())
                row.insert(QStringLiteral("externalMedia"), QJsonArray::fromStringList(media.keys()));
            committedMedia.insert(path, media);
        } else {
            for (const auto& name : {QStringLiteral("publicationInput"), QStringLiteral("publicationMetadataInput"), QStringLiteral("externalMedia")})
                if (previous.contains(name)) row.insert(name, previous.value(name));
        }
        row.insert(QStringLiteral("key"), output.value(QStringLiteral("key")));
        row.insert(QStringLiteral("media"), output.value(QStringLiteral("media")));
        row.insert(QStringLiteral("state"), fileState(directory.filePath(path)));
        const bool unchanged = previous.value(QStringLiteral("state")) == row.value(QStringLiteral("state"));
        row.insert(QStringLiteral("input"), path == QStringLiteral("Init.bytes") && !result.success
            ? QString() : inputs_.value(path, inputsReady_ || unchanged
                ? previous.value(QStringLiteral("input")).toString() : QString()));
        row.insert(QStringLiteral("packMetadataState"), fileState(directory.filePath(packMetadataPath(path))));
        const auto fingerprint = resources_.value(path,
            unchanged
                ? previous.value(QStringLiteral("resourceFingerprint")).toString() : QString());
        if (!fingerprint.isEmpty()) row.insert(QStringLiteral("resourceFingerprint"), fingerprint);
        QJsonArray waveforms;
        for (const auto& value : output.value(QStringLiteral("packMetadata")).toObject().value(QStringLiteral("waveforms")).toArray()) {
            const auto file = value.toObject().value(QStringLiteral("file")).toString();
            if (!waveforms.contains(file)) waveforms.append(file);
        }
        if (!waveforms.isEmpty()) row.insert(QStringLiteral("waveforms"), waveforms);
        if (discardedInputs_.contains(path)) {
            row.remove(QStringLiteral("input"));
            row.remove(QStringLiteral("publicationInput"));
        }
        packs_.insert(path, row);
    }
    for (const auto& record : records) {
        if (record.success && !record.omitted) continue;
        const auto path = directory.relativeFilePath(record.outputPath);
        if (!packs_.contains(path)) continue;
        const auto external = packs_.value(path).toObject().value(QStringLiteral("externalMedia")).toArray();
        QJsonObject row;
        if (!external.isEmpty()) row.insert(QStringLiteral("externalMedia"), external);
        packs_.insert(path, row);
    }
    auto target = targets_.value(outputDirectory_).toObject();
    target.insert(QStringLiteral("platform"), options_.platform);
    target.insert(QStringLiteral("packs"), packs_);
    const auto media = externalMediaState(target.value(QStringLiteral("externalMedia")).toObject(), packs_, committedMedia);
    if (media.isEmpty()) target.remove(QStringLiteral("externalMedia"));
    else target.insert(QStringLiteral("externalMedia"), media);
    targets_.insert(outputDirectory_, target);
}

ProjectPackExporter::RedundantExportScope PackBuildState::redundantExportScope(
    const QString& outputRoot, const QStringList& selectedPlatformIds) const
{
    const auto& project = snapshot_->project;
    auto scope = ProjectPackExporter::redundantExportScope(outputRoot, project, selectedPlatformIds);
    const QDir root(outputRoot);
    const auto rootPath = root.absolutePath();
    QStringList currentDirectories;
    for (const auto& platform : project.platforms)
        currentDirectories.append(ProjectPackExporter::platformOutputDir(rootPath, platform));
    for (auto target = targets_.constBegin(); target != targets_.constEnd(); ++target) {
        if (!QDir::isAbsolutePath(target.key())) continue;
        const QFileInfo recorded(QDir::cleanPath(target.key()));
        const auto parent = recorded.absolutePath();
        if (parent.compare(rootPath, Qt::CaseInsensitive) != 0 || !PathUtils::isSamePath(parent, rootPath)
            || recorded.isSymLink())
            continue;
        auto directory = root.filePath(recorded.fileName());
        const auto current = std::find_if(currentDirectories.cbegin(), currentDirectories.cend(), [&](const auto& path) {
            return path.compare(directory, Qt::CaseInsensitive) == 0 && PathUtils::isSamePath(path, directory);
        });
        if (current == currentDirectories.cend())
            scope.obsoleteTargets.insert(target.key(), directory);
        else
            directory = *current;
        scope.recordedPackPaths[directory].append(target.value().toObject().value(QStringLiteral("packs")).toObject().keys());
    }
    scope.recordedWaveformPaths = waveforms_.keys();
    return scope;
}

void PackBuildState::retainOutputs(const QStringList& obsoleteTargets,
                                   const QMap<QString, QJsonArray>& outputs)
{
    for (const auto& target : obsoleteTargets)
        targets_.remove(target);
    for (auto target = outputs.cbegin(); target != outputs.cend(); ++target) {
        auto state = targets_.value(target.key()).toObject();
        auto packs = state.value(QStringLiteral("packs")).toObject();
        QSet<QString> paths;
        for (const auto& output : target.value()) paths.insert(output.toObject().value(QStringLiteral("path")).toString());
        for (const auto& path : packs.keys())
            if (!paths.contains(path)) packs.remove(path);
        state.insert(QStringLiteral("packs"), packs);
        if (state.contains(QStringLiteral("externalMedia"))) {
            const auto media = externalMediaState(state.value(QStringLiteral("externalMedia")).toObject(), packs, {});
            if (media.isEmpty()) state.remove(QStringLiteral("externalMedia"));
            else state.insert(QStringLiteral("externalMedia"), media);
        }
        targets_.insert(target.key(), state);
    }
}

bool PackBuildState::flush()
{
    if (targets_ == persisted_ && waveforms_ == persistedWaveforms_) return true;
    for (const auto& path : targets_.keys())
        if (!QDir(path).exists()) targets_.remove(path);
    for (const auto& path : waveforms_.keys())
        if (!QFileInfo::exists(path)) waveforms_.remove(path);
    if (!QDir().mkpath(QFileInfo(cachePath_).absolutePath())) return false;
    QJsonObject state{{QStringLiteral("version"), kPackBuildStateVersion}, {QStringLiteral("targets"), targets_}};
    if (!waveforms_.isEmpty()) state.insert(QStringLiteral("waveforms"), waveforms_);
    const auto bytes = QJsonDocument(state).toJson(QJsonDocument::Compact);
    QSaveFile file(cachePath_);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) return false;
    persisted_ = targets_;
    persistedWaveforms_ = waveforms_;
    return true;
}

void PackBuildState::prune() const
{
    const auto& snapshot = *snapshot_;
    QSet<QString> liveFiles;
    QSet<const ProjectItem*> visited;
    const auto visit = [&](const auto& self, const ProjectItem* item) -> void {
        if (!item || visited.contains(item)) return;
        visited.insert(item);
        if (const auto* sound = item->comp<VSound>()) {
            QStringList languages = sound->distinguishLanguage ? snapshot.project.projectLanguages : QStringList{QString()};
            for (const auto& platform : snapshot.media.platforms) {
                for (const auto& language : languages) {
                    const auto* set = SoundSourceSemantics::sourceSet(*sound, language);
                    if (!set) continue;
                    for (const auto& entry : set->entries) {
                        const auto input = snapshot.media.inspectRequest(
                            item->guid(), entry.sourceId, platform.id);
                        if (!input) continue;
                        const auto source = SoundSourceSemantics::authoredView(entry, &input->asset);
                        const auto key = SoundSourceDerivative::cacheKey(input->asset.contentHash, source,
                            sound->scheduleOffsetSec, input->conversion, input->asset.metadata);
                        liveFiles.insert(mediaArtifactFileName(key));
                    }
                }
            }
        }
        for (const auto& child : item->children()) self(self, child.get());
    };
    visit(visit, snapshot.project.root.get());
    for (const auto* binding : snapshot.project.allFileBindings()) visit(visit, binding->rootItem.get());
    const QDir cache(PathUtils::getDotCacheDir(snapshot.media.projectRoot));
    const QDir conversions(cache.filePath(QStringLiteral("pack/media")));
    const QStringList legacyFilters{QStringLiteral("*.pcm"), QStringLiteral("*.pcm.??????"),
                                    QStringLiteral("*.vcm"), QStringLiteral("*.vcm.??????")};
    for (const auto& file : conversions.entryInfoList(QDir::Files)) {
        const auto key = file.baseName();
        const auto id = QUuid::fromString(key);
        if (!liveFiles.contains(file.fileName()) &&
            ((!id.isNull() && id.toString(QUuid::WithoutBraces) == key) || QDir::match(legacyFilters, file.fileName())) &&
            !QFile::remove(file.absoluteFilePath()))
            qWarning().noquote() << QStringLiteral("Could not remove unused Pack media: %1").arg(file.absoluteFilePath());
    }
    if (!legacyCleanup_) return;
    for (const auto& legacy : {QStringLiteral("pack/targets"), QStringLiteral("pack-build"),
            QStringLiteral("pack-inputs"), QStringLiteral("media/pack-derivatives")}) {
        const auto path = cache.filePath(legacy);
        const QFileInfo info(path);
        if (info.isDir() && !info.isSymLink() && !QDir(path).removeRecursively())
            qWarning().noquote() << QStringLiteral("Could not remove obsolete Pack cache: %1").arg(path);
    }
    for (const auto& legacy : {QStringLiteral("pack/sources.json"), QStringLiteral("pack-artifacts.json")}) {
        QFile file(cache.filePath(legacy));
        if (file.exists() && !file.remove())
            qWarning().noquote() << QStringLiteral("Could not remove obsolete Pack cache: %1").arg(file.fileName());
    }
    QDirIterator waveforms(PathUtils::getWaveformCacheDir(snapshot.media.projectRoot),
        {QStringLiteral("*.vkd.source.json")}, QDir::Files, QDirIterator::Subdirectories);
    while (waveforms.hasNext()) {
        const auto path = waveforms.next();
        if (!QFile::remove(path))
            qWarning().noquote() << QStringLiteral("Could not remove obsolete waveform state: %1").arg(path);
    }
}

}

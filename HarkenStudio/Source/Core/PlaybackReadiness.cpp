#include "PlaybackReadiness.h"

#include "ActionClosureSemantics.h"
#include "AssetPipeline/AssetImporter.h"
#include "AssetPipeline/AssetRegistry.h"
#include "AssetPipeline/MediaPool.h"
#include "AssetPipeline/PathUtils.h"
#include "AudioEngine.h"
#include "Components/VAudio.h"
#include "LanguageContextService.h"
#include "LogService.h"
#include "PlatformContextService.h"
#include "PreviewMediaModeService.h"
#include "ProjectManager.h"
#include "ReferenceSlotResolution.h"
#include "SoundSourceEditing.h"
#include "SoundSourceSemantics.h"
#include "RuntimeBridge/PreviewBridge.h"
#include "Tooling/Harkenizer/Core/SoundSourceDerivative.h"

#include <QDir>
#include <QFileInfo>

#include <algorithm>
#include <utility>

namespace harken::studio {
namespace {

ProjectPlatformId currentPlatform()
{
    return PlatformContextService::instance().context().primary;
}

QString previewLanguage(const ProjectItem& sound)
{
    return SoundSourceEditing::previewLanguage(sound, LanguageContextService::instance().language());
}

RuntimeSyncCoordinator& coordinator()
{
    return AudioEngine::instance().runtimeSyncCoordinator();
}

}

std::optional<bridge::SoundDesc> describeRuntimeSound(
    const ProjectItem& sound, types::ObjectId parentRuntimeId,
    const FieldGroupEffectiveSnapshot& snapshot)
{
    const auto* audio = sound.comp<VAudio>();
    const auto effective = snapshot.definitions.find(toFieldGroupGuid(sound.guid()));
    if (!audio || effective == snapshot.definitions.end())
        return std::nullopt;
    const auto& rating = effective->second.spatialRating;
    bridge::SoundDesc desc;
    desc.objectId = sound.runtimeId();
    desc.parentObjectId = parentRuntimeId;
    desc.name = sound.name();
    desc.soundId = desc.objectId;
    desc.sourceId = SoundSourceEditing::activeSourceId(sound, currentPlatform(), previewLanguage(sound));
    desc.loopCount = audio->loopCount;
    desc.spatialized3D = rating.spatialIs3DEnabled;
    if (!project_schema::IsNull(rating.spatialAttenuationRef))
        desc.attenuationId = snapshot.objects.at(rating.spatialAttenuationRef)->runtimeId();
    return desc;
}

PlaybackReadiness::PlaybackReadiness(ProjectManager& projects)
    : projects_(projects)
{
    auto& assets = AssetRegistry::instance();
    for (const auto changed : {&AssetRegistry::assetModified, &AssetRegistry::assetRegistered,
                               &AssetRegistry::assetUnregistered})
        connect(&assets, changed, this, &PlaybackReadiness::recheckSource, Qt::QueuedConnection);
    connect(&projects, &ProjectManager::projectClosed, this, &PlaybackReadiness::clear);
    connect(&projects, &ProjectManager::itemMoved, this, [this] { recheckConversions(); });
    connect(&projects, &ProjectManager::itemDeleted, this, [this](ProjectItem* item) {
        if (item) forget(*item);
    });
    connect(&projects, &ProjectManager::itemPropertyChanged, this,
            [this](ProjectItem* item, const QString& property) {
        if (!item) return;
        if (property == QStringLiteral("sources")) {
            recheckSounds({&item, 1});
        } else if (item->type == ProjectItem::Type::Conversion
            || property == QStringLiteral("fieldGroups")
            || property == QStringLiteral("pasteProperties")) {
            recheckConversions();
        }
    });
}

// These services are built on ProjectManager and cannot be reached while it is
// still being constructed.
void PlaybackReadiness::bindContext()
{
    if (contextBound_) return;
    contextBound_ = true;
    connect(&PreviewMediaModeService::instance(), &PreviewMediaModeService::modeChanged,
            this, &PlaybackReadiness::recheckAll);
    connect(&PlatformContextService::instance(), &PlatformContextService::contextChanged,
            this, &PlaybackReadiness::recheckAll);
    connect(&MediaPool::instance(), &MediaPool::mediaHotSwapped,
            this, &PlaybackReadiness::recheckSource, Qt::QueuedConnection);
}

PlaybackReadiness::Requirement PlaybackReadiness::require(const ProjectItem& target)
{
    const auto barrier = [] { return AudioEngine::instance().currentWorldPlaybackBarrier(); };
    const auto* project = projects_.currentProject();
    if (!project || projects_.isClosing())
        return {barrier(), {}};
    bindContext();
    const auto request = [&] {
        return Request{target.runtimeId(), coordinator().currentAuthoringRevision(), generation_};
    };
    if (satisfied_ == request())
        return {barrier(), satisfiedSounds_};

    const auto closure = ActionClosureSemantics::playbackContentReferences(
        *project, target.runtimeId(), currentPlatform());
    QSet<types::ObjectId> sounds;
    bool published = true;
    bool available = true;
    const auto conversions = conversionSnapshot();
    for (const auto& object : closure.objects) {
        if (object.type != ProjectItem::Type::Sound) continue;
        const auto* sound = projects_.findItemByRuntimeStableId(object.stableId);
        if (!sound) continue;
        sounds.insert(object.stableId);
        const auto before = entries_.value(object.stableId).revision;
        updateIdentity(*sound, conversions, Files::Examine);
        if (entries_.value(object.stableId).revision == 0) prepare(*sound);
        const auto after = entries_.value(object.stableId).revision;
        published &= after == before;
        available &= after != 0;
    }
    reportInvalidated();
    if (!published) coordinator().markCurrentWorldMutation();
    satisfiedSounds_ = sounds;
    satisfied_.reset();
    // An unavailable Sound may recover without any project event, so ask again next time.
    if (available) satisfied_ = request();
    return {barrier(), sounds};
}

bool PlaybackReadiness::collect(const FieldGroupEffectiveSnapshot& snapshot,
                                MediaPreparation& preparation, QString* error)
{
    if (!snapshot.ok()) {
        if (error && !snapshot.diagnostics.empty())
            *error = snapshot.diagnostics.front().message;
        return false;
    }
    bindContext();
    preparation = {};
    const auto conversions = conversionSnapshot();
    for (const auto& [guid, item] : snapshot.objects) {
        if (item->type != ProjectItem::Type::Sound) continue;
        auto& revision = preparation.contentRevisions[item->runtimeId()];
        const auto* source = SoundSourceEditing::activeSource(*item, currentPlatform(), previewLanguage(*item));
        if (!source) continue;
        const auto* asset = AssetRegistry::instance().getAsset(source->sourceId);
        const QFileInfo file(asset ? asset->absolutePath : QString{});
        preparation.sources.push_back({source->sourceId, asset ? asset->absolutePath : QString{},
            asset ? asset->contentHash : QString{}, asset != nullptr,
            file.isFile(), file.size(), file.lastModified().toMSecsSinceEpoch()});
        const auto binding = describeRuntimeSound(*item, {}, snapshot);
        updateIdentity(*item, conversions, Files::Examine);
        const auto& entry = entries_[item->runtimeId()];
        if (entry.revision == 0 && !entry.identity.conversion) prepare(*item);
        if (!asset || !binding || entry.revision == 0) continue;
        revision = entry.revision;
        preparation.sounds.push_back({*binding, asset->absolutePath, {}});
        preparation.sounds.back().media = entry.media;
    }
    // Publication is already under way; listeners must not re-enter it.
    if (!invalidated_.isEmpty())
        QMetaObject::invokeMethod(this, &PlaybackReadiness::reportInvalidated, Qt::QueuedConnection);
    return true;
}

void PlaybackReadiness::recheckSource(uint32_t sourceId)
{
    const auto* project = projects_.currentProject();
    if (!project || projects_.isClosing()) return;
    std::vector<ProjectItem*> active;
    bool referenced = false;
    for (auto* item : ProjectPlatformSemantics::referenceOwners(*project)) {
        const auto* sound = item->comp<VSound>();
        if (!sound) continue;
        const auto sets = SoundSourceSemantics::sourceSets(sound->sources);
        if (std::none_of(sets.begin(), sets.end(), [&](const auto* set) {
                return std::any_of(set->entries.begin(), set->entries.end(),
                    [&](const auto& entry) { return entry.sourceId == sourceId; });
            })) continue;
        referenced = true;
        if (SoundSourceEditing::activeSourceId(*item, currentPlatform(), previewLanguage(*item)) == sourceId)
            active.push_back(item);
    }
    if (!referenced) return;
    recheck(active, Files::Examine);
    // A refreshed file is also the user's way to retry a project version that failed.
    if (coordinator().barrier(coordinator().currentAuthoringRevision()).state
        == RuntimeSyncCoordinator::RevisionBarrierState::Failed)
        coordinator().markCurrentWorldMutation();
}

void PlaybackReadiness::recheckSounds(std::span<ProjectItem* const> sounds)
{
    if (projects_.currentProject() && !projects_.isClosing()) recheck(sounds, Files::Examine);
}

void PlaybackReadiness::recheckConversions()
{
    if (!entries_.isEmpty() && PreviewMediaModeService::instance().mode() == PreviewMediaMode::Converted)
        recheck(trackedSounds(), Files::Known);
}

void PlaybackReadiness::recheckAll()
{
    recheck(trackedSounds(), Files::Examine);
}

std::vector<ProjectItem*> PlaybackReadiness::trackedSounds() const
{
    std::vector<ProjectItem*> sounds;
    if (!projects_.currentProject() || projects_.isClosing()) return sounds;
    sounds.reserve(static_cast<size_t>(entries_.size()));
    for (auto it = entries_.cbegin(); it != entries_.cend(); ++it)
        if (auto* item = projects_.findItemByRuntimeStableId(it.key())) sounds.push_back(item);
    return sounds;
}

void PlaybackReadiness::recheck(std::span<ProjectItem* const> sounds, Files files)
{
    ++generation_;
    // A Sound without an entry never reached a publication, so there is nothing to compare.
    // Returning early also matters: the platform service reports changes while it is still
    // being created and must not be used from here at that point.
    std::vector<const ProjectItem*> tracked;
    for (const auto* sound : sounds)
        if (entries_.contains(sound->runtimeId())) tracked.push_back(sound);
    if (tracked.empty()) return;
    const auto conversions = conversionSnapshot();
    bool changed = false;
    for (const auto* sound : tracked) {
        const bool wasPlayable = entries_.value(sound->runtimeId()).revision != 0;
        if (!updateIdentity(*sound, conversions, files)) continue;
        // Converted media that was never requested is absent from the project version either way.
        changed |= wasPlayable || !entries_.value(sound->runtimeId()).identity.conversion;
    }
    if (changed) coordinator().markCurrentWorldMutation();
    reportInvalidated();
}

void PlaybackReadiness::reportInvalidated()
{
    if (const auto invalidated = std::exchange(invalidated_, {}); !invalidated.isEmpty())
        emit soundsInvalidated(invalidated);
}

void PlaybackReadiness::forget(const ProjectItem& root)
{
    ++generation_;
    entries_.remove(root.runtimeId());
    for (const auto& child : root.children()) forget(*child);
}

void PlaybackReadiness::clear()
{
    ++generation_;
    entries_.clear();
    contents_.clear();
    invalidated_.clear();
    satisfied_.reset();
    satisfiedSounds_.clear();
}

PlaybackReadiness::SharedSnapshot PlaybackReadiness::conversionSnapshot() const
{
    const auto* project = projects_.currentProject();
    return project && PreviewMediaModeService::instance().mode() == PreviewMediaMode::Converted
        ? std::make_shared<const FieldGroupEffectiveSnapshot>(buildFieldGroupEffectiveSnapshot(
              *project, toFieldGroupScope(currentWorldPlatformScope(PlatformContextService::instance().context()))))
        : nullptr;
}

PlaybackReadiness::Identity PlaybackReadiness::identify(
    const ProjectItem& sound, const SharedSnapshot& conversions, Files files)
{
    Identity identity;
    identity.platform = currentPlatform();
    const auto* component = sound.comp<VSound>();
    const auto* source = SoundSourceEditing::activeSource(sound, identity.platform, previewLanguage(sound));
    if (!component || !source) return identity;
    identity.source = *source;
    identity.source.name.clear();
    identity.scheduleOffsetSec = component->scheduleOffsetSec;
    const auto* asset = AssetRegistry::instance().getAsset(source->sourceId);
    if (!asset) return identity;
    identity.contentHash = contentHash(*asset, files);
    if (!conversions) return identity;
    if (const auto snapshot = captureConversion(
            ReferenceSlotResolution::buildResolutionScope(&sound, conversions), &identity.error))
        identity.conversion = resolveConversion(*snapshot, *asset, &identity.error);
    return identity;
}

// The file stamp and the registry's own hash only say whether the content has to be
// looked at again. Either can move first: the registry refreshes files after a delay,
// and a replaced file can keep its size and time.
QString PlaybackReadiness::contentHash(const AssetInfo& asset, Files files)
{
    const auto known = contents_.constFind(asset.absolutePath);
    const bool registryUnchanged = known != contents_.cend() && known->registryHash == asset.contentHash;
    if (files == Files::Known && registryUnchanged) return known->hash;
    const QFileInfo file(asset.absolutePath);
    if (!file.isFile()) {
        contents_.remove(asset.absolutePath);
        return {};
    }
    const auto size = file.size();
    const auto modified = file.lastModified();
    if (registryUnchanged && known->size == size && known->modifiedMs == modified.toMSecsSinceEpoch())
        return known->hash;
    const bool registryIsCurrent = !registryUnchanged && !asset.contentHash.isEmpty()
        && asset.metadata.fileSize == static_cast<uint64_t>(size)
        && asset.lastModified == static_cast<uint64_t>(modified.toSecsSinceEpoch());
    const QString hash = registryIsCurrent
        ? asset.contentHash : AssetImporter::computeContentHash(asset.absolutePath);
    contents_.insert(asset.absolutePath, {size, modified.toMSecsSinceEpoch(), asset.contentHash, hash});
    return hash;
}

bool PlaybackReadiness::updateIdentity(
    const ProjectItem& sound, const SharedSnapshot& conversions, Files files)
{
    auto identity = identify(sound, conversions, files);
    const auto known = entries_.find(sound.runtimeId());
    if (known != entries_.end() && known->identity == identity) return false;
    if (known != entries_.end() && known->revision != 0)
        invalidated_.insert(sound.runtimeId());
    entries_.insert(sound.runtimeId(), {std::move(identity), 0, {}});
    return true;
}

void PlaybackReadiness::prepare(const ProjectItem& sound)
{
    auto& entry = entries_[sound.runtimeId()];
    const auto& identity = entry.identity;
    if (identity.source.sourceId == 0) return;
    QString error = identity.error;
    const auto* asset = AssetRegistry::instance().getAsset(identity.source.sourceId);
    if (asset && identity.playable()) {
        const auto root = QFileInfo(projects_.currentProject()->projectPath).absolutePath();
        const auto artifact = SoundSourceDerivative::materialize(asset->absolutePath, identity.source,
            identity.scheduleOffsetSec, identity.platform,
            QDir(PathUtils::getDotCacheDir(root)).filePath(QStringLiteral("pack/media")),
            identity.conversion, &error);
        if (auto media = artifact ? bridge::preparePreviewMedia(*artifact, &error) : std::nullopt) {
            entry.revision = media->contentRevision;
            entry.media = std::make_shared<const bridge::PreparedPreviewMedia>(std::move(*media));
            return;
        }
    }
    LogService::logWarning(LogCategory::RuntimeSync,
        QStringLiteral("Sound '%1' is unavailable for preview: %2").arg(sound.name(),
            error.isEmpty() ? QStringLiteral("source media is unavailable") : error));
}

}

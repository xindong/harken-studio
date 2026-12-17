#include "FieldGroupProjectAdapter.h"
#include "Tooling/Harkenizer/Core/CanonicalRuntimeProjectAdapterPrivate.h"
#include "FieldGroupEditing.h"
#include "FieldGroupDerivedView.h"

#include "ProjectManager.h"
#include "Tooling/Harkenizer/Core/ProjectLoaderPrivate.h"
#include "ProjectInstance.h"
#include "AssetPipeline/SourceFileSystem.h"
#include "AuthoringPolicy.h"
#include "ProjectLanguageSemantics.h"
#include "Tooling/Harkenizer/Core/CanonicalRuntimeProjectAdapter.h"
#include "AssetPipeline/AssetImporter.h"
#include "AssetPipeline/AssetRegistry.h"
#include "AssetPipeline/MediaPool.h"
#include "AssetPipeline/PathUtils.h"
#include "AttenuationStore.h"
#include "BindingContract.h"
#include "AudioEngine.h"
#include "BusPlacementRules.h"
#include "BusRouteGraph.h"
#include "BucketFolderStore.h"
#include "FolderSaveState.h"
#include "ProjectItemSaveState.h"
#include "PhysicalFolderOperations.h"
#include "PhysicalFolderReferenceEdits.h"
#include "RuntimeSyncCoordinator.h"
#include "HubClient/HubIntake.h"
#include "GridSemantics.h"
#include "ContainerBehaviorSemantics.h"
#include "IntegrityScanner.h"
#include "TransitionSemantics.h"
#include "MigrationManager.h"
#include "ProjectContract.h"
#include "ProjectDataPolicy.h"
#include "ProjectDocument.h"
#include "ProjectSaveSnapshot.h"
#include "ProjectSavePlan.h"
#include "ProjectTransaction.h"
#include "ProjectUpgradeMessages.h"
#include "ProjectUserData.h"
#include "NameValidator.h"
#include "DetachedItemBuilder.h"
#include "ObjectRegistry.h"
#include "PlayablePropertyAuthoringV1.h"
#include "PlaybackReferenceValidation.h"
#include "Tooling/Harkenizer/Core/ProjectPackExporter.h"
#include "PackGenerationRecord.h"
#include "PackArtifactCache.h"
#include "ProjectIndex.h"
#include "PropertyEditSession.h"
#include "ReferenceSlotResolution.h"
#include "TemplateApplyService.h"
#include "Core/LogService.h"
#include "UndoCommands.h"
#include "Components/VAttenuation.h"
#include "Components/VConversion.h"
#include "ConversionDefaults.h"
#include "Components/VAudio.h"
#include "Components/VMixNode.h"
#include "Components/VSpatial.h"
#include "Components/VBus.h"
#include "Components/VAction.h"
#include "Components/VSelection.h"
#include "Components/VVariable.h"
#include "Components/VSound.h"
#include "LanguageContextService.h"
#include "PlatformContextService.h"
#include "SoundSourceEditing.h"
#include "SoundSourceSemantics.h"
#include "Components/VTrack.h"
#include "Components/VSegment.h"
#include "Timeline/TimelineCoordinates.h"
#include "Timeline/TimelineEditing.h"
#include "ActionStepUtils.h"
#include "HarkenMath.h"
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QTimer>
#include <QThread>
#include <QTemporaryDir>
#include <QUuid>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSet>
#include <cmath>

#include <algorithm>
#include <array>
#include <functional>
#include <iterator>
#include <limits>
#include <unordered_map>
#include <utility>

namespace harken::studio {

ProjectItem* findItemByObjectIDInProject(ProjectData* project, uint32_t objectID);
std::vector<ProjectItem*> findItemsByObjectIDInProject(
    ProjectData* project, std::span<const uint32_t> objectIDs);
ProjectItem* findItemByGuidInProject(ProjectData* project, const QUuid& guid);
void applyStepsList(uint32_t objectID, const std::vector<VActionStep>& target);

namespace {

bool copyDirectoryTree(const QString& sourcePath, const QString& destinationPath)
{
    QDir source(sourcePath);
    if (!source.exists()) return true;
    if (!QDir().mkpath(destinationPath)) return false;

    const QFileInfoList entries = source.entryInfoList(
        QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
    for (const QFileInfo& entry : entries) {
        const QString destination = QDir(destinationPath).filePath(entry.fileName());
        if (entry.isDir()) {
            if (!copyDirectoryTree(entry.absoluteFilePath(), destination)) return false;
        } else if (!QFile::copy(entry.absoluteFilePath(), destination)) {
            return false;
        }
    }
    return true;
}

QJsonObject createPackDocument(const QString& filePath, const QString& type,
                              const QString& id, const QString& projectId,
                              const QJsonObject& content, const QJsonObject& originalHeader,
                              ProjectSaveSnapshot* snapshot)
{
    return snapshot ? snapshot->createDocument(filePath, type, id, projectId, content, originalHeader)
                    : ProjectDocument::create(type, id, projectId, content, originalHeader);
}

bool writePackFile(const QString& filePath, const QJsonObject& document,
                   ProjectSaveSnapshot* snapshot)
{
    if (snapshot) {
        const auto result = snapshot->prepareDocument(filePath, document);
        if (result != ProjectSaveSnapshot::WriteResult::Physical)
            return result == ProjectSaveSnapshot::WriteResult::Stored;
    }
    const QByteArray bytes = QJsonDocument(document).toJson(QJsonDocument::Indented);
    constexpr int kMaxAttempts = 3;
    constexpr int kRetryDelayMs = 50;
    for (int attempt = 1; attempt <= kMaxAttempts; ++attempt) {
        if (snapshot) {
            QFile output(filePath);
            if (output.open(QIODevice::WriteOnly | QIODevice::Text)
                && output.write(bytes) == bytes.size() && output.flush())
                return true;
        } else {
            QSaveFile output(filePath);
            if (output.open(QIODevice::WriteOnly | QIODevice::Text)
                && output.write(bytes) == bytes.size() && output.commit())
                return true;
        }
        if (attempt < kMaxAttempts)
            QThread::msleep(kRetryDelayMs);
    }
    return false;
}

QString normalizedFolderName(const QString& name)
{
    QString normalized = name.trimmed();
    while (normalized.endsWith(QChar('.')))
        normalized.chop(1);
    return normalized;
}

void clampProjectSourceFades(ProjectData& project, uint32_t sourceId = 0)
{
    for (auto* item : ProjectPlatformSemantics::referenceOwners(project)) {
        auto* sound = item->comp<VSound>();
        if (!sound) continue;
        bool changed = false;
        for (auto* set : SoundSourceSemantics::sourceSets(sound->sources)) {
            for (auto& source : set->entries) {
                if (sourceId != 0 && source.sourceId != sourceId) continue;
                changed |= SoundSourceSemantics::clampFadesToAsset(
                    source, AssetRegistry::instance().getAsset(source.sourceId));
            }
        }
        if (!changed) continue;
        item->markDirty();
        emit ProjectManager::instance().itemPropertyChanged(item, QStringLiteral("sources"));
    }
}

QString folderNameKey(const QString& name)
{
    return normalizedFolderName(name).toCaseFolded();
}

void startupTrace(const QString& message)
{
    if (!qEnvironmentVariableIsSet("HARKEN_STARTUP_TRACE"))
        return;
    QDir().mkpath(QStringLiteral(".temp"));
    QFile f(QStringLiteral(".temp/editor_startup_trace.log"));
    if (!f.open(QIODevice::Append | QIODevice::Text))
        return;
    const QString line = QStringLiteral("%1 %2\n")
        .arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs), message);
    f.write(line.toUtf8());
}

QString legacyAudioSourcesDirName()
{
    return QStringLiteral("Original") + QStringLiteral("s");
}

QString legacyCacheDirName()
{
    return QStringLiteral("Ca") + QStringLiteral("che");
}

void migrateWaveformCachesToDotCache(const QString& projectRoot)
{
    const QString audioSourcesDir = QDir(projectRoot).filePath(
        QString::fromLatin1(PathUtils::AUDIO_SOURCES_DIR));
    if (!QDir(audioSourcesDir).exists())
        return;

    QDirIterator it(audioSourcesDir,
                    QStringList{ QStringLiteral("*.vkd") },
                    QDir::Files,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QString oldVkdPath = it.filePath();
        QString audioPath = oldVkdPath;
        audioPath.chop(QStringLiteral(".vkd").size());

        if (!QFileInfo::exists(audioPath)) {
            QFile::remove(oldVkdPath);
            continue;
        }

        const QString relativeAudioPath = PathUtils::toRelativePath(audioPath, audioSourcesDir);
        const QString newVkdPath = QDir(PathUtils::getWaveformCacheDir(projectRoot))
            .filePath(relativeAudioPath + QStringLiteral(".vkd"));
        QDir().mkpath(QFileInfo(newVkdPath).absolutePath());

        if (QFileInfo::exists(newVkdPath)) {
            QFile::remove(oldVkdPath);
        } else if (!QFile::rename(oldVkdPath, newVkdPath)) {
            qWarning() << "[ProjectManager] Failed to migrate waveform cache:"
                       << oldVkdPath << "->" << newVkdPath;
        }
    }
}

void migrateAudioSourceLayout(const QString& projectRoot)
{
    QDir projectDir(projectRoot);
    const QString legacyAudioDirName = legacyAudioSourcesDirName();
    const QString audioSourcesDirName = QString::fromLatin1(PathUtils::AUDIO_SOURCES_DIR);

    const QString legacyAudioDir = projectDir.filePath(legacyAudioDirName);
    const QString audioSourcesDir = projectDir.filePath(audioSourcesDirName);
    if (QDir(legacyAudioDir).exists() && !QDir(audioSourcesDir).exists()) {
        if (projectDir.rename(legacyAudioDirName, audioSourcesDirName)) {
            qInfo() << "[ProjectManager] Migrated project audio source directory to"
                    << audioSourcesDir;
        } else {
            qWarning() << "[ProjectManager] Failed to migrate project audio source directory:"
                       << legacyAudioDir << "->" << audioSourcesDir;
        }
    }

    migrateWaveformCachesToDotCache(projectRoot);

    const QString legacyCacheDir = projectDir.filePath(legacyCacheDirName());
    if (QDir(legacyCacheDir).exists()) {
        if (QDir(legacyCacheDir).removeRecursively()) {
            qInfo() << "[ProjectManager] Removed legacy top-level cache directory:"
                    << legacyCacheDir;
        } else {
            qWarning() << "[ProjectManager] Failed to remove legacy top-level cache directory:"
                       << legacyCacheDir;
        }
    }
}

void resetUpgradedProjectCache(const QString& projectRoot, const QList<AssetInfo>& assets,
                               bool migratedAssetRegistry, ProjectSaveBaseline* baseline)
{
    if (!ProjectUserData::prepareCacheReset(projectRoot)) {
        qWarning() << "Retaining the project cache because its user settings could not be imported:" << projectRoot;
        return;
    }
    const QDir cache(PathUtils::getDotCacheDir(projectRoot));
    const auto entries = cache.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (const auto& entry : entries) {
        if (entry.fileName() == QLatin1String(PathUtils::ASSET_REGISTRY_SUBDIR)) continue;
        const bool removed = entry.isDir() && !entry.isSymLink() && !entry.isJunction()
            ? QDir(entry.absoluteFilePath()).removeRecursively() : QFile::remove(entry.absoluteFilePath());
        if (!removed) qWarning() << "Could not clear upgraded project cache entry:" << entry.absoluteFilePath();
    }
    if (migratedAssetRegistry) return;
    if (!AssetRegistry::saveSnapshotToFile(projectRoot, assets)) {
        qWarning() << "Could not write the rebuilt project asset registry:" << projectRoot;
        return;
    }
    if (baseline) {
        const QString path = QStringLiteral(".cache/asset_registry/assets.json");
        baseline->files.remove(path);
        baseline->hashes.remove(path);
    }
}

bool saveOneAction(const QString& targetDirPath, const QString& projectId,
                  const ProjectItem& ev,
                  ProjectSerializer& serializer, ProjectSaveSnapshot* snapshot)
{
    if (ev.type != ProjectItem::Type::Action) {
        qWarning() << "[ActionLoader] saveOneAction called on non-Action:" << ev.name();
        return false;
    }

    if (!QDir(targetDirPath).exists()) {
        qWarning() << "[ActionLoader] Directory does not exist:" << targetDirPath;
        return false;
    }

    const QString filePath = QDir(targetDirPath).filePath(NameValidator::objectFileName(ev.name(), ev.guid()));

    const QJsonObject content = serializer.actionPackToJson(ev);
    if (content.isEmpty()) {
        qWarning() << "[ActionLoader] actionPackToJson returned empty payload for"
                   << ev.name() << "-- refusing to write empty .vp";
        return false;
    }

    const QJsonObject document = createPackDocument(
        filePath, QStringLiteral("project.action"),
        ev.guid().toString(QUuid::WithoutBraces), projectId, content,
        ev.documentHeader, snapshot);
    if (!writePackFile(filePath, document, snapshot)) {
        qWarning() << "[ActionLoader] Short write to:" << filePath;
        return false;
    }
    return true;
}

bool saveActionsBucket(const QString& projectRoot, const QString& projectId,
                       ProjectData& project,
                       const std::vector<ProjectFileBinding>& bucket,

                       ProjectSerializer& serializer,
                       ProjectSaveSnapshot* snapshot = nullptr)
{
    QDir eventsDir(ProjectLoaderInternal::actionsRootDir(projectRoot));
    const QString eventsRootAbs = eventsDir.absolutePath();

    bool allOk = QDir().mkpath(eventsRootAbs);
    int savedCount = 0;
    QSet<QString> writtenAbsPaths;
    for (auto& binding : bucket) {
        if (!binding.rootItem || binding.rootItem->type != ProjectItem::Type::Action) continue;
        const ProjectItem& ev = *binding.rootItem;
        const QString targetDirPath = eventsDir.filePath(project.itemFolderPath(&ev));
        const QString fullPath =
            QDir(targetDirPath).filePath(NameValidator::objectFileName(ev.name(), ev.guid()));
        writtenAbsPaths.insert(BucketFolderStore::pathComparisonKey(fullPath));

        if (saveOneAction(targetDirPath, projectId, ev, serializer, snapshot)) {
            project.setObjectFileLocation(&ev, project.objectFolder(&ev), fullPath);
            ++savedCount;
        } else {
            allOk = false;
        }
    }
    qDebug() << "[ActionLoader] Saved" << savedCount << "actions to disk; ok=" << allOk;

    if (!allOk) {
        qWarning() << "[ActionLoader] Refusing destructive prune after save failure under"
                   << eventsRootAbs;
        return false;
    }

    if (QDir(eventsRootAbs).exists()) {
        QDirIterator it(eventsRootAbs,
                        QStringList() << QStringLiteral("*.vp"),
                        QDir::Files,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            const QFileInfo fi = it.fileInfo();
            const QString abs = QDir::cleanPath(fi.absoluteFilePath());
            if (writtenAbsPaths.contains(
                    BucketFolderStore::pathComparisonKey(abs))) continue;

            QFile probe(abs);
            if (!probe.open(QIODevice::ReadOnly)) continue;
            QJsonParseError parseError{};
            const QJsonDocument document = QJsonDocument::fromJson(probe.readAll(),
                                                                   &parseError);
            probe.close();
            if (!document.isObject()
                || document.object().value(QStringLiteral("harkenDocument")).toObject()
                       .value(QStringLiteral("type")).toString()
                    != QStringLiteral("project.action")) {
                continue;
            }

            if (!QFile::remove(abs)) {
                qWarning() << "[ActionLoader] Failed to prune stale action file:" << abs;
                allOk = false;
            } else {
                qDebug() << "[ActionLoader] Pruned stale action Pack:" << abs;
            }
        }
    }

    if (!allOk) return false;

    return allOk;
}

}

namespace {

QJsonObject writeS3PayloadByType(const ProjectItem& top, ProjectSerializer& serializer)
{
    switch (top.type) {
    case ProjectItem::Type::Attenuation: return serializer.attenuationPackToJson(top);
    case ProjectItem::Type::Conversion: return serializer.conversionPackToJson(top);
    case ProjectItem::Type::Effect:      return serializer.effectPackToJson(top);
    case ProjectItem::Type::Variable:    return serializer.variablePackToJson(top);
    default:
        qWarning() << "[S3Saver] Unhandled top type in dispatch:"
                   << static_cast<int>(top.type);
        return {};
    }
}

bool saveOneS3File(const QString& targetDirPath,
                   const QString& projectId,
                   const ProjectLoaderInternal::SingleObjHierarchySpec& spec,
                   const ProjectItem& top,
                   ProjectSerializer& serializer, ProjectSaveSnapshot* snapshot)
{
    if (top.type != spec.topType) {
        qWarning() << "[S3Saver] type mismatch in" << spec.folderName << ":"
                   << top.name() << "type=" << static_cast<int>(top.type);
        return false;
    }

    if (!QDir(targetDirPath).exists()) {
        qWarning() << "[S3Saver] Directory does not exist:" << targetDirPath;
        return false;
    }

    const QString filePath = QDir(targetDirPath).filePath(NameValidator::objectFileName(top.name(), top.guid()));
    const QJsonObject content = writeS3PayloadByType(top, serializer);
    if (content.isEmpty()) {
        qWarning() << "[S3Saver] serializer returned empty payload for:" << filePath
                   << serializer.lastError();
        return false;
    }

    const QJsonObject document = createPackDocument(
        filePath, ProjectLoaderInternal::s3DocumentType(spec), top.guid().toString(QUuid::WithoutBraces),
        projectId, content, top.documentHeader, snapshot);
    if (!writePackFile(filePath, document, snapshot)) {
        qWarning() << "[S3Saver] short write:" << filePath;
        return false;
    }
    return true;
}

bool saveS3HierarchyBucket(const QString& projectRoot,
                           const QString& projectId,
                           ProjectData& project,
                           const ProjectLoaderInternal::SingleObjHierarchySpec& spec,
                           const std::vector<ProjectFileBinding>& bucket,

                           ProjectSerializer& serializer,
                           ProjectSaveSnapshot* snapshot = nullptr)
{
    QDir hierDir(ProjectLoaderInternal::s3RootDir(projectRoot, spec));
    const QString hierRootAbs = hierDir.absolutePath();

    bool allOk = QDir().mkpath(hierRootAbs);
    int savedCount = 0;
    QSet<QString> writtenAbsPaths;
    for (auto& binding : bucket) {
        if (!binding.rootItem || binding.rootItem->type != spec.topType) continue;
        const ProjectItem& top = *binding.rootItem;
        const QString targetDirPath = hierDir.filePath(project.itemFolderPath(&top));
        const QString fullPath =
            QDir(targetDirPath).filePath(NameValidator::objectFileName(top.name(), top.guid()));
        writtenAbsPaths.insert(BucketFolderStore::pathComparisonKey(fullPath));

        if (saveOneS3File(targetDirPath, projectId, spec, top, serializer, snapshot)) {
            project.setObjectFileLocation(&top, project.objectFolder(&top), fullPath);
            ++savedCount;
        } else {
            allOk = false;
        }
    }
    qDebug() << "[S3Saver]" << spec.folderName << "saved" << savedCount << "ok=" << allOk;

    if (!allOk) {
        qWarning() << "[S3Saver] Refusing destructive prune after save failure under"
                   << hierRootAbs;
        return false;
    }

    if (QDir(hierRootAbs).exists()) {
        QDirIterator it(hierRootAbs,
                        QStringList() << QStringLiteral("*.vp"),
                        QDir::Files,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            const QFileInfo fi = it.fileInfo();
            const QString abs = QDir::cleanPath(fi.absoluteFilePath());
            if (writtenAbsPaths.contains(
                    BucketFolderStore::pathComparisonKey(abs))) continue;

            QFile probe(abs);
            if (!probe.open(QIODevice::ReadOnly)) continue;
            const QByteArray bytes = probe.readAll();
            probe.close();

            QJsonParseError perr{};
            const QJsonDocument doc = QJsonDocument::fromJson(bytes, &perr);
            if (doc.isNull() || !doc.isObject()) continue;

            const QString storedType = doc.object()
                                           .value(QStringLiteral("harkenDocument")).toObject()
                                           .value(QStringLiteral("type")).toString();
            if (storedType != ProjectLoaderInternal::s3DocumentType(spec)) continue;

            if (!QFile::remove(abs)) {
                qWarning() << "[S3Saver]" << spec.folderName
                           << "failed to prune stale file:" << abs;
                allOk = false;
            } else {
                qDebug() << "[S3Saver]" << spec.folderName
                         << "pruned stale Pack:" << abs;
            }
        }
    }

    if (!allOk) return false;

    return allOk;
}

}


void ensureDefaultMasterBus(ProjectData& project);

namespace {

QString busPackFileName(const ProjectItem& busItem)
{
    return NameValidator::objectFileName(busItem.name(), busItem.guid());
}

bool saveOneBusPack(const QString& projectRoot,
                   const QString& projectId,
                   const ProjectItem& busItem,
                   ProjectSerializer& serializer, ProjectSaveSnapshot* snapshot)
{
    QDir dir(ProjectLoaderInternal::busFolderAbs(projectRoot));
    if (!dir.exists() && !QDir().mkpath(dir.absolutePath())) {
        qWarning() << "[BussesPack] Directory does not exist:" << dir.absolutePath();
        return false;
    }

    const QString filePath = dir.filePath(busPackFileName(busItem));

    const QJsonObject content = serializer.busPackToJson(busItem);
    if (content.isEmpty()) {
        qWarning() << "[BussesPack] Serializer returned empty payload for bus:"
                   << busItem.name() << "id=" << busItem.objectID;
        return false;
    }

    const QJsonObject document = createPackDocument(
        filePath, QStringLiteral("project.bus"),
        busItem.guid().toString(QUuid::WithoutBraces), projectId, content,
        busItem.documentHeader, snapshot);
    if (!writePackFile(filePath, document, snapshot)) {
        qWarning() << "[BussesPack] Short write to:" << filePath;
        return false;
    }
    return true;
}

bool saveBussesPacksImpl(const QString& projectRoot,
                              ProjectData& project,
                              ProjectSerializer& serializer,
                              QString* errOut,
                              ProjectSaveSnapshot* snapshot = nullptr)
{
    QDir dir(ProjectLoaderInternal::busFolderAbs(projectRoot));
    if (!dir.exists() && !QDir().mkpath(dir.absolutePath())) {
        if (errOut) *errOut = QStringLiteral("Cannot create Busses folder");
        return false;
    }

    QSet<QString> writtenNames;

    int wrote = 0;
    bool allOk = true;

    std::function<void(const ProjectItem*)> walkAndSave =
        [&](const ProjectItem* node)
    {
        if (!node) return;
        if (node->type == ProjectItem::Type::Bus) {
            const QString fileName = busPackFileName(*node);
            writtenNames.insert(fileName);
            if (saveOneBusPack(projectRoot, project.projectId, *node, serializer, snapshot)) {
                project.setObjectFileLocation(node, nullptr, dir.filePath(fileName));
                ++wrote;
            } else {
                allOk = false;
            }
        }
        for (const auto& child : node->children()) walkAndSave(child.get());
    };
    if (!project.busses().empty() && project.busses()[0].rootItem)
        walkAndSave(project.busses()[0].rootItem.get());

    const QFileInfoList existing =
        dir.entryInfoList(QStringList() << QStringLiteral("*.vp"), QDir::Files);
    for (const QFileInfo& fi : existing) {
        const QString name = fi.fileName();
        if (writtenNames.contains(name)) continue;

        QFile probe(fi.absoluteFilePath());
        if (!probe.open(QIODevice::ReadOnly)) continue;
        const QJsonDocument document = QJsonDocument::fromJson(probe.readAll());
        probe.close();
        const bool looksLikeOurs = document.isObject()
            && document.object().value(QStringLiteral("harkenDocument")).toObject()
                   .value(QStringLiteral("type")).toString()
                == QStringLiteral("project.bus");
        if (looksLikeOurs) {
            if (!QFile::remove(fi.absoluteFilePath())) {
                qWarning() << "[BussesPack] Failed to prune stale bus file:" << fi.absoluteFilePath();
            } else {
                qDebug() << "[BussesPack] Pruned stale per-bus Pack:" << name;
            }
        }
    }

    qDebug() << "[BussesPack] saveBussesPacks wrote" << wrote
             << "Bus files (allOk=" << allOk << ")";
    if (!allOk && errOut) *errOut = QStringLiteral("One or more bus Pack files failed to save");
    return allOk;
}

}

// System-seeding path: mutates a raw ProjectData that has not yet been
// installed as currentProject_, so it deliberately bypasses createItem's
// name validation, uniqueness check, undo stack, and lifecycle signals.
// The engine-side bus is materialized later when syncProjectToRuntime
// walks the tree via the T3 runtime hooks.
void ensureDefaultMasterBus(ProjectData& project)
{
    if (!project.busses().empty() && project.busses()[0].rootItem) {
        return;
    }
    auto masterItem = project.registry().create(
        ProjectItem::Type::Bus, QStringLiteral("Master Bus"));
    Q_ASSERT(masterItem != nullptr);
    const bool attached = project.registry().attachRoot(
        masterItem, ItemTypeCatalog::Bucket::Busses);
    Q_ASSERT(attached);
}

namespace {

QString layerPackFileName(const ProjectItem& layer)
{
    return NameValidator::objectFileName(layer.name(), layer.guid());
}

bool saveOneLayerPack(const QString& directory,
                          const QString& projectId,
                          const ProjectItem& layer,
                          const QUuid& parentGuid,
                          int order,
                          ProjectSerializer& serializer, ProjectSaveSnapshot* snapshot,
                          QHash<QUuid, QJsonObject>* serializedItems)
{
    if (!ProjectLoaderInternal::isLayersBucketRootType(layer.type)) {
        qWarning() << "[LayersPack] saveOneLayerPack called on type not in"
                   << "Layers bucket:" << layer.name()
                   << "type=" << static_cast<int>(layer.type);
        return false;
    }

    QDir dir(directory);
    if ((!snapshot || !snapshot->containsPreparedDirectory(dir.absolutePath()))
        && !dir.exists()) {
        qWarning() << "[LayersPack] Directory does not exist:" << dir.absolutePath();
        return false;
    }

    const QString filePath = dir.filePath(layerPackFileName(layer));

    QJsonObject data = serializer.audioItemToJson(layer);
    if (data.isEmpty()) {
        qWarning() << "[LayersPack] Serializer rejected Layer payload for"
                   << filePath;
        return false;
    }
    if (serializedItems) serializedItems->insert(layer.guid(), data);
    if (!parentGuid.isNull()) {
        ParentRef pr;
        pr.kind = ParentRef::Kind::Item;
        pr.guid = parentGuid;
        pr.documentId = parentGuid;
        data["parentRef"] = pr.toJson();
    }
    data["order"] = order;

    const QJsonObject document = createPackDocument(
        filePath, QStringLiteral("project.layer"),
        layer.guid().toString(QUuid::WithoutBraces), projectId, data,
        layer.documentHeader, snapshot);
    if (!writePackFile(filePath, document, snapshot)) {
        qWarning() << "[LayersPack] Short write to:" << filePath;
        return false;
    }
    return true;
}

void saveLayerRecursive(const QString& bucketDirectory,
                             const QString& projectId,
                             ProjectData& project,
                             const ProjectItem& node,
                             const QUuid& parentGuid,
                             int order,
                             ProjectSerializer& serializer,
                             ProjectSaveSnapshot* snapshot,
                             QHash<QUuid, QJsonObject>* serializedItems,
                             QSet<QString>& writtenAbsPaths,
                             int& wroteCount,
                             bool& allOk)
{
    if (!ProjectLoaderInternal::isLayersBucketRootType(node.type)) return;

    const QString directory = QDir(bucketDirectory).filePath(project.itemFolderPath(&node));
    const QString filePath = QDir(directory).filePath(layerPackFileName(node));
    writtenAbsPaths.insert(BucketFolderStore::pathComparisonKey(
        filePath));
    if (saveOneLayerPack(directory, projectId, node, parentGuid, order, serializer, snapshot,
                         serializedItems)) {
        project.setObjectFileLocation(&node, project.objectFolder(&node), filePath);
        ++wroteCount;
    } else {
        allOk = false;
    }

    for (size_t i = 0; i < node.children().size(); ++i) {
        const auto& child = node.children()[i];
        if (!child) continue;
        saveLayerRecursive(bucketDirectory, projectId, project, *child, node.guid(), static_cast<int>(i),
                                serializer, snapshot, serializedItems, writtenAbsPaths, wroteCount, allOk);
    }
}

bool saveLayersBucket(const QString& projectRoot,
                              const QString& projectId,
                              ProjectData& project,
                              const std::vector<ProjectFileBinding>& bucket,

                              ProjectSerializer& serializer,
                              QString* errOut,
                              ProjectSaveSnapshot* snapshot = nullptr,
                              QHash<QUuid, QJsonObject>* serializedItems = nullptr)
{
    QDir dir(ProjectLoaderInternal::layersFolderAbs(projectRoot));
    if (!dir.exists() && !QDir().mkpath(dir.absolutePath())) {
        if (errOut) *errOut = QStringLiteral("Cannot create Layers folder");
        return false;
    }

    QSet<QString> writtenAbsPaths;
    int wrote = 0;
    bool allOk = true;

    int rootOrder = 0;
    for (auto& binding : bucket) {
        const auto& layer = binding.rootItem;
        if (!layer || !ProjectLoaderInternal::isLayersBucketRootType(layer->type)) continue;
        if (layer->parentRef.kind != ParentRef::Kind::Root) continue;
        saveLayerRecursive(dir.absolutePath(), projectId, project, *layer, QUuid{}, rootOrder++, serializer,
                                snapshot, serializedItems, writtenAbsPaths, wrote, allOk);
    }

    QDirIterator existing(dir.absolutePath(), QStringList() << QStringLiteral("*.vp"),
                          QDir::Files, QDirIterator::Subdirectories);
    while (allOk && existing.hasNext()) {
        existing.next();
        const QFileInfo fi = existing.fileInfo();
        const QString name = fi.fileName();
        if (writtenAbsPaths.contains(BucketFolderStore::pathComparisonKey(fi.absoluteFilePath())))
            continue;

        QFile probe(fi.absoluteFilePath());
        if (!probe.open(QIODevice::ReadOnly)) continue;
        const QJsonDocument document = QJsonDocument::fromJson(probe.readAll());
        probe.close();
        const bool looksLikeOurs = document.isObject()
            && document.object().value(QStringLiteral("harkenDocument")).toObject()
                   .value(QStringLiteral("type")).toString()
                == QStringLiteral("project.layer");
        if (looksLikeOurs) {
            if (!QFile::remove(fi.absoluteFilePath())) {
                allOk = false;
                qWarning() << "[LayersPack] Failed to prune stale Layers bucket file:"
                           << fi.absoluteFilePath();
            } else {
                qDebug() << "[LayersPack] Pruned stale Layers bucket Pack:" << name;
            }
        }
    }

    qDebug() << "[LayersPack] saveLayersPacks wrote" << wrote
             << "Layer files (allOk=" << allOk << ")";
    if (!allOk && errOut) *errOut = QStringLiteral("One or more Layer Pack files failed to save");
    return allOk;
}

bool saveProjectBuckets(const QString& root, ProjectData& project, ProjectSerializer& serializer,
                       QString& error, ProjectSaveSnapshot* snapshot = nullptr,
                       QHash<QUuid, QJsonObject>* serializedItems = nullptr)
{
    if (!saveActionsBucket(root, project.projectId, project, project.actions(), serializer, snapshot)) {
        error = QStringLiteral("Cannot save Action documents");
        return false;
    }
    for (const auto& spec : ProjectLoaderInternal::s3Specs()) {
        auto* bucket = project.getBucketForFolder(spec.folderName);
        if (bucket && !saveS3HierarchyBucket(root, project.projectId, project, spec, *bucket, serializer, snapshot)) {
            error = QStringLiteral("Cannot save %1 documents").arg(spec.folderName);
            return false;
        }
    }
    return saveLayersBucket(root, project.projectId, project, project.layers(), serializer, &error, snapshot, serializedItems)
        && saveBussesPacksImpl(root, project, serializer, &error, snapshot);
}

}

ProjectManager& ProjectManager::instance()
{
    static ProjectManager instance;
    return instance;
}

ProjectManager::ProjectManager(QObject* parent)
    : QObject(parent)
{
    const auto clampSourceFades = [this](uint32_t sourceId) {
        if (m_currentProject && !m_closing)
            clampProjectSourceFades(*m_currentProject, sourceId);
    };
    connect(&AssetRegistry::instance(), &AssetRegistry::assetModified, this, clampSourceFades);
    connect(&AssetRegistry::instance(), &AssetRegistry::assetRegistered, this, clampSourceFades);
    connect(&PackGenerationRecordStore::instance(), &PackGenerationRecordStore::exportActivityChanged,
            &m_fileWatcher, &FileWatcher::deferChanges);
    connect(&m_fileWatcher, &FileWatcher::filesAdded, this, &ProjectManager::externalFilesAdded);
    connect(&m_fileWatcher, &FileWatcher::filesRemoved, this, &ProjectManager::externalFilesRemoved);
    connect(&m_fileWatcher, &FileWatcher::filesModified, this, &ProjectManager::externalFilesModified);
    connect(&m_fileWatcher, &FileWatcher::packExternallyModified, this, &ProjectManager::packExternallyModified);
    const auto refreshGroups = [this] {
        if (m_currentProject) refreshFieldGroupDerivedViews(*m_currentProject);
    };
    connect(this, &ProjectManager::itemCreated, this, [refreshGroups](ProjectItem* item) {
        if (!PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type))
            refreshGroups();
    });
    connect(this, &ProjectManager::itemMoved, this, refreshGroups);
    initializeRuntimeSync();
    connect(this, &ProjectManager::itemPropertyPreviewed, this, [this](ProjectItem* item) {
        if (m_itemSaveState && item) m_itemSaveState->recordPreview(item->guid());
    });
    const auto invalidateSaveState = [this] {
        if (m_itemSaveState) m_itemSaveState->invalidate();
    };
    connect(this, &ProjectManager::itemCreated, this, invalidateSaveState);
    connect(this, &ProjectManager::itemRenamed, this, invalidateSaveState);
    connect(this, &ProjectManager::itemDeleted, this, invalidateSaveState);
    connect(this, &ProjectManager::itemMoved, this, invalidateSaveState);
    connect(this, &ProjectManager::folderCreated, this, invalidateSaveState);
    connect(this, &ProjectManager::folderRenamed, this, invalidateSaveState);
    connect(this, &ProjectManager::folderDeleted, this, invalidateSaveState);
    connect(this, &ProjectManager::folderMoved, this, invalidateSaveState);
    connect(this, &ProjectManager::targetPlatformsChanged, this, invalidateSaveState);
    connect(this, &ProjectManager::itemPropertyChanged, this,
        [this](ProjectItem* item, const QString& property) {
            if (m_currentProject && m_itemSaveState && item
                && property != QStringLiteral("dirty")) {
                m_itemSaveState->recordChange(*m_currentProject, item);
            }
        });
    connect(this, &ProjectManager::busChanged, this, [this](uint32_t id) {
        if (m_currentProject && m_itemSaveState)
            m_itemSaveState->recordChange(*m_currentProject, findBusItem(id));
    });
    connect(this, &ProjectManager::packExternallyModified, this, [this](const QString& path) {
        if (!m_currentProject) return;
        const QDir root(QFileInfo(m_currentProject->projectPath).absolutePath());
        const QString relative = root.relativeFilePath(path);
        if (!ProjectDataPolicy::isSafeRelativePath(relative)) return;
        m_externalSavePaths.insert(relative);
        if (m_itemSaveState && (!m_saveBaseline || m_saveBaseline->directories.contains(relative)
            || QFileInfo(path).isDir())) m_itemSaveState->invalidate();
    });
    connect(&UndoRedoManager::instance(), &UndoRedoManager::indexChanged, this, [this] {
        if (!m_currentProject || !m_itemSaveState) return;
        const auto* writes = UndoRedoManager::instance().currentAuthoringWriteSet();
        if (!writes) m_itemSaveState->invalidate();
        else for (const auto& guid : *writes) m_itemSaveState->recordPreview(guid);
        for (auto* item : m_itemSaveState->refreshPending(*m_currentProject))
            emit itemPropertyChanged(item, QStringLiteral("dirty"));
    });
}

ProjectManager::~ProjectManager() = default;

void ProjectManager::setStartupProgressCallback(
    std::function<void(StartupPhase)> callback)
{
    m_startupProgressCallback = std::move(callback);
}

QStringList ProjectManager::getStandardDirectories()
{
    QStringList dirs;
    for (ItemTypeCatalog::Bucket bucket : ItemTypeCatalog::allBuckets())
        dirs << ItemTypeCatalog::folderNameOf(bucket);
    return dirs;
}

QString ProjectManager::bucketDisplayName(const QString& folderName)
{
    return ItemTypeCatalog::bucketDisplayName(folderName);
}

static QStringList getDirectoryAliases(const QString& name)
{
    return {name};
}

static bool canProjectItemAcceptChildren(const ProjectItem* parent)
{
    return parent && ItemTypeCatalog::canAcceptAnyChild(parent->type);
}

bool ProjectManager::canAcceptImportedAudioParent(const ProjectItem* parent)
{
    return parent && ItemTypeCatalog::acceptsImportedAudio(parent->type);
}

bool ProjectManager::canBeChildOf(ProjectItem::Type childType, ProjectItem::Type parentType)
{
    return ItemTypeCatalog::canBeChildOf(childType, parentType);
}

bool ProjectManager::canAcceptAnyChild(ProjectItem::Type parentType)
{
    return ItemTypeCatalog::canAcceptAnyChild(parentType);
}

std::vector<ProjectItem::Type> ProjectManager::allowedChildTypesOf(ProjectItem::Type parentType)
{
    return ItemTypeCatalog::allowedChildTypesOf(parentType);
}

std::vector<ProjectItem::Type> ProjectManager::allowedTopLevelTypesForBucket(const QString& bucketFolderName)
{
    return ItemTypeCatalog::allowedTopLevelTypesForBucket(bucketFolderName);
}

bool ProjectManager::bucketAllowsFolder(const QString& bucketFolderName)
{
    return ItemTypeCatalog::bucketAllowsFolder(bucketFolderName);
}

ProjectManager::NameNamespace ProjectManager::namespaceForType(ProjectItem::Type type)
{
    return ItemTypeCatalog::nameNamespaceOf(type);
}
bool ProjectManager::isNameUnique(const QString& name,
                                  ProjectItem::Type type,
                                  const ProjectItem* excludeItem) const
{
    return findNameConflict(name, type, excludeItem) == nullptr;
}

const ProjectItem* ProjectManager::findNameConflict(const QString& name,
                                                    ProjectItem::Type type,
                                                    const ProjectItem* excludeItem) const
{
    if (!m_currentProject) return nullptr;
    const NameNamespace ns = namespaceForType(type);
    if (ns != NameNamespace::Action && ns != NameNamespace::Variable) return nullptr;

    const ProjectItem* conflict = nullptr;
    std::function<void(const ProjectItem*)> walk = [&](const ProjectItem* item) {
        if (conflict || !item) return;
        if (item != excludeItem
            && namespaceForType(item->type) == ns
            && item->name() == name) {
            conflict = item;
            return;
        }
        for (const auto& child : item->children()) {
            if (conflict) return;
            walk(child.get());
        }
    };

    for (auto* binding : m_currentProject->allFileBindings()) {
        if (conflict) break;
        if (!binding || !binding->rootItem) continue;
        walk(binding->rootItem.get());
    }
    return conflict;
}

QString ProjectManager::nameConflictMessage(const QString& name,
                                            ProjectItem::Type type,
                                            const ProjectItem& conflict)
{
    return QStringLiteral("The name \"%1\" is already used by the %2 \"%3\". "
                          "%4 must all have different names.")
               .arg(name,
                    ItemTypeCatalog::displayName(conflict.type),
                    conflict.objectPath(),
                    ItemTypeCatalog::nameNamespaceDisplayName(namespaceForType(type)));
}

QString ProjectManager::suggestUniqueName(ProjectItem::Type type,
                                          const QString& baseName,
                                          const ProjectItem* excludeItem,
                                          const QSet<QString>& reservedNames,
                                          const ProjectItem* parent,
                                          const QString& folderPath) const
{
    const auto ns = namespaceForType(type);
    if (ns == NameNamespace::None) return baseName;
    const bool bucketUnique = ns == NameNamespace::Action || ns == NameNamespace::Variable;
    const auto sensitivity = ns == NameNamespace::Attenuation || ns == NameNamespace::Effect
        || ns == NameNamespace::Conversion
        ? Qt::CaseInsensitive : Qt::CaseSensitive;
    const auto siblingConflict = [&](const QString& candidate) {
        const auto conflicts = [&](const ProjectItem* item) {
            return item && item != excludeItem && namespaceForType(item->type) == ns
                && item->name().compare(candidate, sensitivity) == 0;
        };
        if (parent) {
            return std::any_of(parent->children().begin(), parent->children().end(),
                [&](const auto& child) { return conflicts(child.get()); });
        }
        if (!m_currentProject) return false;
        const auto* bucket = m_currentProject->getBucketForType(type);
        if (!bucket) return false;
        return std::any_of(bucket->begin(), bucket->end(), [&](const auto& binding) {
            return conflicts(binding.rootItem.get()) && !binding.rootItem->parent()
                && (ns == NameNamespace::AudioNode || !ItemTypeCatalog::isFolderAddressable(type)
                    || m_currentProject->itemFolderPath(binding.rootItem.get())
                           .compare(folderPath, Qt::CaseInsensitive) == 0);
        });
    };
    return NameValidator::makeUniqueName(baseName.normalized(QString::NormalizationForm_C), [&](const QString& candidate) {
        const QString key = sensitivity == Qt::CaseInsensitive ? candidate.toCaseFolded() : candidate;
        return !reservedNames.contains(key)
            && (bucketUnique ? isNameUnique(candidate, type, excludeItem) : !siblingConflict(candidate));
    });
}

bool ProjectManager::isFolderNameUniqueAmongSiblings(
    const PhysicalFolder* parentFolderItem,
    const QString& bucketFolder,
    const QString& name,
    const PhysicalFolder* excludeItem) const
{
    if (!m_currentProject) return true;

    const QString key = folderNameKey(name);
    if (parentFolderItem) {
        if (m_currentProject->folderBucket(parentFolderItem) != bucketFolder)
            return false;
        for (const auto& child : parentFolderItem->children) {
            if (child && child.get() != excludeItem
                && folderNameKey(child->name) == key) {
                return false;
            }
        }
        return true;
    }

    if (bucketFolder.isEmpty()) return false;
    for (const PhysicalFolder* root : m_currentProject->folderRootsForBucket(bucketFolder)) {
        if (root != excludeItem && folderNameKey(root->name) == key)
            return false;
    }
    return true;
}

QString ProjectManager::suggestUniqueFolderName(
    const PhysicalFolder* parentFolderItem,
    const QString& bucketFolder,
    const QString& baseName,
    const PhysicalFolder* excludeItem) const
{
    if (!m_currentProject || (parentFolderItem && m_currentProject->folderBucket(parentFolderItem) != bucketFolder)
        || (!parentFolderItem && bucketFolder.isEmpty())) return {};
    return NameValidator::makeUniqueName(baseName.normalized(QString::NormalizationForm_C), [&](const QString& candidate) {
        return isFolderNameUniqueAmongSiblings(parentFolderItem, bucketFolder, candidate, excludeItem);
    });
}

ProjectItem* ProjectManager::findDirectoryItem(const QString& dirName) const
{
    if (!m_currentProject || !m_currentProject->root) return nullptr;
    for (auto& child : m_currentProject->root->children()) {
        if (child->name() == dirName) return child.get();
        for (auto& wuChild : child->children()) {
            if (wuChild->name() == dirName) return wuChild.get();
        }
    }
    return nullptr;
}


bool ProjectManager::addProjectLanguage(const QString& languageName)
{
    if (!m_currentProject) return false;
    const QString name = languageName.trimmed();
    if (name.isEmpty()) return false;
    QStringList languages = m_currentProject->projectLanguages;
    if (!languages.contains(name))
        languages.append(name);
    const auto normalized = ProjectLanguageSemantics::normalize(languages);
    if (!normalized.ok()) return false;
    setProjectLanguagesInternal(normalized.value);
    return true;
}

bool ProjectManager::removeProjectLanguage(const QString& languageName)
{
    if (!m_currentProject) return false;
    int idx = m_currentProject->projectLanguages.indexOf(languageName);
    if (idx < 0) return false;
    QStringList languages = m_currentProject->projectLanguages;
    languages.removeAt(idx);
    const auto normalized = ProjectLanguageSemantics::normalize(languages);
    if (!normalized.ok()) return false;
    setProjectLanguagesInternal(normalized.value);
    if (m_currentProject->defaultLanguage == languageName)
        m_currentProject->defaultLanguage = m_currentProject->projectLanguages.value(0);
    return true;
}

QStringList ProjectManager::getProjectLanguages() const
{
    if (!m_currentProject) return {};
    return m_currentProject->projectLanguages;
}

void ProjectManager::setProjectLanguagesInternal(const QStringList& value)
{
    if (!m_currentProject) return;
    if (m_currentProject->projectLanguages == value) return;
    m_currentProject->projectLanguages = value;
    emit projectLanguagesChanged(value);
}

void ProjectManager::setDefaultLanguage(const QString& languageName)
{
    if (!m_currentProject) return;
    m_currentProject->defaultLanguage = languageName;
}

QString ProjectManager::getDefaultLanguage() const
{
    if (!m_currentProject) return {};
    return m_currentProject->defaultLanguage;
}


QString ProjectManager::packBuildOutputDir() const
{
    if (!m_currentProject) return {};
    return m_currentProject->packBuildOutputDir;
}

bool ProjectManager::setPackBuildOutputDir(const QString& value)
{
    if (!m_currentProject || !PathUtils::isValidPackBuildOutputDir(value, m_currentProject->projectPath))
        return false;
    setPackBuildOutputDirInternal(PathUtils::normalizePackBuildOutputDir(value, m_currentProject->projectPath));
    return true;
}

void ProjectManager::setPackBuildOutputDirInternal(const QString& value)
{
    if (!m_currentProject || m_currentProject->packBuildOutputDir == value) return;
    m_currentProject->packBuildOutputDir = value;
    emit packBuildOutputDirChanged(value);
    emit projectPublishSettingsChanged();
}

void ProjectManager::setBuildAutoCleanRedundantExportsInternal(bool enabled)
{
    if (!m_currentProject || m_currentProject->buildAutoCleanRedundantExports == enabled) return;
    m_currentProject->buildAutoCleanRedundantExports = enabled;
    emit projectPublishSettingsChanged();
}

void ProjectManager::setBuildProjectDataExportInternal(bool enabled)
{
    if (!m_currentProject || m_currentProject->buildExportProjectData == enabled) return;
    m_currentProject->buildExportProjectData = enabled;
    emit projectPublishSettingsChanged();
}

void ProjectManager::setBuildPackMetadataExportInternal(bool enabled)
{
    if (!m_currentProject || m_currentProject->buildExportPackMetadata == enabled) return;
    m_currentProject->buildExportPackMetadata = enabled;
    emit projectPublishSettingsChanged();
}

void ProjectManager::setBuildWaveformSettingsInternal(bool enabled, const QString& directory)
{
    if (!m_currentProject || (m_currentProject->buildExportWaveforms == enabled
        && m_currentProject->buildWaveformOutputDir == directory)) return;
    m_currentProject->buildExportWaveforms = enabled;
    m_currentProject->buildWaveformOutputDir = directory;
    emit projectPublishSettingsChanged();
}

PackExportSelection ProjectManager::packExportSelection() const
{
    return m_currentProject ? PackExportSelectionStore::instance().selection() : PackExportSelection{};
}

void ProjectManager::setPackExportSelectionInternal(PackExportSelection selection)
{
    if (!m_currentProject) return;
    const auto before = packExportSelection();
    PackExportSelectionStore::instance().setSelection(*m_currentProject, std::move(selection));
    const auto after = packExportSelection();
    if (before.currentPlatformId != after.currentPlatformId)
        emit packExportCurrentPlatformChanged(after.currentPlatformId);
    if (before.selectedPlatformIds != after.selectedPlatformIds)
        emit packExportSelectedPlatformsChanged(after.selectedPlatformIds);
    if (before.actionTargeting != after.actionTargeting)
        emit actionPackTargetingChanged();
}

QString ProjectManager::getPackExportCurrentPlatform() const
{
    return packExportSelection().currentPlatformId;
}

void ProjectManager::setPackExportCurrentPlatformInternal(const QString& value)
{
    auto selection = packExportSelection();
    selection.currentPlatformId = value;
    setPackExportSelectionInternal(std::move(selection));
}

QStringList ProjectManager::getPackExportSelectedPlatforms() const
{
    return packExportSelection().selectedPlatformIds;
}

void ProjectManager::setPackExportSelectedPlatformsInternal(const QStringList& value)
{
    auto selection = packExportSelection();
    selection.selectedPlatformIds = value;
    setPackExportSelectionInternal(std::move(selection));
}

std::vector<ActionPackTargeting> ProjectManager::getActionPackTargeting() const
{
    return packExportSelection().actionTargeting;
}

void ProjectManager::setActionPackTargetingInternal(std::vector<ActionPackTargeting> value)
{
    auto selection = packExportSelection();
    selection.actionTargeting = std::move(value);
    setPackExportSelectionInternal(std::move(selection));
}

QStringList ProjectManager::getTargetPlatforms() const
{
    if (!m_currentProject) return QStringList();
    return m_currentProject->platformIds();
}

bool ProjectManager::setDefaultConversion(const ProjectPlatformId& platform, const QUuid& guid)
{
    if (!m_currentProject || !ProjectPlatformSemantics::find(m_currentProject->platforms, platform)) return false;
    if (!guid.isNull()) {
        const auto* item = findItemByGuid(guid);
        if (!item || item->type != ProjectItem::Type::Conversion) return false;
    }
    const auto before = m_currentProject->defaultConversionFor(platform);
    if (before == guid) return true;
    const std::weak_ptr<ProjectData> lease = m_currentProject;
    const auto apply = [this, lease, platform](const QUuid& value) {
        const auto project = lease.lock();
        if (!project || project != m_currentProject) return;
        if (value.isNull()) project->defaultConversionRefs.remove(platform);
        else project->defaultConversionRefs.insert(platform, value);
        emit defaultConversionChanged(platform, value);
    };
    apply(guid);
    UndoRedoManager::instance().push(new RuntimeActionCommand(
        tr("Set Default Conversion"), [apply, before] { apply(before); },
        [apply, guid] { apply(guid); }, 0, nullptr,
        [this, lease] { return lease.lock() == m_currentProject; }, {}, true));
    return true;
}

void ProjectManager::setProjectPlatformsInternal(const QVector<ProjectPlatform>& value)
{
    if (!m_currentProject) return;
    PropertyEditSession::finishAllActive(true);
    m_currentProject->platforms = value;
    AssetRegistry::instance().setPlatforms(value);
    emit targetPlatformsChanged(m_currentProject->platformIds());
}

void ProjectManager::notifyProjectPlatformEdit(const QVector<ProjectItem*>& changedItems, const QString& platformId)
{
    notifyProjectPlatformEdits(changedItems, {platformId});
}

void ProjectManager::notifyProjectPlatformEdits(const QVector<ProjectItem*>& changedItems, const QStringList& platformIds)
{
    if (!m_currentProject) return;
    AssetRegistry::instance().setPlatforms(m_currentProject->platforms);
    const auto primary = PlatformContextService::instance().context().primary;
    for (auto* item : ProjectPlatformSemantics::referenceOwners(*m_currentProject)) {
        if (item->comp<VSound>())
            SoundSourceEditing::syncActiveProjection(*item, primary,
                SoundSourceEditing::previewLanguage(*item, LanguageContextService::instance().language()));
    }
    for (const auto& id : platformIds) {
        emit projectPlatformEdited(id);
    }
    emit targetPlatformsChanged(m_currentProject->platformIds());
    emit packExportCurrentPlatformChanged(getPackExportCurrentPlatform());
    emit packExportSelectedPlatformsChanged(getPackExportSelectedPlatforms());
    emit actionPackTargetingChanged();
    for (auto* item : changedItems) {
        emit itemPropertyChanged(item, QStringLiteral("platformOverrides"), nullptr);
        if (item->comp<VSound>()) emit itemPropertyChanged(item, QStringLiteral("sources"), nullptr);
        resyncItemToRuntime(item);
    }
    AudioEngine::instance().runtimeSyncCoordinator().markCurrentWorldMutation();
}

void ProjectManager::refreshSoundSourceProjections(ProjectPlatformId primary, const QString& language)
{
    if (!m_currentProject) return;
    QVector<ProjectItem*> changed;
    for (auto* item : ProjectPlatformSemantics::referenceOwners(*m_currentProject)) {
        if (SoundSourceEditing::syncActiveProjection(*item, primary,
                SoundSourceEditing::previewLanguage(*item, language)))
            changed.append(item);
    }
    for (auto* item : changed) {
        emit itemPropertyChanged(item, QStringLiteral("sources"), nullptr);
    }
}

static bool wouldCreateHierarchyCycle(const ProjectItem* item, const ProjectItem* newParent)
{
    if (!item || !newParent) return false;
    if (item == newParent) return true;

    const ProjectItem* cursor = newParent;
    while (cursor) {
        if (cursor == item) {
            return true;
        }
        cursor = cursor->parent();
    }
    return false;
}

static int countContainerAncestors(const ProjectItem* node)
{
    int depth = 0;
    const ProjectItem* cursor = node;
    while (cursor) {
        if (cursor->type == ProjectItem::Type::Layer) {
            ++depth;
        }
        cursor = cursor->parent();
    }
    return depth;
}

static int computeMaxContainerDepthAfterAttach(const ProjectItem* node, int baseDepth)
{
    if (!node) return baseDepth;

    const int currentDepth = baseDepth + (node->type == ProjectItem::Type::Layer ? 1 : 0);
    int maxDepth = currentDepth;
    for (const auto& child : node->children()) {
        maxDepth = std::max(maxDepth, computeMaxContainerDepthAfterAttach(child.get(), currentDepth));
    }
    return maxDepth;
}

// Shared placement rule core for both creation and movement: the coarse
// type-level containment rules plus container-depth. `instance` is the item
// being placed (the fresh item on create, the moved subtree on move); it lets
// the depth check account for the subtree's own nesting. Structural per-bus
// rules (fan-out / send loops) stay in validateStructuralPlacement, called
// alongside this by the move/paste/create-bus paths. Fills *reason on failure
// when a caller wants to surface it (move/paste); create passes nullptr to
// fail silently.
static bool validatePlacement(ProjectItem::Type childType,
                              const ProjectItem* parent,
                              const ProjectItem* instance,
                              QString* reason)
{
    auto fail = [reason](const QString& message) {
        if (reason) *reason = message;
        return false;
    };

    if (!parent) {
        return fail(QStringLiteral("Placement failed: no target parent."));
    }

    if (!canProjectItemAcceptChildren(parent)) {
        return fail(QString("'%1' cannot contain child items.").arg(parent->name()));
    }

    if (!ItemTypeCatalog::canBeChildOf(childType, parent->type)) {
        return fail(instance
            ? QString("'%1' cannot be placed under '%2'.").arg(instance->name(), parent->name())
            : QString("This item cannot be placed under '%1'.").arg(parent->name()));
    }

    const int baseContainerDepth = countContainerAncestors(parent);
    const int maxDepthAfterAttach = instance
        ? computeMaxContainerDepthAfterAttach(instance, baseContainerDepth)
        : baseContainerDepth + (childType == ProjectItem::Type::Layer ? 1 : 0);
    if (maxDepthAfterAttach > MAX_CONTAINER_DEPTH) {
        return fail(QString("Container nesting depth would exceed limit (%1).")
                        .arg(MAX_CONTAINER_DEPTH));
    }

    return true;
}

namespace {

TimelineValidation validateNewAuthoring(const ProjectManager& manager,
                                       const ProjectItem& item,
                                       const ProjectItem* parent)
{
    QHash<QUuid, const ProjectItem*> subtree;
    const auto collect = [&](auto&& self, const ProjectItem* node) -> void {
        if (!node || subtree.contains(node->guid())) return;
        subtree.insert(node->guid(), node);
        for (const auto& child : node->children())
            self(self, child.get());
    };
    collect(collect, &item);
    const auto resolve = [&](const QUuid& guid) -> const ProjectItem* {
        const auto found = subtree.constFind(guid);
        return found == subtree.cend() ? manager.findItemByGuid(guid) : found.value();
    };
    const auto resolveObject = [&manager](uint32_t objectID) {
        return manager.findItemByObjectID(objectID);
    };
    const auto validity = AuthoringPolicy::validateNewSubtree(
        item, parent, resolve, resolveObject);
    if (!validity) return validity;
    return TimelineValidation::success();
}

bool validateProjectTemplate(const ProjectConfig& config, QString* error)
{
    if (config.templateId.isEmpty() || config.templateData.isEmpty()) return true;
    ProjectData candidate;
    candidate.platforms = config.platforms;
    ensureDefaultMasterBus(candidate);
    ConversionDefaults::createProjectPresets(candidate);
    return TemplateApplyService::seedTemplateInto(candidate, config.templateData, error);
}

}

bool ProjectManager::validateMoveConstraints(const ProjectItem* item, const ProjectItem* newParent, QString* reason) const
{
    if (!item || !newParent) {
        if (reason) *reason = "Move failed: invalid item or target parent.";
        return false;
    }

    if (wouldCreateHierarchyCycle(item, newParent)) {
        if (reason) {
            *reason = QString("Move failed: '%1' cannot be moved into itself or its descendants.")
                          .arg(item->name());
        }
        return false;
    }

    if (!validatePlacement(item->type, newParent, item, reason))
        return false;
    const auto authoring = validateNewAuthoring(*this, *item, newParent);
    if (!authoring) {
        if (reason) *reason = authoring.message;
        return false;
    }

    return validateStructuralPlacement(item->type, newParent, reason, item);
}

bool ProjectManager::createProject(const ProjectConfig& config)
{
    if (PackGenerationRecordStore::instance().isExporting()) return false;
    QString platformError;
    if (!ProjectPlatformSemantics::validatePlatforms(config.platforms, &platformError)) {
        emit errorOccurred(platformError);
        return false;
    }
    if (!validateProjectTemplate(config, &platformError)) {
        emit errorOccurred(platformError);
        return false;
    }
    drainPendingDestruction();

    QDir dir(config.location);
    QString projectRoot = dir.filePath(config.name);
    auto acquisition = ProjectInstance::acquire(
        QDir(projectRoot).filePath(config.name + QStringLiteral(".hsp")));
    if (acquisition.status != ProjectInstance::Status::Acquired) {
        emit errorOccurred(acquisition.status == ProjectInstance::Status::Forwarded
                               ? tr("This project is already open in another Studio window.")
                               : acquisition.error);
        return false;
    }
    if (!QDir(projectRoot).entryList({QStringLiteral("*.hsp")}, QDir::Files).isEmpty()) {
        emit errorOccurred(tr("The directory already contains a project."));
        return false;
    }

    if (!createDirectoryStructure(projectRoot))
    {
        emit errorOccurred("Failed to create project directory structure.");
        return false;
    }

    if (m_currentProject && !closeProject())
        return false;
    AssetRegistry::instance().setProjectRoot(projectRoot);
    qDebug() << "[ProjectManager] New project root set to:" << projectRoot;

    QString writeError;
    if (!createMainProjectFile(config, projectRoot, writeError)) {
        emit errorOccurred(writeError);
        return false;
    }

    return loadProject(QDir(projectRoot).filePath(config.name + ".hsp"));
}

bool ProjectManager::createDirectoryStructure(const QString& projectRoot)
{
    QDir dir(projectRoot);
    if (dir.exists())
    {
    }
    else
    {
        if (!dir.mkpath(".")) return false;
    }

    for (const QString& subDir : getStandardDirectories())
    {
        if (!dir.mkpath(subDir)) return false;
    }

    return true;
}

bool ProjectManager::createMainProjectFile(const ProjectConfig& config, const QString& projectRoot, QString& error)
{
    ProjectSerializer serializer;
    ProjectData project;
    project.name = config.name;
    project.projectPath = QDir(projectRoot).filePath(config.name + QStringLiteral(".hsp"));
    project.platforms = config.platforms;
    project.sampleRate = config.sampleRate;
    project.channelConfig = config.channelConfig;

    const QDir buses(ProjectLoaderInternal::busFolderAbs(projectRoot));
    if (!buses.entryList({QStringLiteral("*.vp")}, QDir::Files).isEmpty()
        && !ProjectLoaderInternal::loadBussesPacksImpl(projectRoot, project, serializer, &error))
        return false;
    ensureDefaultMasterBus(project);
    if (!ProjectLoaderInternal::loadActions(projectRoot, project, serializer, &error)) return false;
    for (const auto& spec : ProjectLoaderInternal::s3Specs()) {
        if (!ProjectLoaderInternal::loadS3Hierarchy(projectRoot, spec, project, serializer, &error)) return false;
    }
    if (!ProjectLoaderInternal::loadLayersPacksImpl(projectRoot, project, serializer, &error)) return false;
    ConversionDefaults::createProjectPresets(project);
    if (!config.templateId.isEmpty() && !config.templateData.isEmpty()
        && !TemplateApplyService::seedTemplateInto(project, config.templateData, &error))
        return false;

    ensureUniqueObjectIds(project);
    if (!project.registry().loadFromProject(project, &error)) return false;
    if (!serializer.prepareReferenceWrite(project)) {
        error = serializer.lastError();
        return false;
    }
    if (!saveProjectBuckets(projectRoot, project, serializer, error)) return false;
    if (!serializer.saveProject(project.projectPath, project)) {
        error = serializer.lastError();
        return false;
    }
    return true;
}

void ProjectManager::drainPendingDestruction()
{
    if (m_runtimeCloseRevision)
        return;
    if (m_pendingDestruction) {
        m_pendingDestruction.reset();
        qDebug() << "[ProjectManager] Pending project destruction drained at"
                    " create/load entry.";
    }
    m_closing = false;
}

void ProjectManager::clearRuntimeCloseState()
{
    auto& audio = AudioEngine::instance();
    audio.clearRuntimeObjects();
    audio.clearRuntimeMedia();
    audio.resetListenerTransformCache();
    m_runtimeCloseRevision.reset();
    m_pendingDestruction.reset();
    m_projectInstance.reset();
    m_closing = false;
}

void ProjectManager::commitQueuedPreparedProject()
{
    if (!m_queuedPreparedProject)
        return;
    PreparedProject prepared = std::move(*m_queuedPreparedProject);
    m_queuedPreparedProject.reset();
    if (!commitPreparedProject(std::move(prepared)))
        return;
    startWatchingCurrentProject();
    publishProjectOpened();
}

void ProjectManager::cancelQueuedPreparedProject(const QString& projectPath)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (m_queuedPreparedProject && m_queuedPreparedProject->project
        && m_queuedPreparedProject->project->projectPath == projectPath) {
        // Drop the replacement, but retain the old world's close barrier and lease.
        // PreparedProject destruction also rolls back an uncommitted upgrade.
        m_queuedPreparedProject.reset();
    }
}

void ProjectManager::finishRuntimeCloseIfReady()
{
    if (!m_runtimeCloseRevision)
        return;
    const auto barrier = AudioEngine::instance().runtimeSyncCoordinator()
        .barrier(*m_runtimeCloseRevision);
    if (barrier.state == RuntimeSyncCoordinator::RevisionBarrierState::Pending)
        return;

    // Every other barrier state is terminal for this close, so the close must
    // complete here: the only re-entry is a queued barrierChanged, and a
    // terminal barrier never changes again.
    const bool rejected =
        barrier.state == RuntimeSyncCoordinator::RevisionBarrierState::Failed
        || barrier.state
            == RuntimeSyncCoordinator::RevisionBarrierState::Superseded;
    clearRuntimeCloseState();
    if (rejected) {
        emit errorOccurred(QStringLiteral(
            "Runtime rejected the project-close Current World barrier"));
        AudioEngine::instance().stopOutput();
    }
    commitQueuedPreparedProject();
}

void ProjectManager::finishRuntimePreparationIfReady()
{
    if (!m_pendingRuntimePreparation)
        return;
    auto& coordinator = AudioEngine::instance().runtimeSyncCoordinator();
    const auto barrier = coordinator.barrier(
        m_pendingRuntimePreparation->revision);
    if (barrier.projectSessionId
            != m_pendingRuntimePreparation->projectSessionId
        || barrier.runtimeEpoch
            != m_pendingRuntimePreparation->runtimeEpoch) {
        m_runtimePrepared = false;
        m_pendingRuntimePreparation.reset();
        return;
    }
    if (barrier.state
        == RuntimeSyncCoordinator::RevisionBarrierState::RuntimeUnavailable) {
        m_runtimePrepared = false;
        auto finished = std::move(m_pendingRuntimePreparation->finished);
        const QPointer<QObject> context =
            m_pendingRuntimePreparation->context;
        m_pendingRuntimePreparation.reset();
        if (context && finished)
            finished();
        return;
    }
    if (barrier.state
            == RuntimeSyncCoordinator::RevisionBarrierState::Failed
        || barrier.state
            == RuntimeSyncCoordinator::RevisionBarrierState::Superseded) {
        m_runtimePrepared = false;
        auto finished = std::move(m_pendingRuntimePreparation->finished);
        const QPointer<QObject> context =
            m_pendingRuntimePreparation->context;
        m_pendingRuntimePreparation.reset();
        if (context && finished)
            finished();
        return;
    }
    if (barrier.state != RuntimeSyncCoordinator::RevisionBarrierState::Ready)
        return;

    m_runtimePrepared = true;
    auto finished = std::move(m_pendingRuntimePreparation->finished);
    const QPointer<QObject> context = m_pendingRuntimePreparation->context;
    m_pendingRuntimePreparation.reset();
    if (context && finished)
        finished();
}

PreparedProject ProjectManager::prepareProject(const ProjectConfig& config,
                                               std::function<bool()> cancelled)
{
    if (cancelled && cancelled())
        return {};
    PreparedProject failed;
    if (!ProjectPlatformSemantics::validatePlatforms(config.platforms, &failed.error))
        return failed;
    if (!validateProjectTemplate(config, &failed.error))
        return failed;
    const QString projectRoot = QDir(config.location).filePath(config.name);
    QDir root(projectRoot);
    if (root.exists()) {
        failed.error = QStringLiteral("A folder with this project name already exists");
        return failed;
    }
    if (cancelled && cancelled())
        return {};
    if (!root.mkpath(QStringLiteral("."))) {
        failed.error = QStringLiteral("Failed to create project directory structure");
        return failed;
    }
    for (const QString& directory : getStandardDirectories()) {
        if (!root.mkpath(directory)) {
            failed.error = QStringLiteral("Failed to create project directory structure");
            return failed;
        }
    }

    if (!createMainProjectFile(config, projectRoot, failed.error)) return failed;
    return prepareProject(root.filePath(config.name + QStringLiteral(".hsp")),
                          false, {}, {}, std::move(cancelled));
}

PreparedProject ProjectManager::prepareProject(const QString& filePath,
                                               bool allowUpgrade,
                                               ProjectUpgradeProgressCallback upgradeProgress,
                                               ProjectUpgradeApprovalCallback upgradeApproval,
                                               std::function<bool()> cancelled,
                                               ProjectContractReadContext* context,
                                               ProjectSerializer::LoadMode mode)
{
    return ProjectLoader::prepareProject(filePath, allowUpgrade,
        std::move(upgradeProgress), std::move(upgradeApproval), std::move(cancelled), context, mode);
}

bool ProjectManager::commitPreparedProject(PreparedProject&& prepared)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (PackGenerationRecordStore::instance().isExporting()) {
        prepared.error = QStringLiteral("The project cannot change while packs are being exported.");
        return false;
    }
    if (!prepared.project || !prepared.folderSaveState)
        return false;

    auto itemSaveState = std::make_unique<ProjectItemSaveState>();
    if (!itemSaveState->markSaved(*prepared.project)) {
        emit errorOccurred(QStringLiteral("Cannot capture saved project object content"));
        return false;
    }

    QString referenceError;
    if (!validatePlaybackReferences(*prepared.project, &referenceError)) {
        emit errorOccurred(referenceError);
        return false;
    }

    std::unique_ptr<ProjectSaveBaseline> saveBaseline;
    if (prepared.loadedDocuments.isEmpty()) {
        itemSaveState->invalidate();
    } else {
        QString baselineError;
        saveBaseline = captureSaveBaseline(*prepared.project, *itemSaveState,
            prepared.loadedDocuments, std::move(prepared.validationContext),
            prepared.upgrade.changed, &baselineError);
        if (!saveBaseline) {
            emit errorOccurred(baselineError);
            return false;
        }
    }

    drainPendingDestruction();
    if (m_runtimeCloseRevision) {
        m_queuedPreparedProject.emplace(std::move(prepared));
        return true;
    }
    if (m_currentProject) {
        if (!closeProject())
            return false;
        if (m_runtimeCloseRevision) {
            m_queuedPreparedProject.emplace(std::move(prepared));
            return true;
        }
        drainPendingDestruction();
    }
    const QString projectRoot = QFileInfo(prepared.project->projectPath).absolutePath();
    AssetRegistry& assetRegistry = AssetRegistry::instance();
    assetRegistry.setProjectRoot(projectRoot);
    if (assetRegistry.projectRoot() != projectRoot) {
        emit errorOccurred(QStringLiteral("Failed to initialize project asset directories."));
        return false;
    }
    if (AudioEngine::instance().runtimeSyncCoordinator().beginProjectSession()
        == RuntimeSyncCoordinator::AllocationState::IdentityExhausted) {
        prepared.rollbackUpgrade();
        emit errorOccurred(ProjectUpgradeMessages::userMessage(QStringLiteral(
            "Runtime project-session identity exhausted"), true));
        return false;
    }
    if (prepared.upgradePending) {
        ProjectUpgradeManager upgradeManager;
        QString upgradeError;
        if (!upgradeManager.finalize(prepared.upgrade, &upgradeError)) {
            prepared.rollbackUpgrade();
            emit errorOccurred(ProjectUpgradeMessages::userMessage(upgradeError, true));
            return false;
        }
        prepared.releaseUpgradeRecovery();
    }
    m_currentProject = std::move(prepared.project);
    m_saveBaseline = std::move(saveBaseline);
    m_externalSavePaths.clear();
    m_projectInstance = std::move(prepared.instance);
    m_folderSaveState = std::move(prepared.folderSaveState);
    m_itemSaveState = std::move(itemSaveState);
    m_projectIndex = std::move(prepared.index);
    m_integrityScanner = std::move(prepared.integrityScanner);
    m_closing = false;
    m_runtimePrepared = false;
    PackExportSelectionStore::instance().openProject(*m_currentProject);
    if (prepared.upgrade.changed)
        resetUpgradedProjectCache(projectRoot, prepared.assets, prepared.upgrade.migratedAssetRegistry,
                                  m_saveBaseline.get());
    PackArtifactCache::instance().openProject(*m_currentProject);
    PackGenerationRecordStore::instance().clear();

    assetRegistry.replaceSnapshot(projectRoot, prepared.assets);
    assetRegistry.setPlatforms(m_currentProject->platforms);
    assetRegistry.markAllCommitted();
    if (m_saveBaseline)
        m_saveBaseline->assetRegistry = assetRegistry.toJson();
    clampProjectSourceFades(*m_currentProject);

    if (!prepared.integrityReport.issues.empty()) {
        LogService::logWarning(LogCategory::File,
            IntegrityScanner::summarize(prepared.integrityReport));
    }

    for (const QString& diagnostic : prepared.diagnostics)
        emit warningOccurred(ProjectUpgradeMessages::userMessage(diagnostic));
    emit projectSessionOpened();
    return true;
}

void ProjectManager::publishProjectOpened()
{
    if (!m_currentProject)
        return;
    emit projectOpened(m_currentProject.get());
    HubIntake::recordProjectOpened(m_currentProject->projectPath);
}

void ProjectManager::startWatchingCurrentProject()
{
    if (!m_currentProject)
        return;
    m_fileWatcher.startWatching(QFileInfo(m_currentProject->projectPath).absolutePath());
}

bool ProjectManager::loadProject(const QString& filePath, bool allowUpgrade,
                                 QString* error, bool* forwarded)
{
    if (error)
        error->clear();
    if (forwarded)
        *forwarded = false;
    if (PackGenerationRecordStore::instance().isExporting()) {
        if (error)
            *error = QStringLiteral("The project cannot change while packs are being exported.");
        return false;
    }
    auto acquisition = ProjectInstance::acquire(filePath);
    if (acquisition.status != ProjectInstance::Status::Acquired) {
        if (forwarded)
            *forwarded = acquisition.status == ProjectInstance::Status::Forwarded;
        if (error)
            *error = acquisition.error;
        return false;
    }
    if (m_startupProgressCallback)
        m_startupProgressCallback(StartupPhase::ReadingProject);
    PreparedProject prepared = prepareProject(filePath, allowUpgrade);
    prepared.instance = std::move(acquisition.instance);
    if (!prepared.project) {
        if (error)
            *error = prepared.error;
        if (!prepared.error.isEmpty())
            emit errorOccurred(ProjectUpgradeMessages::userMessage(prepared.error, true));
        return false;
    }
    if (m_startupProgressCallback)
        m_startupProgressCallback(StartupPhase::LoadingProjectContent);
    if (!commitPreparedProject(std::move(prepared)))
        return false;
    startWatchingCurrentProject();
    if (m_startupProgressCallback)
        m_startupProgressCallback(StartupPhase::PreparingRuntime);
    publishProjectOpened();
    return true;
}

std::unique_ptr<ProjectSaveBaseline> ProjectManager::captureSaveBaseline(
    ProjectData& project, ProjectItemSaveState& itemSaveState,
    const QHash<QString, QByteArray>& loadedDocuments,
    ProjectContractReadContext validationContext, bool upgraded, QString* error)
{
    auto baseline = std::make_unique<ProjectSaveBaseline>();
    baseline->context = std::move(validationContext);
    baseline->projectPath = project.projectPath;
    const QDir root(QFileInfo(baseline->projectPath).absolutePath());
    const auto captureBytes = [&](const QString& path, const QByteArray& bytes) {
        const QString relative = root.relativeFilePath(path);
        baseline->files.insert(relative, bytes);
        baseline->hashes.insert(relative, QCryptographicHash::hash(bytes, QCryptographicHash::Sha256));
    };
    for (auto document = loadedDocuments.cbegin(); document != loadedDocuments.cend(); ++document) {
        const QString relative = root.relativeFilePath(document.key());
        if (!ProjectDataPolicy::isSafeRelativePath(relative)) {
            if (error) *error = QStringLiteral("Loaded project document is outside the project: %1")
                .arg(document.key());
            return {};
        }
        captureBytes(document.key(), document.value());
    }
    const QString projectFileName = QFileInfo(baseline->projectPath).fileName();
    if (!baseline->files.contains(projectFileName)) {
        if (error) *error = QStringLiteral("Loaded project document bytes are missing: %1")
            .arg(baseline->projectPath);
        return {};
    }
    const auto captureFile = [&](const QString& path) -> bool {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            if (error) *error = QStringLiteral("Cannot read saved project file: %1").arg(path);
            return {};
        }
        captureBytes(path, file.readAll());
        return true;
    };
    auto directories = getStandardDirectories();
    directories.append(QStringLiteral(".cache/asset_registry"));
    for (const QString& directory : directories) {
        if (!QDir(root.filePath(directory)).exists()) continue;
        baseline->directories.insert(directory);
        QDirIterator entries(root.filePath(directory),
            QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
            QDirIterator::Subdirectories);
        while (entries.hasNext()) {
            entries.next();
            if (entries.fileInfo().isSymLink()) {
                if (error) *error = QStringLiteral("Cannot save a project containing a symbolic link: %1")
                    .arg(entries.filePath());
                return {};
            }
            if (entries.fileInfo().isDir())
                baseline->directories.insert(root.relativeFilePath(entries.filePath()));
            else if (entries.fileInfo().suffix().compare(QStringLiteral("vp"), Qt::CaseInsensitive) != 0
                && entries.fileInfo().suffix().compare(QStringLiteral("hsp"), Qt::CaseInsensitive) != 0
                && !captureFile(entries.filePath())) return {};
        }
    }
    QHash<QString, QJsonObject> documents;
    for (auto it = baseline->files.cbegin(); it != baseline->files.cend(); ++it)
        if (it.key().endsWith(QStringLiteral(".vp"), Qt::CaseInsensitive))
            documents.insert(it.key(), QJsonDocument::fromJson(it.value()).object());
    const auto projectDocument = QJsonDocument::fromJson(
        baseline->files.value(projectFileName)).object();
    const auto errors = ProjectContractRegistry::instance().validateSnapshot(
        root.path(), projectDocument, true, documents, &baseline->context, &baseline->validation,
        projectFileName, false);
    if (!errors.isEmpty()) {
        if (error) *error = errors.first();
        return {};
    }
    if (!itemSaveState.ensurePrepared(project)) return {};
    if (!upgraded) baseline->omissionSources.insert(project.projectId, projectDocument);
    auto& serializer = itemSaveState.serializer();
    bool missingDocument = false;
    const auto checkItem = [&](auto&& self, ProjectItem& item, int order) -> bool {
        const QString path = root.relativeFilePath(project.objectFilePath(&item));
        auto document = serializer.itemDocument(item, project.projectId, order,
                                                itemSaveState.savedItem(item.guid()));
        if (document.isEmpty()) {
            if (error) *error = serializer.lastError();
            return {};
        }
        if (!upgraded) {
            const auto id = item.guid().toString(QUuid::WithoutBraces);
            const auto source = baseline->validation.documentById(id);
            const auto preserved = ProjectSerializer::preserveOmittedDefaults(document, source);
            if (preserved != document) {
                baseline->omissionSources.insert(id, source);
                document = preserved;
            }
        }
        if (!documents.contains(path)) missingDocument = true;
        else if (documents.value(path) != document) baseline->normalizedDocuments.insert(item.guid());
        for (size_t i = 0; i < item.children().size(); ++i)
            if (!self(self, *item.children()[i], static_cast<int>(i))) return {};
        return true;
    };
    for (const auto bucket : ItemTypeCatalog::allBuckets()) {
        const auto* bindings = project.getBucketForFolder(ItemTypeCatalog::folderNameOf(bucket));
        if (!bindings) continue;
        for (size_t i = 0; i < bindings->size(); ++i)
            if ((*bindings)[i].rootItem
                && !checkItem(checkItem, *(*bindings)[i].rootItem, static_cast<int>(i))) return {};
    }
    if (missingDocument) itemSaveState.invalidate();
    return baseline;
}

bool ProjectManager::saveProject()
{
    return saveProjectInternal(false, nullptr);
}

bool ProjectManager::saveProjectAs(const QString& path, QString* error, bool* forwarded)
{
    if (error) error->clear();
    if (forwarded) *forwarded = false;
    if (!m_currentProject || path.trimmed().isEmpty()) {
        if (error) *error = tr("An open project and a destination file are required.");
        return false;
    }
    const QFileInfo destination(path);
    if (destination.suffix().compare(QStringLiteral("hsp"), Qt::CaseInsensitive) != 0
        || destination.isDir() || destination.isSymLink()) {
        if (error) *error = tr("Choose a .hsp project file as the destination.");
        return false;
    }
    const auto file = QDir::cleanPath(destination.absoluteFilePath());
    auto acquisition = ProjectInstance::acquire(file, forwarded ? ProjectInstance::ActivationPolicy::Allow
                                                               : ProjectInstance::ActivationPolicy::Deny);
    if (acquisition.status != ProjectInstance::Status::Acquired) {
        if (forwarded) *forwarded = acquisition.status == ProjectInstance::Status::Forwarded;
        if (error) *error = acquisition.error;
        return false;
    }
    const QString previousPath = m_currentProject->projectPath;
    if (destination == QFileInfo(previousPath))
        return saveProjectInternal(false, error);
    const QDir directory = destination.absoluteDir();
    if (directory.exists() && (!directory.isReadable()
        || !directory.entryList({QStringLiteral("*.hsp")}, QDir::Files | QDir::Hidden | QDir::System).isEmpty())) {
        if (error) *error = tr("Choose a new project directory. The destination must be readable and contain no .hsp project.");
        return false;
    }
    const QString previousName = m_currentProject->name;
    const bool relocateSources = ProjectInstance::identityForProject(file)
        != ProjectInstance::identityForProject(previousPath);
    const bool wasWatching = m_fileWatcher.isWatching();
    m_currentProject->projectPath = file;
    m_currentProject->name = destination.baseName();
    if (!saveProjectInternal(relocateSources, error)) {
        m_currentProject->projectPath = previousPath;
        m_currentProject->name = previousName;
        if (wasWatching) startWatchingCurrentProject();
        return false;
    }
    m_projectInstance = std::move(acquisition.instance);
    return true;
}

bool ProjectManager::saveProjectInternal(bool relocateSources, QString* error)
{
    QString saveError;
    const auto fail = [&](const QString& message) {
        if (error) *error = message;
        emit errorOccurred(message);
        return false;
    };
    if (PackGenerationRecordStore::instance().isExporting())
        return fail(tr("A pack build is in progress."));
    if (!m_currentProject || !m_itemSaveState) return fail(tr("No project is ready to save."));
    if (!SourceFileSystem::recoverDiscard(&saveError)) return fail(saveError);
    PropertyEditSession::finishAllActive(true);
    m_fileWatcher.refreshSources();
    for (auto* item : m_itemSaveState->refreshPending(*m_currentProject))
        emit itemPropertyChanged(item, QStringLiteral("dirty"));
    if (!m_itemSaveState->ensurePrepared(*m_currentProject))
        return fail(QStringLiteral("Cannot prepare project document references"));

    const QDir projectRoot(QFileInfo(m_currentProject->projectPath).absolutePath());
    if (PathUtils::assetRegistryFilePath(projectRoot.absolutePath()).isEmpty())
        return fail(QStringLiteral("The asset registry path contains a filesystem link"));
    const QString projectFileName = QFileInfo(m_currentProject->projectPath).fileName();
    const QString registryDirectory = QStringLiteral(".cache/asset_registry");
    const QString registryPath = registryDirectory + QStringLiteral("/assets.json");
    const bool sameProject = m_saveBaseline
        && m_saveBaseline->projectPath == m_currentProject->projectPath;
    const auto* baseline = sameProject ? m_saveBaseline.get() : nullptr;
    const bool full = !baseline || m_itemSaveState->requiresFullSave();
    auto& serializer = m_itemSaveState->serializer();
    ProjectSavePlan plan;
    QMap<uint32_t, QString> stagedSourceAssets;
    for (const auto& asset : AssetRegistry::instance().snapshot())
        stagedSourceAssets.insert(asset.sourceID, asset.relativePath);
    plan.projectDocument = serializer.projectDocument(
        m_currentProject->projectPath, *m_currentProject, &stagedSourceAssets);
    if (plan.projectDocument.isEmpty()) return fail(serializer.lastError());
    if (m_saveBaseline) plan.projectDocument = m_saveBaseline->preserveDocument(plan.projectDocument);

    const auto addDocument = [&](const QString& path, const QJsonObject& document) {
        plan.addDocument(path, m_saveBaseline ? m_saveBaseline->preserveDocument(document) : document,
                         baseline, m_externalSavePaths.contains(path));
    };

    std::unique_ptr<QTemporaryDir> stagedDirectory;
    QHash<QString, QByteArray> completeFiles;
    QSet<QString> replacedDirectories;
    const auto previousDocumentBindings = full ? m_currentProject->documentBindings
                                               : QHash<QUuid, ProjectDocumentBinding>{};
    auto restoreDocumentBindings = qScopeGuard([&] {
        if (full) m_currentProject->documentBindings = previousDocumentBindings;
    });
    if (full) {
        stagedDirectory = std::make_unique<QTemporaryDir>();
        if (!stagedDirectory->isValid())
            return fail(QStringLiteral("Cannot prepare project save directory"));
        if (!ObjectRegistry::validateProject(*m_currentProject, &saveError)
            || !validatePlaybackReferences(*m_currentProject, &saveError)
            || !ProjectPlatformSemantics::validateProject(*m_currentProject, &saveError))
            return fail(saveError);
        const auto groupValidation = validateFieldGroupProject(*m_currentProject);
        if (!groupValidation.ok()) return fail(groupValidation.diagnostics.front().message);
        const QDir stagedRoot(stagedDirectory->path());
        if (!m_folderSaveState->stage(*m_currentProject, stagedRoot.path(), &saveError))
            return fail(saveError);
        if (!copyDirectoryTree(projectRoot.filePath(registryDirectory),
                               stagedRoot.filePath(registryDirectory)))
            return fail(QStringLiteral("Cannot prepare the asset registry for saving"));
        ProjectSaveSnapshot snapshot(stagedRoot.path());
        snapshot.prepareDirectoryLayout();
        if (!saveProjectBuckets(stagedRoot.path(), *m_currentProject, serializer, saveError, &snapshot, &plan.serializedItems))
            return fail(saveError);
        QDirIterator entries(stagedRoot.path(),
            QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
            QDirIterator::Subdirectories);
        while (entries.hasNext()) {
            entries.next();
            const QString relative = stagedRoot.relativeFilePath(entries.filePath());
            if (entries.fileInfo().isDir()) {
                plan.directories.insert(relative);
            } else {
                QFile file(entries.filePath());
                if (!file.open(QIODevice::ReadOnly))
                    return fail(QStringLiteral("Cannot read staged file: %1").arg(relative));
                const auto bytes = file.readAll();
                completeFiles.insert(relative, bytes);
                if (relative.endsWith(QStringLiteral(".vp")))
                    addDocument(relative, QJsonDocument::fromJson(bytes).object());
                else
                    plan.addFile(relative, bytes, baseline, m_externalSavePaths.contains(relative));
                plan.permissions.insert(relative, file.permissions());
            }
        }
        for (auto it = snapshot.documents().cbegin(); it != snapshot.documents().cend(); ++it) {
            addDocument(it.key(), it.value());
            completeFiles.insert(it.key(), snapshot.files().value(it.key()));
            plan.permissions.insert(it.key(), snapshot.permissions(it.key()));
        }
        if (baseline) {
            for (auto it = baseline->files.cbegin(); it != baseline->files.cend(); ++it)
                if (it.key() != projectFileName && it.key() != registryPath
                    && !completeFiles.contains(it.key())) plan.removed.insert(it.key());
            replacedDirectories = baseline->directories;
        } else {
            auto roots = getStandardDirectories();
            roots.append(registryDirectory);
            for (const auto& directory : roots) {
                if (!QDir(projectRoot.filePath(directory)).exists()) continue;
                replacedDirectories.insert(directory);
                QDirIterator targets(projectRoot.filePath(directory),
                    QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
                while (targets.hasNext()) {
                    targets.next();
                    if (targets.fileInfo().isSymLink())
                        return fail(QStringLiteral("Cannot replace a symbolic link: %1").arg(targets.filePath()));
                    const QString relative = projectRoot.relativeFilePath(targets.filePath());
                    if (targets.fileInfo().isDir()) replacedDirectories.insert(relative);
                    else if (relative != registryPath && !completeFiles.contains(relative))
                        plan.removed.insert(relative);
                }
            }
        }
        for (auto* binding : m_currentProject->allDocumentBindings())
            if (!binding->filePath.isEmpty())
                binding->filePath = projectRoot.filePath(stagedRoot.relativeFilePath(binding->filePath));
    } else {
        plan.directories = baseline->directories;
        plan.acceptedItems = m_itemSaveState->candidates() | baseline->normalizedDocuments;
        QSet<QUuid> documentItems;
        for (const auto& guid : plan.acceptedItems) {
            auto* item = m_itemSaveState->findItem(*m_currentProject, guid);
            if (!item) return fail(QStringLiteral("A changed project object no longer exists"));
            const auto serialized = serializer.projectItemToJson(*item, false);
            if (serialized.isEmpty()) return fail(serializer.lastError());
            plan.serializedItems.insert(guid, serialized);
            while (item && m_currentProject->objectFilePath(item).isEmpty()) item = item->parent();
            if (item) documentItems.insert(item->guid());
        }
        for (const auto& path : m_externalSavePaths) {
            const auto document = baseline->validation.documents().value(path);
            const QUuid guid(document.value(QStringLiteral("harkenDocument")).toObject()
                .value(QStringLiteral("id")).toString());
            if (!guid.isNull() && m_itemSaveState->findItem(*m_currentProject, guid)) documentItems.insert(guid);
            else if (baseline->files.contains(path)) plan.files.insert(path, baseline->files.value(path));
            else if (QFileInfo(projectRoot.filePath(path)).isFile()) plan.removed.insert(path);
        }
        for (const auto& guid : documentItems) {
            const auto* item = m_itemSaveState->findItem(*m_currentProject, guid);
            const QString path = projectRoot.relativeFilePath(m_currentProject->objectFilePath(item));
            const auto previous = baseline->validation.documents().value(path);
            const int order = previous.value(QStringLiteral("content")).toObject()
                .value(QStringLiteral("order")).toInt();
            const auto document = serializer.itemDocument(*item, m_currentProject->projectId, order,
                                                          plan.serializedItems.value(guid));
            if (document.isEmpty()) return fail(serializer.lastError());
            addDocument(path, document);
        }
    }
    const QJsonObject assetRegistry = AssetRegistry::instance().toJson();
    plan.addFile(registryPath, ProjectSavePlan::encode(assetRegistry), baseline,
                 m_externalSavePaths.contains(registryPath));
    for (const auto& path : m_externalSavePaths)
        if (full && !completeFiles.contains(path) && path != projectFileName && path != registryPath
            && QFileInfo(projectRoot.filePath(path)).isFile()) plan.removed.insert(path);
    if (!baseline || plan.projectDocument != baseline->validation.projectRoot()
        || m_externalSavePaths.contains(projectFileName))
        plan.addFile(projectFileName, ProjectSavePlan::encode(plan.projectDocument), baseline,
                     m_externalSavePaths.contains(projectFileName));

    QSet<QString> removedDocuments;
    if (baseline)
        for (const auto& path : plan.removed)
            if (baseline->validation.documents().contains(path)) removedDocuments.insert(path);
    auto& contract = ProjectContractRegistry::instance();
    const auto errors = baseline
        ? contract.validateIncrementalSnapshot(projectRoot.path(), plan.projectDocument, true,
            plan.documents, removedDocuments, baseline->validation, &plan.validation,
            &m_saveBaseline->context, &plan.validationDetails)
        : contract.validateSnapshot(stagedDirectory->path(), plan.projectDocument, true,
            plan.documents, nullptr, &plan.validation, projectFileName);
    if (!errors.isEmpty()) return fail(errors.first());
    if (!full && plan.validationDetails.fullValidation) {
        if (!ObjectRegistry::validateProject(*m_currentProject, &saveError)
            || !validatePlaybackReferences(*m_currentProject, &saveError)
            || !ProjectPlatformSemantics::validateProject(*m_currentProject, &saveError))
            return fail(saveError);
        const auto groupValidation = validateFieldGroupProject(*m_currentProject);
        if (!groupValidation.ok()) return fail(groupValidation.diagnostics.front().message);
    }

    ProjectTransaction::DeltaPlan transactionPlan;
    if (relocateSources) {
        const QString mediaDirectory = QString::fromLatin1(PathUtils::AUDIO_SOURCES_DIR);
        const QDir sourceRoot(AssetRegistry::instance().projectRoot());
        QStringList directories{mediaDirectory};
        while (!directories.isEmpty()) {
            const QString path = directories.takeLast();
            const QFileInfo directory(sourceRoot.filePath(path));
            if (!directory.isDir() || directory.isSymLink() || directory.isJunction()) continue;
            if (!directory.isReadable()) return fail(tr("Cannot read audio source folder: %1").arg(path));
            transactionPlan.directories.append({path, true});
            const auto children = QDir(directory.absoluteFilePath()).entryInfoList(
                QDir::Dirs | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
            for (const auto& child : children)
                directories.append(path + QLatin1Char('/') + child.fileName());
        }
        for (const auto& asset : AssetRegistry::instance().snapshot()) {
            const auto source = SourceFileSystem::absolutePath(asset.relativePath);
            if (source.isEmpty())
                return fail(tr("Invalid audio source path: %1").arg(asset.relativePath));
            const QString target = mediaDirectory + QLatin1Char('/') + asset.relativePath;
            if (QFileInfo::exists(source))
                transactionPlan.writes.append({target, {}, {}, source});
            else
                transactionPlan.readSet.append({target, {}, false});
        }
    }
    QSet<QString> writeKeys;
    QHash<QString, QByteArray> committedHashes;
    for (auto it = plan.files.cbegin(); it != plan.files.cend(); ++it) {
        transactionPlan.writes.append({it.key(), it.value(), plan.permissions.value(it.key())});
        writeKeys.insert(BucketFolderStore::pathComparisonKey(it.key()));
        committedHashes.insert(projectRoot.filePath(it.key()),
            QCryptographicHash::hash(it.value(), QCryptographicHash::Sha256));
    }
    for (const auto& path : plan.removed) {
        if (writeKeys.contains(BucketFolderStore::pathComparisonKey(path))) continue;
        transactionPlan.deletes.append(path);
        writeKeys.insert(BucketFolderStore::pathComparisonKey(path));
        committedHashes.insert(projectRoot.filePath(path), {});
    }
    if (full) {
        for (const auto& path : plan.directories)
            if (!baseline || !baseline->directories.contains(path))
                transactionPlan.directories.append({path, true});
        for (const auto& path : replacedDirectories)
            if (!plan.directories.contains(path)) transactionPlan.directories.append({path, false});
    }
    if (baseline) {
        for (const auto& path : plan.validationDetails.readPaths) {
            if (writeKeys.contains(BucketFolderStore::pathComparisonKey(path))) continue;
            if (!baseline->hashes.contains(path))
                return fail(QStringLiteral("Missing saved dependency: %1").arg(path));
            transactionPlan.readSet.append({path, baseline->hashes.value(path), true});
        }
    }
    std::unique_ptr<ProjectItemSaveState> fullItemState;
    QHash<QUuid, QJsonObject> acceptedStates;
    if (full) {
        fullItemState = std::make_unique<ProjectItemSaveState>();
        if (!fullItemState->markSaved(*m_currentProject, serializer, plan.serializedItems))
            return fail(QStringLiteral("Cannot capture saved project object content"));
    } else if (!m_itemSaveState->prepareAccepted(*m_currentProject, plan.acceptedItems,
                                                serializer, plan.serializedItems, &acceptedStates)) {
        return fail(QStringLiteral("Cannot capture saved project object content"));
    }

    if (!transactionPlan.writes.isEmpty() || !transactionPlan.deletes.isEmpty()
        || !transactionPlan.directories.isEmpty()) {
        auto transaction = ProjectTransaction::beginDelta(m_currentProject->projectPath,
                                                          transactionPlan, &saveError);
        if (!transaction) return fail(saveError);
        const bool resumeWatcher = m_fileWatcher.beginProjectWrite(projectRoot.path(), transaction->changedPaths());
        bool committed = false;
        const auto restoreWatcher = qScopeGuard([&] {
            if (resumeWatcher) m_fileWatcher.endProjectWrite(committed ? committedHashes : QHash<QString, QByteArray>{});
        });
        if (!transaction->applyDelta(&saveError)
            || (relocateSources && !SourceFileSystem::discardChanges(&saveError, nullptr, true))
            || !transaction->commit(false, &saveError)) {
            QString rollbackError;
            if (!transaction->rollback(&rollbackError)) emit errorOccurred(rollbackError);
            if (relocateSources && !SourceFileSystem::recoverDiscard(&rollbackError)) emit errorOccurred(rollbackError);
            return fail(saveError);
        }
        committed = true;
    } else if (!ProjectTransaction::verifyReadSet(m_currentProject->projectPath,
                                                 transactionPlan.readSet, &saveError)) {
        return fail(saveError);
    }
    restoreDocumentBindings.dismiss();
    if (full) {
        m_itemSaveState = std::move(fullItemState);
        m_folderSaveState->markSaved(*m_currentProject);
    } else {
        m_itemSaveState->publishAccepted(acceptedStates);
    }
    m_currentProject->sourceAssets = std::move(stagedSourceAssets);
    m_currentProject->documentHeader = plan.projectDocument.value(QStringLiteral("harkenDocument")).toObject();
    for (auto it = plan.documents.cbegin(); it != plan.documents.cend(); ++it) {
        const auto header = it->value(QStringLiteral("harkenDocument")).toObject();
        auto* item = m_itemSaveState->findItem(*m_currentProject, QUuid(header.value(QStringLiteral("id")).toString()));
        if (item) item->documentHeader = header;
    }
    if (full) {
        for (auto* binding : m_currentProject->allFileBindings())
            if (binding->rootItem) binding->rootItem->clearDirty();
    } else {
        for (const auto& guid : plan.acceptedItems)
            if (auto* item = m_itemSaveState->findItem(*m_currentProject, guid)) item->dirtyBit = false;
    }
    if (!sameProject) {
        auto next = std::make_unique<ProjectSaveBaseline>();
        if (m_saveBaseline) next->omissionSources = std::move(m_saveBaseline->omissionSources);
        m_saveBaseline = std::move(next);
    }
    m_saveBaseline->projectPath = m_currentProject->projectPath;
    for (const auto& path : plan.removed) {
        m_saveBaseline->files.remove(path);
        m_saveBaseline->hashes.remove(path);
    }
    for (auto it = plan.files.cbegin(); it != plan.files.cend(); ++it) {
        m_saveBaseline->files.insert(it.key(), it.value());
        m_saveBaseline->hashes.insert(it.key(), committedHashes.value(projectRoot.filePath(it.key())));
    }
    m_saveBaseline->directories = std::move(plan.directories);
    m_saveBaseline->assetRegistry = assetRegistry;
    m_saveBaseline->validation = std::move(plan.validation);
    m_saveBaseline->normalizedDocuments.clear();
    m_externalSavePaths.clear();
    SourceFileSystem::commitChanges();
    auto& registry = AssetRegistry::instance();
    if (relocateSources) {
        registry.replaceSnapshot(projectRoot.path(), registry.snapshot());
        PackExportSelectionStore::instance().relocateProject(*m_currentProject);
        PackArtifactCache::instance().openProject(*m_currentProject);
    }
    registry.markAllCommitted();
    UndoRedoManager::instance().setClean();
    emit projectSaved();
    return true;
}


bool ProjectManager::closeProject()
{
    if (PackGenerationRecordStore::instance().isExporting()) return false;
    if (m_currentProject)
    {
        PropertyEditSession::finishAllActive(false);
        PackGenerationRecordStore::instance().cancelExport();
        if (ProjectPackExporter::hasBackgroundExportInFlight())
        {
            qInfo() << "[ProjectManager] closeProject: waiting for in-flight"
                       " pack export to finish...";
            if (!ProjectPackExporter::waitForBackgroundExports(30000))
            {
                qWarning() << "[ProjectManager] closeProject: pack export"
                              " still running after 30s -- closing anyway"
                              " (export result will be discarded)";
                AudioEngine::instance().addExecError(
                    AudioEngine::ExecErrorDomain::Lifecycle, 1, 0, 0,
                    QString(), QStringLiteral("CLOSE_EXPORT_TIMEOUT"),
                    QStringLiteral("pack export still running after 30s -- "
                                   "project force-closed, export result "
                                   "discarded"));
            }
        }

        if (AudioEngine::instance().isInitialized())
        {
            auto& audio = AudioEngine::instance();
            audio.stopAll(0.0f);
        }

        auto& mediaPool = MediaPool::instance();
        mediaPool.beginSourceFileChange();
        const auto resumeReaders = qScopeGuard([&] { mediaPool.endSourceFileChange(); });
        const bool resumeWatcher = m_fileWatcher.isWatching();
        m_fileWatcher.stopWatching();
        const auto restoreWatcher = qScopeGuard([&] {
            if (resumeWatcher && m_currentProject)
                m_fileWatcher.startWatching(QFileInfo(m_currentProject->projectPath).absolutePath());
        });
        QString discardError;
        bool rollbackFailed = false;
        if (!SourceFileSystem::discardChanges(&discardError, &rollbackFailed)) {
            if (rollbackFailed) {
                UndoRedoManager::instance().clear();
                UndoRedoManager::instance().undoStack()->resetClean();
            }
            emit errorOccurred(discardError);
            return false;
        }
        m_closing = true;
        m_runtimePrepared = false;
        m_itemSaveState.reset();
        m_saveBaseline.reset();
        m_externalSavePaths.clear();
        UndoRedoManager::instance().clear();
        m_folderSaveState.reset();
        AssetRegistry::instance().clear();
        qDebug() << "[ProjectManager] AssetRegistry cleared.";

        m_projectIndex.reset();
        m_integrityScanner.reset();

        m_pendingResyncs.clear();
        m_resyncTimerScheduled = false;

        m_auditionOverlay.clearAll();
        m_variableRehearsal.clearAll();
        m_transitionRehearsal.clearAll();
        clearClipboard();

        PackExportSelectionStore::instance().closeProject();
        PackArtifactCache::instance().closeProject();
        PackGenerationRecordStore::instance().clear();
        m_pendingDestruction = std::shared_ptr<ProjectData>(std::move(m_currentProject));
        m_pendingRuntimePreparation.reset();
        emit projectClosed();
        auto& coordinator = AudioEngine::instance().runtimeSyncCoordinator();
        if (coordinator.beginProjectSession()
            == RuntimeSyncCoordinator::AllocationState::IdentityExhausted) {
            qCritical() << "[CurrentWorldSync] project session identity exhausted";
            auto& audio = AudioEngine::instance();
            audio.clearRuntimeObjects();
            audio.clearRuntimeMedia();
            audio.resetListenerTransformCache();
            m_pendingDestruction.reset();
            m_projectInstance.reset();
            m_closing = false;
            return true;
        }
        const auto allocation = coordinator.markCurrentWorldMutation();
        if (allocation.state
            == RuntimeSyncCoordinator::AllocationState::IdentityExhausted) {
            qCritical() << "[CurrentWorldSync] authoring revision identity exhausted";
            auto& audio = AudioEngine::instance();
            audio.clearRuntimeObjects();
            audio.clearRuntimeMedia();
            audio.resetListenerTransformCache();
            m_pendingDestruction.reset();
            m_projectInstance.reset();
            m_closing = false;
            return true;
        }
        m_runtimeCloseRevision = allocation.revision;
        coordinator.flushPendingMutationNow();
        finishRuntimeCloseIfReady();
    }
    else
    {
        AudioEngine::instance().addExecError(
            AudioEngine::ExecErrorDomain::Lifecycle, 1, 0, 0,
            QString(), QStringLiteral("CLOSE_NO_PROJECT"),
            QStringLiteral("closeProject called with no open project"));
    }
    return true;
}


namespace {
void remintEffectIdentities(ProjectItem& item)
{
    QHash<QUuid, QUuid> effectGuids;
    const auto remintEffects = [&](EffectChainLedger& ledger, FieldGroupScope) {
        auto effects = ledger.entries();
        for (auto& effect : effects) {
            if (!effectGuids.contains(effect.guid))
                effectGuids.insert(effect.guid, QUuid::createUuid());
            effect.guid = effectGuids.value(effect.guid);
        }
        ledger.replace(std::move(effects));
    };
    if (auto* mix = item.comp<VMixNode>()) {
        remintEffects(mix->effects, {});
        for (auto& [platform, effects] : mix->effectPlatforms)
            remintEffects(effects, {});
    }
    VisitAuthoredEffectChains(item.fieldGroups, remintEffects);
}

bool initializeRootFieldGroups(ProjectData& project, ProjectItem& item)
{
    if (!PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item.type))
        return true;
    const auto* master = project.busses().empty()
        ? nullptr : project.busses().front().rootItem.get();
    if (!master || master->type != ProjectItem::Type::Bus || master->guid().isNull())
        return false;
    item.fieldGroups = MakeRootFieldGroups(toFieldGroupGuid(master->guid()));
    ConversionDefaults::applyRootDefaults(project, item.fieldGroups.conversion);
    return true;
}

auto guardFieldGroupIdentities(const std::shared_ptr<ProjectData>& project,
                                 ProjectItem::Type type)
{
    const uint32_t nextObject = project ? project->nextObjectID : 0;
    return qScopeGuard([project, type, nextObject] {
        if (project && PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(type)) {
            project->nextObjectID = nextObject;
        }
    });
}

}

PhysicalFolder* ProjectManager::createFolder(PhysicalFolder* parent, const QString& name,
                                              const QString& bucket)
{
    if (!m_currentProject) {
        emit errorOccurred("No project loaded; cannot create Folder.");
        return nullptr;
    }
    if (!bucketAllowsFolder(bucket)) {
        emit errorOccurred(QString("Bucket '%1' does not accept Folder creation.").arg(bucket));
        return nullptr;
    }
    if (parent && m_currentProject->folderBucket(parent) != bucket) return nullptr;
    NameValidator::Result validation;
    if (!NameValidator::validateFileName(name, &validation)) {
        emit errorOccurred(QString("Invalid Folder name '%1': %2")
                               .arg(name, NameValidator::resultMessage(validation)));
        return nullptr;
    }
    const QString resolvedName = suggestUniqueFolderName(parent, bucket, name);
    if (resolvedName.isEmpty()) return nullptr;
    auto folder = std::make_shared<PhysicalFolder>();
    folder->name = resolvedName;
    folder->parent = parent;
    if (!createPhysicalFolder(parent, folder, bucket)) return nullptr;
    return folder.get();
}

bool ProjectManager::isFolderDirty(const PhysicalFolder* folder) const
{
    return folder && m_currentProject && m_folderSaveState
        && m_folderSaveState->isFolderDirty(*m_currentProject, folder);
}

bool ProjectManager::hasUnsavedChanges()
{
    if (!m_currentProject) return false;
    if (!m_saveBaseline || !m_itemSaveState || !m_folderSaveState) return true;
    m_itemSaveState->refreshPending(*m_currentProject);
    if (!m_itemSaveState->candidates().isEmpty()
        || m_folderSaveState->hasUnsavedChanges(*m_currentProject))
        return true;
    if (!m_itemSaveState->ensurePrepared(*m_currentProject)) return true;
    QMap<uint32_t, QString> stagedSourceAssets;
    for (const auto& asset : AssetRegistry::instance().snapshot())
        stagedSourceAssets.insert(asset.sourceID, asset.relativePath);
    const auto document = m_itemSaveState->serializer().projectDocument(
        m_currentProject->projectPath, *m_currentProject, &stagedSourceAssets);
    return m_saveBaseline->preserveDocument(document)
            != m_saveBaseline->validation.projectRoot()
        || AssetRegistry::instance().toJson() != m_saveBaseline->assetRegistry;
}

QSet<QString> ProjectManager::bucketsWithPendingFileChanges() const
{
    return m_currentProject && m_folderSaveState
        ? m_folderSaveState->bucketsWithPendingFileChanges(*m_currentProject) : QSet<QString>{};
}

bool ProjectManager::validateFolderRename(PhysicalFolder* folder, const QString& name,
                                           QString* error) const
{
    if (error) error->clear();
    if (!m_currentProject || m_currentProject->folderBucket(folder).isEmpty()) {
        if (error) *error = tr("The folder no longer exists.");
        return false;
    }
    NameValidator::Result validation;
    if (!NameValidator::validateFileName(name, &validation)) {
        if (error) *error = QString("Invalid Folder name '%1': %2")
                               .arg(name, NameValidator::resultMessage(validation));
        return false;
    }
    return true;
}

bool ProjectManager::renameFolder(PhysicalFolder* folder, const QString& name)
{
    QString error;
    if (!validateFolderRename(folder, name, &error)) {
        emit errorOccurred(error);
        return false;
    }
    const QString resolvedName = suggestUniqueFolderName(
        folder->parent, m_currentProject->folderBucket(folder), name, folder);
    if (resolvedName.isEmpty()) return false;
    const QString oldName = folder->name;
    if (oldName == resolvedName) return true;
    return renamePhysicalFolder(folder, resolvedName);
}

bool ProjectManager::moveFolder(PhysicalFolder* folder, PhysicalFolder* newParent,
                                 const QString& bucket)
{
    if (!m_currentProject || !bucketAllowsFolder(bucket)
        || m_currentProject->folderBucket(folder) != bucket
        || (newParent && m_currentProject->folderBucket(newParent) != bucket)) return false;
    if (folder->parent == newParent) return true;
    for (const PhysicalFolder* ancestor = newParent; ancestor; ancestor = ancestor->parent)
        if (ancestor == folder) return false;
    if (!isFolderNameUniqueAmongSiblings(newParent, bucket, folder->name, folder)) {
        emit errorOccurred(QString("A Folder named \"%1\" already exists in this folder.")
                               .arg(folder->name));
        return false;
    }
    for (const ProjectFileBinding* binding : m_currentProject->fileBindingsUnderFolder(folder)) {
        if (!binding->rootItem) continue;
        const auto validity = validateNewAuthoring(*this, *binding->rootItem, nullptr);
        if (!validity) {
            emit errorOccurred(validity.message);
            return false;
        }
    }
    return executePhysicalMoves({}, {{folder, newParent, bucket}});
}

bool ProjectManager::moveEntriesToFolder(const QList<ProjectItem*>& items,
    const QList<PhysicalFolder*>& folders, const QString& bucket, const QString& relativePath)
{
    if (!m_currentProject || !bucketAllowsFolder(bucket)) return false;
    auto* destination = relativePath.isEmpty()
        ? nullptr : m_currentProject->findFolderByPath(bucket, relativePath);
    if (!relativePath.isEmpty() && !destination) return false;
    const auto unique = uniqueItemsByGuid(items);
    const auto allowed = allowedTopLevelTypesForBucket(bucket);
    std::vector<PhysicalItemMove> itemMoves;
    std::vector<PhysicalFolderMove> folderMoves;
    for (auto* item : unique) {
        const auto* binding = findFileBindingForItem(*m_currentProject, item);
        if (!binding || binding->parentFolder != bucket
            || !ItemTypeCatalog::isFolderAddressable(item->type)) return false;
        if (item->parent()) {
            if (std::find(allowed.begin(), allowed.end(), item->type) == allowed.end()) return false;
            const auto authoring = validateNewAuthoring(*this, *item, nullptr);
            if (!authoring) {
                emit errorOccurred(authoring.message);
                return false;
            }
        }
        itemMoves.push_back({item, destination});
    }
    for (auto* folder : folders) folderMoves.push_back({folder, destination, bucket});
    std::vector<std::unique_ptr<TransactionalUndoCommand>> commands;
    for (auto* item : unique)
        if (item->parent()) commands.push_back(std::make_unique<MoveItemCommand>(item, bucket));
    return executePhysicalMoves(itemMoves, folderMoves,
        makeMoveCommand(std::move(commands), tr("Move items")));
}

ProjectItem* ProjectManager::createItem(ProjectItem* parent, const QString& name, ProjectItem::Type type,
                                        const QString& path, const QString& bucketFolderHint,
                                        UndoCommand* undoParent, VariableKind variableKind)
{
    return createItemImpl(parent, name, type, path, bucketFolderHint, undoParent, nullptr, variableKind);
}

ProjectItem* ProjectManager::createTrackWithClip(ProjectItem* segment, const QString& name, Clip clip)
{
    if (!m_currentProject || !segment || segment->type != ProjectItem::Type::Segment) {
        emit errorOccurred(QStringLiteral("Track creation with a clip requires a Segment in an open project."));
        return nullptr;
    }
    clip.clipGuid = QUuid::createUuid();
    return createItemImpl(segment, name, ProjectItem::Type::Track, {}, {}, nullptr, &clip);
}

ProjectItem* ProjectManager::createItemImpl(ProjectItem* parent, const QString& name,
                                            ProjectItem::Type type, const QString& path,
                                            const QString& bucketFolderHint,
                                            UndoCommand* undoParent,
                                            const Clip* initialClip, VariableKind variableKind)
{
    if (type == ProjectItem::Type::Bus && !parent)
    {
        emit errorOccurred("Bus cannot be created at top level; pass the parent Bus ProjectItem.");
        return nullptr;
    }

    const bool isTopLevelCreate = (parent == nullptr);
    const std::vector<ProjectFileBinding>* targetBucket = nullptr;
    QString targetFolderName;
    if (isTopLevelCreate) {
        if (!m_currentProject) {
            emit errorOccurred("No project loaded; cannot create top-level item.");
            return nullptr;
        }
        const ItemTypeCatalog::TypeFacts* facts = ItemTypeCatalog::factsOrNull(type);
        targetBucket = (facts && facts->topLevelCreatable)
            ? m_currentProject->getBucketForType(type) : nullptr;
        if (!targetBucket) {
            emit errorOccurred(QString("A %1 cannot be created at the top level of the project.")
                                   .arg(ItemTypeCatalog::displayName(type)));
            return nullptr;
        }
        targetFolderName = m_currentProject->folderNameForBucket(targetBucket);
    } else {
        QString placementError;
        if (!validatePlacement(type, parent, nullptr, &placementError)) {
            emit errorOccurred(placementError);
            return nullptr;
        }
    }

    // Extension point ②: fine-grained per-instance placement rules (bus depth /
    // fan-out). No-op for non-bus types.
    if (type == ProjectItem::Type::Bus) {
        QString structuralErr;
        if (!validateStructuralPlacement(type, parent, &structuralErr)) {
            emit errorOccurred(structuralErr);
            return nullptr;
        }
    }

    if (!path.isEmpty()) {
        const ItemTypeCatalog::TypeFacts* facts = ItemTypeCatalog::factsOrNull(type);
        const QStringList segments = path.split(QChar('/'), Qt::KeepEmptyParts);
        const bool invalidSegment = std::any_of(
            segments.cbegin(), segments.cend(), [](const QString& segment) {
                NameValidator::Result result;
                return segment == QStringLiteral(".")
                    || segment == QStringLiteral("..")
                    || !NameValidator::validateFileName(segment, &result);
            });
        if (!facts || !facts->folderAddressable || !isTopLevelCreate) {
            emit errorOccurred(QString("A %1 cannot be created at a folder address.")
                                   .arg(ItemTypeCatalog::displayName(type)));
            return nullptr;
        }
        if (QDir::isAbsolutePath(path)
            || path.contains(QChar('\\'))
            || invalidSegment) {
            emit errorOccurred(QString("Invalid folder address '%1'.").arg(path));
            return nullptr;
        }
    }

    NameValidator::Result vr;
    if (!NameValidator::validateItemName(name, type, &vr)) {
        emit errorOccurred(QString("Invalid name '%1': %2")
                               .arg(name, NameValidator::resultMessage(vr)));
        return nullptr;
    }
    const QString createName = suggestUniqueName(type, name, nullptr, {}, parent, path);
    if (createName.isEmpty()) return nullptr;

    auto newItem = m_currentProject
        ? m_currentProject->registry().create(type, createName)
        : std::make_shared<ProjectItem>(createName, type);
    if (!newItem) return nullptr;
    if (!m_currentProject) newItem->attachDefaultComponents();
    if (auto* conversion = newItem->comp<VConversion>())
        conversion->config = ConversionDefaults::newPreset();
    if (auto* variable = newItem->comp<VVariable>())
        VariableSemantics::initializeNewVariable(*variable, variableKind);
    if (auto* selection = newItem->comp<VSelection>())
        selection->transitions = AuthoringPolicy::defaultTransitionTable();
    if (auto* segment = newItem->comp<VSegment>()) {
        segment->segmentTime = SegmentTimeSpec::musical();
        const auto end = TimelineCoordinates::fromSeconds(
            VSegment::kDefaultDurationSeconds, segment->segmentTime);
        segment->markers.items = {
            {QUuid::createUuid(), MarkerKind::Entry, {}, 0},
            {QUuid::createUuid(), MarkerKind::Exit, {}, end.value}
        };
    }
    if (initialClip) {
        auto* timeline = newItem->comp<VTrack>();
        if (!timeline) return nullptr;
        Clip clip = *initialClip;
        if (!timeline->clips.mintOccurrenceOrdinal(&clip)) return nullptr;
        timeline->clips.items.push_back(std::move(clip));
        const auto targets = timeline->clips.validateTargets(
            *newItem, [this](const QUuid& guid) { return findItemByGuid(guid); });
        if (!targets) {
            emit errorOccurred(targets.message);
            return nullptr;
        }
        const bool boundParent = DetachedItemBuilder::setParent(*newItem, parent);
        Q_ASSERT(boundParent);
        const auto placement = TimelineEditing::validateClipPlacement(this, newItem.get(), timeline->clips);
        const bool clearedParent = DetachedItemBuilder::setParent(*newItem, nullptr);
        Q_ASSERT(clearedParent);
        if (!placement) {
            emit errorOccurred(placement.message);
            return nullptr;
        }
    }
    const auto authoring = validateNewAuthoring(*this, *newItem, parent);
    if (!authoring) {
        emit errorOccurred(authoring.message);
        return nullptr;
    }
    auto identityGuard = guardFieldGroupIdentities(m_currentProject, type);

    if (isTopLevelCreate) {
        if (!initializeRootFieldGroups(*m_currentProject, *newItem))
            return nullptr;
        if (ProjectLoaderInternal::isLayersBucketRootType(type)) {
            newItem->parentRef = ParentRef{};
            newItem->parentRef.kind = ParentRef::Kind::Root;
        }

        PhysicalFolder* parentFolder = nullptr;
        if (!path.isEmpty()) {
            const QString normalized = QDir::fromNativeSeparators(path);
            if (QDir::isAbsolutePath(normalized)) return nullptr;
            const QStringList segments = normalized.split(QChar('/'), Qt::KeepEmptyParts);
            for (const QString& segment : segments) {
                NameValidator::Result result;
                if (segment == QStringLiteral(".") || segment == QStringLiteral("..")
                    || segment.trimmed() != segment || segment.endsWith(QChar('.'))
                    || !NameValidator::validateFileName(segment, &result)) {
                    return nullptr;
                }
            }
            QString relativePath;
            for (const QString& segment : segments) {
                relativePath = relativePath.isEmpty()
                    ? segment : relativePath + QChar('/') + segment;
                auto* folder = m_currentProject->findFolderByPath(targetFolderName, relativePath);
                if (!folder) folder = createFolder(parentFolder, segment, targetFolderName);
                if (!folder) return nullptr;
                parentFolder = folder;
            }
        }
        if (!m_currentProject->registry().attachRoot(
                newItem, ItemTypeCatalog::bucketOf(type), parentFolder))
            return nullptr;
        if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(type)
            && (!validateFieldGroupProject(*m_currentProject).ok()
                || !refreshFieldGroupDerivedViews(*m_currentProject))) {
            auto detached = m_currentProject->registry().detach(newItem->guid());
            Q_ASSERT(detached != nullptr);
            return nullptr;
        }

        identityGuard.dismiss();
        m_currentProject->setObjectFileLocation(newItem.get(), parentFolder, {});
        newItem->markDirty();
        emit itemCreated(newItem.get());
        auto* command = new CreateProjectItemCommand(nullptr, newItem, undoParent);
        if (!undoParent)
            UndoRedoManager::instance().push(command);
        return newItem.get();
    }

    if (!restoreItemInternal(parent, newItem)) {
        return nullptr;
    }
    m_currentProject->setObjectFileLocation(newItem.get(), m_currentProject->objectFolder(parent), {});
    identityGuard.dismiss();
    emit itemCreated(newItem.get());

    auto* command = new CreateProjectItemCommand(parent, newItem, undoParent);
    if (!undoParent)
        UndoRedoManager::instance().push(command);

    return newItem.get();
}

ProjectItem* ProjectManager::createAudioItem(ProjectItem* parent, const QString& name,
                                              const QString& relativePath, uint32_t sourceID)
{
    if (!parent) return nullptr;

    // Import runs a per-file loop with its own LogPanel summary; fail silently
    // here instead of raising one errorOccurred dialog per rejected file.
    if (!validatePlacement(ProjectItem::Type::Sound, parent, nullptr, nullptr))
        return nullptr;

    {
        NameValidator::Result vr;
        if (!NameValidator::validateItemName(name, ProjectItem::Type::Sound, &vr)) {
            emit errorOccurred(QString("Invalid name '%1': %2")
                                   .arg(name, NameValidator::resultMessage(vr)));
            return nullptr;
        }
    }

    const QString createName = suggestUniqueName(ProjectItem::Type::Sound, name, nullptr, {}, parent);
    auto newItem = m_currentProject
        ? m_currentProject->registry().create(ProjectItem::Type::Sound, createName)
        : std::make_shared<ProjectItem>(createName, ProjectItem::Type::Sound, relativePath, sourceID);
    if (!newItem) return nullptr;
    newItem->sourcePath = relativePath;
    newItem->sourceID = sourceID;
    if (!m_currentProject) newItem->attachDefaultComponents();
    const auto authoring = validateNewAuthoring(*this, *newItem, parent);
    if (!authoring) {
        emit errorOccurred(authoring.message);
        return nullptr;
    }
    auto identityGuard = guardFieldGroupIdentities(m_currentProject, ProjectItem::Type::Sound);
    if (auto* sound = newItem->comp<VSound>(); sound && sourceID != 0) {
        const auto source = SoundSourceSemantics::createEntry(sourceID, relativePath);
        sound->sources.plain.entries.push_back(source);
        sound->sources.plain.active = source.entryId;
        SoundSourceEditing::syncActiveProjection(
            *newItem, PlatformContextService::instance().context().primary,
            SoundSourceEditing::previewLanguage(
                *newItem, LanguageContextService::instance().language()));
    }

    if (!restoreItemInternal(parent, newItem)) {
        return nullptr;
    }
    m_currentProject->setObjectFileLocation(newItem.get(), m_currentProject->objectFolder(parent), {});
    identityGuard.dismiss();

    QString ownerName = QStringLiteral("NULL");
    if (m_currentProject) {
        if (const auto* binding = findFileBindingForItem(*m_currentProject, newItem.get())) {
            if (binding->rootItem) ownerName = binding->rootItem->name();
        }
    }
    qDebug() << "[ProjectManager::createAudioItem] Created item:" << name
             << "sourceID:" << sourceID
             << "parent:" << parent->name()
             << "ownerPack:" << ownerName
             << "parent->children.size():" << parent->children().size();
    
    emit itemCreated(newItem.get());
    return newItem.get();
}

ProjectItem* ProjectManager::createRootAudioItem(const QString& name,
                                                  const QString& relativePath,
                                                  uint32_t sourceID)
{
    if (!m_currentProject) return nullptr;

    NameValidator::Result vr;
    if (!NameValidator::validateItemName(name, ProjectItem::Type::Sound, &vr)) {
        emit errorOccurred(QString("Invalid name '%1': %2")
                               .arg(name, NameValidator::resultMessage(vr)));
        return nullptr;
    }

    const std::vector<ProjectFileBinding>* targetBucket =
        m_currentProject->getBucketForType(ProjectItem::Type::Sound);
    if (!targetBucket) return nullptr;

    const QString createName = suggestUniqueName(ProjectItem::Type::Sound, name);
    auto newItem = m_currentProject->registry().create(ProjectItem::Type::Sound, createName);
    if (!newItem) return nullptr;
    newItem->sourcePath = relativePath;
    newItem->sourceID = sourceID;
    if (!initializeRootFieldGroups(*m_currentProject, *newItem))
        return nullptr;
    auto identityGuard = guardFieldGroupIdentities(m_currentProject, ProjectItem::Type::Sound);
    if (auto* sound = newItem->comp<VSound>(); sound && sourceID != 0) {
        const auto source = SoundSourceSemantics::createEntry(sourceID, relativePath);
        sound->sources.plain.entries.push_back(source);
        sound->sources.plain.active = source.entryId;
        SoundSourceEditing::syncActiveProjection(
            *newItem, PlatformContextService::instance().context().primary,
            SoundSourceEditing::previewLanguage(
                *newItem, LanguageContextService::instance().language()));
    }

    newItem->markDirty();
    newItem->parentRef = ParentRef{};
    newItem->parentRef.kind = ParentRef::Kind::Root;

    if (!m_currentProject->registry().attachRoot(newItem, ItemTypeCatalog::Bucket::Layers))
        return nullptr;
    if (!validateFieldGroupProject(*m_currentProject).ok()
        || !refreshFieldGroupDerivedViews(*m_currentProject)) {
        auto detached = m_currentProject->registry().detach(newItem->guid());
        Q_ASSERT(detached != nullptr);
        return nullptr;
    }

    identityGuard.dismiss();
    m_currentProject->setObjectFileLocation(newItem.get(), nullptr, {});
    emit itemCreated(newItem.get());
    return newItem.get();
}

void ProjectManager::applyRenameSideEffects(ProjectItem* item,
                                            const QString& fromName,
                                            const QString& toName)
{
    if (!item) return;

    auto& self = ProjectManager::instance();

    // Extension point ④: buses rename inside the engine BusTree; other runtime-
    // bearing types re-register under the new name.
    if (item->type == ProjectItem::Type::Bus) {
        AudioEngine::instance().renameBus(self.busRuntimeHandle(item), toName);
    } else if (hasRuntimePresence(item)) {
        unregisterItemFromRuntime(item);
        resyncItemToRuntime(item);
    }

    if (fromName != toName)
    {
        ProjectData* project = self.currentProject();
        if (project)
        {
            auto leafOf = [](const QString& name) {
                const QString trimmed = name.trimmed();
                const int lastSlash = trimmed.lastIndexOf('/');
                return lastSlash >= 0 ? trimmed.mid(lastSlash + 1) : trimmed;
            };
            std::vector<ProjectItem::Type> residualClaimants;
            std::function<void(ProjectItem*)> collectClaimants = [&](ProjectItem* pi) {
                if (!pi) return;
                if (pi != item && pi->name() == fromName)
                    residualClaimants.push_back(pi->type);
                for (auto& child : pi->children()) collectClaimants(child.get());
            };
            for (auto* binding : project->allFileBindings())
                if (binding && binding->rootItem)
                    collectClaimants(binding->rootItem.get());
            auto nameStillResolvesFor = [&](VActionStep::Type stepType) {
                for (ProjectItem::Type ct : residualClaimants)
                    if (harken::studio::EditorUtils::canActionStepReferenceObject(stepType, ct))
                        return true;
                return false;
            };
            std::function<void(ProjectItem*)> relinkActions = [&](ProjectItem* pi) {
                if (!pi) return;
                if (auto* ec = pi->comp<VAction>()) {
                    bool changed = false;
                    for (auto& action : ec->steps) {
                        const auto* stepCatalog =
                            harken::studio::EditorUtils::actionStepCatalogEntry(action.type);
                        if (stepCatalog && stepCatalog->supportsQuantize
                            && ItemTypeCatalog::isContentObject(item->type)
                            && action.quantize.referenceObjectID == item->objectID
                            && leafOf(action.quantize.referenceName) == fromName) {
                            action.quantize.referenceName = toName;
                            changed = true;
                        }
                        if (!harken::studio::EditorUtils::canActionStepReferenceObject(
                                action.type, item->type, item->objectID,
                                pi->objectID))
                            continue;
                        if (action.targetObjectID == item->objectID) {
                            if (leafOf(action.targetName) == fromName) {
                                action.targetName = toName;
                                changed = true;
                            }
                            continue;
                        }
                        if (action.targetObjectID != 0 || nameStillResolvesFor(action.type))
                            continue;
                        if (leafOf(action.targetName) == fromName) {
                            action.targetName = toName;
                            changed = true;
                        }
                    }
                    if (changed) {
                        pi->markDirty();
                        if (hasRuntimePresence(pi))
                            resyncItemToRuntime(pi);
                    }
                }
                for (auto& child : pi->children()) relinkActions(child.get());
            };
            for (auto* binding : project->allFileBindings())
                if (binding && binding->rootItem)
                    relinkActions(binding->rootItem.get());
        }
    }

    if (item->type == ProjectItem::Type::Attenuation && fromName != toName)
    {
        ProjectData* project = self.currentProject();
        if (project)
            AttenuationStore::notifyReferencesChanged(
                project, item->guid(), &self, {QStringLiteral("attenuationRef")});
    }
}

bool ProjectManager::renameItem(ProjectItem* item, const QString& newName, QString* error)
{
    if (!item) return false;
    const QString oldName = item->name();
    if (!renameItemInternal(item, newName, RenamePolicy::ResolveConflicts, error)) return false;
    if (oldName != item->name())
        UndoRedoManager::instance().push(new RenameProjectItemCommand(item, oldName, item->name()));
    return true;
}

bool ProjectManager::validateItemRename(ProjectItem* item, const QString& newName,
                                        QString* error) const
{
    QString resolvedName;
    return prepareItemRename(item, newName, RenamePolicy::ResolveConflicts, resolvedName, error);
}

bool ProjectManager::prepareItemRename(ProjectItem* item, const QString& requestedName,
                                       RenamePolicy policy, QString& newName, QString* error) const
{
    if (error) error->clear();
    const auto fail = [error](const QString& message) {
        if (error) *error = message;
        return false;
    };
    if (!item || !m_currentProject || findItemByGuid(item->guid()) != item)
        return fail(tr("The object no longer exists."));
    const bool resolveConflicts = policy == RenamePolicy::ResolveConflicts;
    newName = requestedName.normalized(QString::NormalizationForm_C);
    if (item->name() == newName) return true;

    NameValidator::Result vr;
    if (!NameValidator::validateItemName(newName, item->type, &vr)) {
        return fail(QString("Invalid name '%1': %2")
                        .arg(newName, NameValidator::resultMessage(vr)));
    }
    if (resolveConflicts && (item->type == ProjectItem::Type::Action
                            || item->type == ProjectItem::Type::Variable)) {
        newName = suggestUniqueName(item->type, newName, item);
    }
    if (item->name() == newName) return true;

    if (const ProjectItem* conflict = findNameConflict(newName, item->type, item)) {
        return fail(nameConflictMessage(newName, item->type, *conflict));
    }
    if (item->type == ProjectItem::Type::Action) {
        const auto lookup = EditorUtils::makeProjectTargetLookup(*m_currentProject);
        auto renamedLookup = lookup;
        renamedLookup.renameObject(item->objectID, newName);
        std::vector<const ProjectItem*> pending;
        for (const auto* binding : m_currentProject->allFileBindings())
            if (binding && binding->rootItem)
                pending.push_back(binding->rootItem.get());
        while (!pending.empty()) {
            const ProjectItem* current = pending.back();
            pending.pop_back();
            const auto& before = lookup.postActionSteps(current->objectID);
            const auto& after = renamedLookup.postActionSteps(current->objectID);
            for (size_t index = 0; index < after.size(); ++index) {
                const auto previousTarget = EditorUtils::resolveActionStepTarget(
                    before[index].type, before[index].targetObjectID,
                    before[index].targetName, lookup);
                const auto target = EditorUtils::resolveActionStepTarget(
                    after[index].type, after[index].targetObjectID,
                    after[index].targetName, renamedLookup);
                if (target.state != EditorUtils::ActionTargetState::Resolved
                    || (previousTarget.state == EditorUtils::ActionTargetState::Resolved
                        && previousTarget.objectID == target.objectID))
                    continue;
                const QString cycleError = EditorUtils::postActionCycleError(
                    current->objectID, {after[index]}, renamedLookup);
                if (!cycleError.isEmpty()) return fail(cycleError);
            }
            for (const auto& child : current->children())
                if (child) pending.push_back(child.get());
        }
    }
    return true;
}

bool ProjectManager::renameItemInternal(ProjectItem* item, const QString& requestedName,
                                       RenamePolicy policy, QString* error)
{
    if (!item || !m_currentProject || findItemByGuid(item->guid()) != item) return false;
    QString newName;
    QString reason;
    if (!prepareItemRename(item, requestedName, policy, newName, &reason)) {
        if (error) *error = reason;
        else emit errorOccurred(reason);
        return false;
    }
    if (error) error->clear();
    if (item->name() == newName) return true;

    QString oldName = item->name();
    if (!m_currentProject->registry().rename(item->guid(), newName))
        return false;

    applyRenameSideEffects(item, oldName, newName);

    item->markDirty();

    emit itemRenamed(item, oldName);

    return true;
}

bool ProjectManager::isReferencedAttenuation(ProjectItem* item, int* refCount, QString* error)
{
    if (refCount) *refCount = 0;
    if (error) error->clear();
    if (!item || item->type != ProjectItem::Type::Attenuation)
        return false;
    ProjectData* project = ProjectManager::instance().currentProject();
    if (!project)
        return false;
    const VAttenuation* def =
        AttenuationStore::find(project, item->guid(), item->name());
    if (!def)
        return false;
    const int refs = AttenuationStore::referenceCount(project, *def->hostItem(), error);
    if (refCount) *refCount = refs;
    return refs > 0;
}

namespace {
std::vector<DeletedSubtreeRefLog::FieldGroupRef> fieldGroupReferenceRemovals(
    ProjectData& project, ProjectItem* deletedRoot,
    const ProjectItem* fallbackParent = nullptr);
}

QList<ProjectItem*> ProjectManager::uniqueItemsByGuid(const QList<ProjectItem*>& items) const
{
    QList<ProjectItem*> unique;
    QSet<QUuid> seen;
    for (ProjectItem* item : items) {
        if (!item || item->guid().isNull() || findItemByGuid(item->guid()) != item)
            return {};
        if (seen.contains(item->guid()))
            continue;
        seen.insert(item->guid());
        unique.append(item);
    }
    return unique;
}

QList<ProjectItem*> ProjectManager::normalizeSubtreeItems(const QList<ProjectItem*>& items) const
{
    const QList<ProjectItem*> unique = uniqueItemsByGuid(items);
    QSet<ProjectItem*> selected(unique.begin(), unique.end());
    QList<ProjectItem*> roots;
    for (ProjectItem* item : unique) {
        bool covered = false;
        for (ProjectItem* parent = item->parent(); parent; parent = parent->parent()) {
            if (selected.contains(parent)) {
                covered = true;
                break;
            }
        }
        if (!covered) roots.append(item);
    }
    return roots;
}

QList<PhysicalFolder*> ProjectManager::normalizeFolderEntries(
    const QList<PhysicalFolder*>& folders) const
{
    if (!m_currentProject) return {};
    QSet<PhysicalFolder*> selected;
    for (PhysicalFolder* folder : folders) {
        if (m_currentProject->folderBucket(folder).isEmpty()) return {};
        selected.insert(folder);
    }
    QList<PhysicalFolder*> roots;
    for (PhysicalFolder* folder : folders) {
        if (roots.contains(folder)) continue;
        bool covered = false;
        for (PhysicalFolder* parent = folder->parent; parent; parent = parent->parent) {
            if (selected.contains(parent)) {
                covered = true;
                break;
            }
        }
        if (!covered) roots.append(folder);
    }
    return roots;
}

bool ProjectManager::canDeleteEntries(const QList<ProjectItem*>& items,
                                      const QList<PhysicalFolder*>& folders) const
{
    if (!m_currentProject) return false;
    const auto folderRoots = normalizeFolderEntries(folders);
    if (!folders.isEmpty() && folderRoots.isEmpty()) return false;
    QList<ProjectItem*> targets = uniqueItemsByGuid(items);
    if (!items.isEmpty() && targets.isEmpty()) return false;
    for (PhysicalFolder* folder : folderRoots)
        for (const auto* binding : m_currentProject->documentBindingsUnderFolder(folder))
            if (auto* item = findItemByGuid(binding->guid)) targets.append(item);
    return targets.isEmpty() ? !folderRoots.isEmpty() : canDeleteItems(targets);
}

namespace {
class DeleteFoldersCommand final : public TransactionalUndoCommand
{
public:
    DeleteFoldersCommand(const QList<PhysicalFolder*>& folders,
                         const QList<ProjectItem*>& items)
        : TransactionalUndoCommand(QObject::tr("Delete folders"), nullptr, false)
        , project_(ProjectManager::instance().currentProject()), items_(items)
    {
        for (auto* folder : folders) {
            Entry entry;
            entry.parent = folder->parent;
            if (entry.parent) {
                const auto& siblings = entry.parent->children;
                auto it = std::find_if(siblings.begin(), siblings.end(),
                    [folder](const auto& value) { return value.get() == folder; });
                entry.index = static_cast<int>(it - siblings.begin());
                entry.folder = *it;
            } else {
                const auto* binding = ProjectManager::findRootFolderBinding(project_, folder);
                entry.root.binding = *binding;
                entry.root.index = static_cast<int>(binding - project_->folders.data());
                entry.index = entry.root.index;
                entry.folder = binding->rootFolder;
            }
            folders_.push_back(std::move(entry));
        }
        std::stable_sort(folders_.begin(), folders_.end(),
            [](const auto& left, const auto& right) { return left.index < right.index; });
    }

private:
    struct Entry {
        std::shared_ptr<PhysicalFolder> folder;
        PhysicalFolder* parent = nullptr;
        RootFolderSlot root;
        int index = -1;
    };

    bool apply(bool redo) override
    {
        auto& manager = ProjectManager::instance();
        if (!project_ || manager.currentProject() != project_) return false;
        if (redo) {
            std::vector<std::pair<ProjectItem*, bool>> dirtyState;
            const auto capture = [&](const auto& self, ProjectItem* item) -> void {
                dirtyState.emplace_back(item, item->dirtyBit);
                for (const auto& child : item->children()) self(self, child.get());
            };
            for (const auto* binding : project_->allFileBindings())
                capture(capture, binding->rootItem.get());
            size_t applied = 0;
            const auto revert = [&] {
                while (applied > 0) deletions_[--applied]->undo();
                for (const auto& [item, dirty] : dirtyState) {
                    if (item->dirtyBit == dirty) continue;
                    item->dirtyBit = dirty;
                    emit manager.itemPropertyChanged(item, QStringLiteral("dirty"));
                }
            };
            for (size_t index = 0; index < static_cast<size_t>(items_.size()); ++index) {
                auto* item = items_.at(static_cast<qsizetype>(index));
                if (manager.findItemByGuid(item->guid()) != item) {
                    revert();
                    return false;
                }
                if (index == deletions_.size())
                    deletions_.push_back(std::make_unique<DeleteProjectItemCommand>(item));
                deletions_[index]->redo();
                if (manager.findItemByGuid(item->guid())) {
                    revert();
                    return false;
                }
                ++applied;
            }
            for (const auto& entry : folders_) {
                if (entry.parent) {
                    std::erase(entry.parent->children, entry.folder);
                } else {
                    RootFolderSlot ignored;
                    ProjectManager::detachRootFolderBinding(project_, entry.folder.get(), &ignored);
                }
                emit manager.folderDeleted(entry.folder.get());
            }
        } else {
            for (const auto& entry : folders_) {
                if (entry.parent) {
                    auto& siblings = entry.parent->children;
                    siblings.insert(siblings.begin() + std::min(entry.index, static_cast<int>(siblings.size())), entry.folder);
                } else {
                    ProjectManager::attachRootFolderBinding(project_, entry.root);
                }
                emit manager.folderCreated(entry.folder.get());
            }
            for (auto it = deletions_.rbegin(); it != deletions_.rend(); ++it) (*it)->undo();
        }
        return true;
    }

    ProjectData* project_;
    QList<ProjectItem*> items_;
    std::vector<Entry> folders_;
    std::vector<std::unique_ptr<DeleteProjectItemCommand>> deletions_;
};
}

bool ProjectManager::deleteEntries(const QList<ProjectItem*>& items,
                                  const QList<PhysicalFolder*>& folders)
{
    if (!canDeleteEntries(items, folders)) return false;
    const auto folderRoots = normalizeFolderEntries(folders);
    if (folderRoots.isEmpty()) {
        const auto roots = normalizeSubtreeItems(items);
        return deleteItems(roots) == roots.size();
    }
    auto& project = *m_currentProject;
    QList<ProjectItem*> selected = uniqueItemsByGuid(items);
    QSet<QUuid> contained;
    for (PhysicalFolder* folder : folderRoots) {
        for (const auto* binding : project.documentBindingsUnderFolder(folder)) {
            if (auto* item = findItemByGuid(binding->guid)) {
                selected.append(item);
                contained.insert(item->guid());
            }
        }
    }
    const auto gather = [&](const ProjectItem* item, QSet<QUuid>& guids, const auto& self) -> void {
        guids.insert(item->guid());
        for (const auto& child : item->children()) self(child.get(), guids, self);
    };
    for (auto* item : items) gather(item, contained, gather);
    const auto roots = normalizeSubtreeItems(selected);
    QSet<QUuid> deletedGuids;
    for (auto* root : roots) gather(root, deletedGuids, gather);
    if (deletedGuids != contained) {
        emit errorOccurred(tr("A folder contains a parent whose children are stored outside the selected folders. Move those children or select their folders before deleting."));
        return false;
    }
    if (!roots.isEmpty() && !canDeleteItems(roots)) return false;
    auto command = std::make_unique<DeleteFoldersCommand>(folderRoots, roots);
    if (!command->tryReplay(true)) return false;
    UndoRedoManager::instance().push(command.release());
    return true;
}

bool ProjectManager::canDeleteItems(const QList<ProjectItem*>& items) const
{
    if (!m_currentProject) return false;
    const QList<ProjectItem*> roots = normalizeSubtreeItems(items);
    if (roots.isEmpty())
        return false;

    for (ProjectItem* item : roots) {
        if (isMonoRootBucketRoot(item))
            return false;

        QString referenceError;
        isReferencedAttenuation(item, nullptr, &referenceError);
        if (!referenceError.isEmpty())
            return false;

        if (m_currentProject) {
            std::vector<FieldGroupDefinitionSnapshot> candidates;
            for (const auto& change : fieldGroupReferenceRemovals(*m_currentProject, item))
                candidates.push_back({change.definition, change.after});
            if (!validateFieldGroupProject(*m_currentProject, candidates).ok())
                return false;
        }
    }
    return true;
}

bool ProjectManager::deleteItem(ProjectItem* item)
{
    return item && deleteItems({item}) == 1;
}

int ProjectManager::deleteItems(const QList<ProjectItem*>& items)
{
    const QList<ProjectItem*> roots = normalizeSubtreeItems(items);
    if (roots.isEmpty() || !canDeleteItems(items))
        return 0;

    const bool macro = roots.size() > 1;
    if (macro) UndoRedoManager::instance().beginMacro(tr("Delete %1 items").arg(roots.size()));
    for (ProjectItem* item : roots)
        UndoRedoManager::instance().push(new DeleteProjectItemCommand(item));
    if (macro) UndoRedoManager::instance().endMacro();
    return static_cast<int>(roots.size());
}

bool ProjectManager::moveItem(ProjectItem* item, ProjectItem* newParent)
{
    return item && moveItems({item}, newParent);
}

bool ProjectManager::moveItems(const QList<ProjectItem*>& items, ProjectItem* newParent)
{
    if (!m_currentProject || !newParent || findItemByGuid(newParent->guid()) != newParent)
        return false;
    const auto unique = uniqueItemsByGuid(items);
    if (!items.isEmpty() && unique.isEmpty()) return false;
    QList<ProjectItem*> movedItems;
    std::vector<PhysicalItemMove> physicalMoves;
    for (auto* item : unique) {
        if (isMonoRootBucketRoot(item)) {
            emit errorOccurred(QString("Cannot move '%1': it is the root of a single-root bucket").arg(item->name()));
            return false;
        }
        if (item->parent() == newParent) continue;
        QString reason;
        if (!validateMoveConstraints(item, newParent, &reason)) {
            emit errorOccurred(reason);
            return false;
        }
        movedItems.push_back(item);
        if (ItemTypeCatalog::isFolderAddressable(item->type))
            physicalMoves.push_back({item, m_currentProject->objectFolder(newParent)});
    }
    std::vector<std::unique_ptr<TransactionalUndoCommand>> commands;
    for (auto* item : movedItems)
        commands.push_back(std::make_unique<MoveItemCommand>(item, newParent));
    return executePhysicalMoves(physicalMoves, {},
        makeMoveCommand(std::move(commands), tr("Move items")));
}

bool ProjectManager::moveItemToBucketRoot(ProjectItem* item, const QString& bucketFolder)
{
    if (!item) return false;
    if (!m_currentProject) { emit errorOccurred("No project loaded."); return false; }
    const auto authoring = validateNewAuthoring(*this, *item, nullptr);
    if (!authoring) {
        emit errorOccurred(authoring.message);
        return false;
    }

    if (isMonoRootBucketRoot(item)) {
        emit errorOccurred(QString("Cannot move '%1': it is the root of a single-root bucket").arg(item->name()));
        return false;
    }

    const std::vector<ProjectItem::Type> allowed = allowedTopLevelTypesForBucket(bucketFolder);
    if (std::find(allowed.begin(), allowed.end(), item->type) == allowed.end()) {
        emit errorOccurred(QString("'%1' cannot be placed at the top level of '%2'.")
                               .arg(item->name(), bucketFolder));
        return false;
    }

    const ProjectFileBinding* owner = findFileBindingForItem(*m_currentProject, item);
    if (!owner || owner->parentFolder != bucketFolder) {
        emit errorOccurred(QString("'%1' belongs to a different section than '%2'.")
                               .arg(item->name(), bucketFolder));
        return false;
    }
    if (!item->parent()) return true;

    if (ItemTypeCatalog::isFolderAddressable(item->type))
        return moveEntriesToFolder({item}, {}, bucketFolder, {});
    std::vector<std::unique_ptr<TransactionalUndoCommand>> commands;
    commands.push_back(std::make_unique<MoveItemCommand>(item, bucketFolder));
    return pushMoveCommands(std::move(commands), tr("Move items"));
}

bool ProjectManager::setItemColor(ProjectItem* item, uint32_t color)
{
    if (!item) return false;
    return setItemsColor({item}, color);
}

bool ProjectManager::setItemsColor(const QList<ProjectItem*>& items, uint32_t color)
{
    const auto unique = uniqueItemsByGuid(items);
    if (unique.isEmpty()) return false;
    QList<ProjectItem*> changed;
    for (ProjectItem* item : unique) {
        if (item && item->color != color)
            changed.append(item);
    }
    if (changed.isEmpty())
        return true;

    const bool macro = changed.size() > 1;
    if (macro)
        UndoRedoManager::instance().beginMacro(tr("Set Color"));
    for (ProjectItem* item : changed) {
        const uint32_t oldColor = item->color;
        item->color = color;
        item->markDirty();
        emit itemPropertyChanged(item, QStringLiteral("color"));
        UndoRedoManager::instance().push(new SetItemColorCommand(item, oldColor, color));
    }
    if (macro)
        UndoRedoManager::instance().endMacro();
    return true;
}

bool ProjectManager::canCreateItem(ProjectItem* parent, ProjectItem::Type type,
                                    const QString& bucketFolderHint) const
{
    if (!m_currentProject) return false;
    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(type)
        && !validateFieldGroupProject(*m_currentProject).ok()) return false;
    if (!parent) {
        const auto* facts = ItemTypeCatalog::factsOrNull(type);
        return facts && facts->topLevelCreatable && m_currentProject->getBucketForType(type);
    }
    if (findItemByGuid(parent->guid()) != parent
        || !validatePlacement(type, parent, nullptr, nullptr)
        || !validateStructuralPlacement(type, parent)) return false;
    if (parent->type == ProjectItem::Type::Track || parent->type == ProjectItem::Type::Segment) {
        return static_cast<bool>(AuthoringPolicy::validateTimeline(*parent,
            [this](const QUuid& guid) { return findItemByGuid(guid); },
            [this](uint32_t id) { return findItemByObjectID(id); }));
    }
    return true;
}

bool ProjectManager::canCreateParentContainer(const QList<ProjectItem*>& selection,
                                              ProjectItem::Type containerType,
                                              QString* error) const
{
    const auto fail = [error](const QString& message) {
        if (error) *error = message;
        return false;
    };
    if (!m_currentProject || selection.isEmpty())
        return fail(QStringLiteral("Select objects to group in an open project."));
    ProjectItem* commonParent = selection.front() ? selection.front()->parent() : nullptr;
    if (!commonParent || !canCreateItem(commonParent, containerType))
        return fail(QStringLiteral("That parent cannot be created here."));
    for (ProjectItem* sel : selection) {
        if (!sel || findItemByGuid(sel->guid()) != sel || sel->parent() != commonParent
            || !canBeChildOf(sel->type, containerType))
            return fail(QStringLiteral("Select compatible sibling objects under one parent to group."));
        const auto authoring = validateNewAuthoring(*this, *sel, commonParent);
        if (!authoring) return fail(authoring.message);
        if (!validatePlaybackReferences(*sel, error)) return false;
        const int depth = countContainerAncestors(commonParent)
            + (containerType == ProjectItem::Type::Layer ? 1 : 0);
        if (computeMaxContainerDepthAfterAttach(sel, depth) > MAX_CONTAINER_DEPTH)
            return fail(QStringLiteral("Container nesting depth would exceed its limit."));
        if (containerType == ProjectItem::Type::Bus) {
            std::function<bool(const ProjectItem*, int)> fits = [&](const ProjectItem* node, int level) {
                if (level > 8) return false;
                for (const auto& child : node->children())
                    if (!fits(child.get(), level + 1)) return false;
                return true;
            };
            int level = 2;
            for (auto* parent = commonParent; parent; parent = parent->parent()) ++level;
            if (!fits(sel, level))
                return fail(QStringLiteral("Bus hierarchy depth limit (8) exceeded."));
        }
    }
    return true;
}

ProjectItem* ProjectManager::createParentContainer(const QList<ProjectItem*>& selection,
                                                   ProjectItem::Type containerType,
                                                   const QString& name)
{
    QString error;
    if (!canCreateParentContainer(selection, containerType, &error)) {
        emit errorOccurred(error);
        return nullptr;
    }
    const auto targets = uniqueItemsByGuid(selection);
    ProjectItem* commonParent = targets.front()->parent();
    NameValidator::Result validity;
    if (!NameValidator::validateItemName(name, containerType, &validity)) {
        emit errorOccurred(NameValidator::resultMessage(validity));
        return nullptr;
    }
    std::vector<PhysicalItemMove> physicalMoves;
    for (auto* item : targets)
        if (ItemTypeCatalog::isFolderAddressable(item->type))
            physicalMoves.push_back({item, m_currentProject->objectFolder(commonParent)});
    auto command = std::make_unique<CreateParentContainerCommand>(targets, containerType, name);
    const auto* creation = command.get();
    if (!executePhysicalMoves(physicalMoves, {}, std::move(command))) return nullptr;
    return creation->container();
}

ProjectItem* ProjectManager::createActionTargeting(ProjectItem* target,
                                                  VActionStep::Type actionType,
                                                  const QString& actionName)
{
    if (!m_currentProject) { emit errorOccurred("No project loaded."); return nullptr; }
    if (!target || target->objectID == 0) {
        emit errorOccurred("Select an object for the new Action to target.");
        return nullptr;
    }
    const auto authoring = validateNewAuthoring(*this, *target, nullptr);
    if (!authoring) {
        emit errorOccurred(authoring.message);
        return nullptr;
    }

    if (target->type == ProjectItem::Type::Action) {
        const auto lookup = EditorUtils::makeProjectTargetLookup(*m_currentProject);
        const QString cycleError = EditorUtils::postActionCycleError(
            target->objectID, lookup.postActionSteps(target->objectID), lookup);
        if (!cycleError.isEmpty()) {
            emit errorOccurred(cycleError);
            return nullptr;
        }
    }

    if (!harken::studio::EditorUtils::canActionStepReferenceObject(
            actionType, target->type, target->objectID)) {
        VActionStep::Type defaultType = VActionStep::Type::Play;
        if (!harken::studio::EditorUtils::defaultActionStepTypeForTarget(target->type, defaultType)) {
            emit errorOccurred("Selected object cannot be targeted by a new Action.");
            return nullptr;
        }
        actionType = defaultType;
    }

    UndoRedoManager::instance().beginMacro(tr("New Action"));
    const QString uniqueName = suggestUniqueName(ProjectItem::Type::Action, actionName);
    ProjectItem* actionItem = createItem(nullptr, uniqueName, ProjectItem::Type::Action);
    if (!actionItem) {
        UndoRedoManager::instance().endMacro();
        emit errorOccurred("Failed to create Action.");
        return nullptr;
    }
    VActionStep action;
    action.type = actionType;
    action.targetObjectID = target->objectID;
    action.targetName = target->name();

    const uint32_t actionObjectID = actionItem->objectID;
    const std::vector<VActionStep> newSteps{action};
    applyStepsList(actionObjectID, newSteps);

    UndoRedoManager::instance().push(new RuntimeActionCommand(
        tr("New Action"),
        [actionObjectID]() { applyStepsList(actionObjectID, {}); },
        [actionObjectID, newSteps]() { applyStepsList(actionObjectID, newSteps); },
        0, nullptr, {}, QSet<QUuid>{actionItem->guid()}));
    UndoRedoManager::instance().endMacro();
    return actionItem;
}

bool ProjectManager::canCreateActionsTargeting(const QList<ProjectItem*>& targets,
                                               VActionStep::Type actionType) const
{
    const QList<ProjectItem*> unique = uniqueItemsByGuid(targets);
    if (unique.isEmpty())
        return false;
    for (ProjectItem* target : unique) {
        if (!target || target->objectID == 0)
            return false;
        if (!ItemTypeCatalog::isUserFacingType(target->type))
            return false;
        if (!harken::studio::EditorUtils::canActionStepReferenceObject(
                actionType, target->type, target->objectID)) {
            return false;
        }
        if (!validateNewAuthoring(*this, *target, nullptr))
            return false;
        if (target->type == ProjectItem::Type::Action) {
            const auto lookup = EditorUtils::makeProjectTargetLookup(*m_currentProject);
            if (!EditorUtils::postActionCycleError(
                    target->objectID, lookup.postActionSteps(target->objectID), lookup).isEmpty())
                return false;
        }
    }
    return true;
}

std::vector<ProjectItem*> ProjectManager::createActionsTargeting(
    const QList<ProjectItem*>& targets, VActionStep::Type actionType)
{
    std::vector<ProjectItem*> result;
    if (!m_currentProject) {
        emit errorOccurred("No project loaded.");
        return result;
    }
    const QList<ProjectItem*> unique = uniqueItemsByGuid(targets);
    if (!canCreateActionsTargeting(unique, actionType))
        return result;

    auto actionNamePrefix = [](VActionStep::Type type) {
        switch (type) {
            case VActionStep::Type::Play:       return QStringLiteral("Play");
            case VActionStep::Type::Stop:       return QStringLiteral("Stop");
            case VActionStep::Type::SetVariable:   return QStringLiteral("SetVariable");
            case VActionStep::Type::PostAction: return QStringLiteral("TriggerAction");
            default: {
                VActionStep action;
                action.type = type;
                QString prefix = action.typeString();
                prefix.remove(QChar(' '));
                prefix.remove(QChar('('));
                prefix.remove(QChar(')'));
                return prefix;
            }
        }
    };

    const bool macro = unique.size() > 1;
    if (macro) {
        UndoRedoManager::instance().beginMacro(
            tr("New Action (%1)").arg(unique.size()));
    }
    for (ProjectItem* target : unique) {
        QString name = QStringLiteral("%1_%2")
                                 .arg(actionNamePrefix(actionType), target->name())
                                 .left(NameValidator::MAX_NAME_LENGTH - 5);
        name.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_]+")), QStringLiteral("_"));
        while (name.endsWith(QLatin1Char('_'))) name.chop(1);
        ProjectItem* created = createActionTargeting(target, actionType, name);
        if (!created) {
            if (macro)
                UndoRedoManager::instance().endMacro();
            emit errorOccurred("Failed to create Action.");
            return result;
        }
        result.push_back(created);
    }
    if (macro)
        UndoRedoManager::instance().endMacro();
    return result;
}



bool ProjectManager::isMonoRootBucketRoot(const ProjectItem* item) const
{
    if (!item) return false;
    if (item->parent() != nullptr) return false;
    if (!m_currentProject) return false;
    if (m_currentProject->busses().empty()) return false;
    return item == m_currentProject->busses()[0].rootItem.get();
}

bool ProjectManager::ensureTrackChildClip(ProjectItem* track, ProjectItem* child)
{
    const auto* timeline = track->comp<VTrack>();
    if (!timeline || std::any_of(timeline->clips.items.begin(), timeline->clips.items.end(),
            [child](const Clip& clip) { return clip.targetGuid == child->guid(); }))
        return true;
    const auto duration = TimelineCoordinates::fromSeconds(
        1.0, TimelineEditing::timeSpecForTrackParent(track->parent()));
    if (!duration) {
        emit errorOccurred(duration.validation.message);
        return false;
    }
    Clip clip;
    clip.clipGuid = QUuid::createUuid();
    clip.targetGuid = child->guid();
    clip.duration = std::max<int64_t>(1, duration.value);
    const auto result = TimelineEditing::addClip(this, track, std::move(clip));
    if (!result.success)
        emit errorOccurred(result.errorMessage);
    return result.success;
}

bool ProjectManager::restoreItemInternal(
    ProjectItem* parent,
    const std::shared_ptr<ProjectItem>& item,
    int insertIndex,
    const std::optional<SelectionEntry>& restoredOccurrence,
    const std::vector<SelectionEntry>* restoredOccurrences,
    bool createDefaultClip)
{
    if (!parent || !item) return false;
    if (!validatePlaybackReferences(*item)) return false;
    if (!PlayablePropertyAuthoringV1::validateContainerOccurrences(*parent))
        return false;

    // Silent last-line placement guard shared with the move path: rejects
    // structurally illegal parent/child (e.g. a Sound under a Bus). The three
    // creation/copy funnels (createItem child, createAudioItem, paste-copy) all
    // return this false without emitting, so an illegal placement simply does
    // not create the item — no dialog, no half-built node.
    if (!validatePlacement(item->type, parent, item.get(), nullptr)) return false;

    if (parent->type != ProjectItem::Type::Container
        && (restoredOccurrence || restoredOccurrences))
        return false;
    const auto* parentSelection = parent->comp<VSelection>();
    const auto oldSelections = parentSelection ? std::optional(parentSelection->selections) : std::nullopt;
    const ParentRef oldParentRef = item->parentRef;
    const int childCount = static_cast<int>(parent->children().size());
    const int installedIndex = insertIndex >= 0 && insertIndex <= childCount
        ? insertIndex : childCount;
    const bool wasRegistered = m_currentProject
        && m_currentProject->registry().item(item->guid()) == item.get();
    const bool wasRoot = wasRegistered && item->parent() == nullptr;
    const auto oldRootIndex = wasRoot ? m_currentProject->registry().rootBindingIndex(item->guid()) : std::nullopt;
    PhysicalFolder* oldRootFolder = wasRoot ? m_currentProject->objectFolder(item.get()) : nullptr;
    if (!m_currentProject) return false;
    if (wasRegistered) {
        if (!m_currentProject->registry().move(item->guid(), parent->guid(), installedIndex))
            return false;
    } else {
        if (!m_currentProject->registry().attach(item, parent->guid(), installedIndex))
            return false;
    }
    const auto rollback = [&] {
        if (wasRoot) {
            auto detached = m_currentProject->registry().detach(item->guid());
            if (detached) {
                const bool restoredRoot = m_currentProject->registry().attachRoot(
                    std::move(detached), ItemTypeCatalog::bucketOf(item->type),
                    oldRootFolder, oldRootIndex ? static_cast<int>(*oldRootIndex) : -1);
                Q_ASSERT(restoredRoot);
            }
        } else if (!wasRegistered) {
            auto detached = m_currentProject->registry().detach(item->guid());
            Q_ASSERT(detached != nullptr);
        }
        if (oldSelections) parent->comp<VSelection>()->selections = *oldSelections;
        item->parentRef = oldParentRef;
    };
    if (parent->type == ProjectItem::Type::Container) {
        std::vector<SelectionEntry> rows;
        bool restoreExactRows = false;
        if (restoredOccurrences) {
            rows = *restoredOccurrences;
            restoreExactRows = true;
        } else if (restoredOccurrence) {
            rows = {*restoredOccurrence};
            restoreExactRows = true;
        }
        if (rows.empty()) {
            if (!restoreExactRows
                && !PlayablePropertyAuthoringV1::addContainerChildOccurrence(
                    *parent, item->guid())) {
                rollback();
                return false;
            }
        } else {
            for (const auto& row : rows) {
                if (!PlayablePropertyAuthoringV1::addContainerChildOccurrence(
                        *parent, item->guid(), row)) {
                    rollback();
                    return false;
                }
            }
        }
    }

    const bool hasFieldGroups =
        PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type);
    if (hasFieldGroups) {
        item->parentRef = ParentRef{};
        if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(parent->type)) {
            item->parentRef.kind = ParentRef::Kind::Item;
            item->parentRef.guid = parent->guid();
            item->parentRef.documentId = parent->guid();
        }
    }

    if (!PlayablePropertyAuthoringV1::validateContainerOccurrences(*parent)
        || (hasFieldGroups && (!m_currentProject
            || !validateFieldGroupProject(*m_currentProject).ok()
            || !refreshFieldGroupDerivedViews(*m_currentProject)))) {
        rollback();
        return false;
    }

    if (createDefaultClip && !ensureTrackChildClip(parent, item.get())) {
        rollback();
        return false;
    }

    item->markDirty();
    parent->markDirty();
    if (m_currentProject) {
        m_currentProject->registry().touch(item->guid());
        m_currentProject->registry().touch(parent->guid());
    }

    // Extension point ④: buses mirror into the engine BusTree at insertion time,
    // covering both fresh creation and undo/redo restore (which both funnel
    // through here). Other types are driven by the item* runtime-sync signals,
    // so they are left untouched.
    if (item->type == ProjectItem::Type::Bus) {
        materializeBusSubtree(item.get(), busRuntimeHandle(parent));
    }
    return true;
}

ProjectItem* findItemByGuidInProject(ProjectData* project, const QUuid& guid)
{
    if (!project || guid.isNull()) return nullptr;
    return project->registry().item(guid);
}

ProjectItem* ProjectManager::findItemByGuid(const QUuid& guid) const
{
    return findItemByGuidInProject(m_currentProject.get(), guid);
}

ProjectItem* ProjectManager::findItemByObjectID(uint32_t objectID) const
{
    return findItemByObjectIDInProject(m_currentProject.get(), objectID);
}

std::vector<ProjectItem*> ProjectManager::findItemsByObjectID(
    std::span<const uint32_t> objectIDs) const
{
    return findItemsByObjectIDInProject(m_currentProject.get(), objectIDs);
}

ProjectItem* ProjectManager::findItemByRuntimeStableId(harken::studio::types::ObjectId runtimeStableId) const
{
    if (!m_currentProject || harken::studio::types::IsNull(runtimeStableId)) return nullptr;
    return m_currentProject->registry().item(authoringUuid(runtimeStableId));
}


bool ProjectManager::isClipboardEligible(const ProjectItem* it)
{
    if (!it) return false;
    if (it->type == ProjectItem::Type::Bus) return false;
    if (it->isSpatialObject()) return false;
    if (!ItemTypeCatalog::isUserFacingType(it->type)) return false;
    return true;
}

bool ProjectManager::canSetClipboard(const QList<ProjectItem*>& items) const
{
    if (!m_currentProject) return false;
    const QList<ProjectItem*> roots = normalizeSubtreeItems(items);
    if (roots.isEmpty())
        return false;
    for (ProjectItem* it : roots) {
        if (!isClipboardEligible(it) || it->guid().isNull())
            return false;
        if (!validateNewAuthoring(*this, *it, nullptr))
            return false;
        if (!validatePlaybackReferences(*it, nullptr))
            return false;
    }
    return true;
}

int ProjectManager::setClipboard(const QList<ProjectItem*>& items, ClipboardOp op)
{
    if (op == ClipboardOp::None) { clearClipboard(); return 0; }
    if (!canSetClipboard(items))
        return 0;

    const QList<ProjectItem*> roots = normalizeSubtreeItems(items);
    std::vector<QUuid> guids;
    std::vector<ClipboardCopy> copies;
    std::unique_ptr<ProjectSerializer> serializer;
    if (op == ClipboardOp::Copy) {
        serializer = std::make_unique<ProjectSerializer>();
        if (!serializer->prepareReferenceWrite(*m_currentProject)) {
            emit errorOccurred(serializer->lastError());
            return 0;
        }
        copies.reserve(static_cast<size_t>(roots.size()));
    }
    guids.reserve(static_cast<size_t>(roots.size()));
    for (ProjectItem* it : roots) {
        guids.push_back(it->guid());
        if (serializer) {
            const auto json = serializer->projectItemToJson(*it);
            auto snapshot = std::make_shared<ProjectItem>();
            if (json.isEmpty() || !serializer->projectItemFromJson(json, *snapshot)) {
                emit errorOccurred(serializer->lastError());
                return 0;
            }
            auto groups = PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(it->type)
                ? captureRootFieldGroups(it) : std::nullopt;
            copies.push_back({std::move(snapshot), std::move(groups)});
        }
    }

    m_clipboardOp    = op;
    m_clipboardGuids = std::move(guids);
    m_clipboardCopies = std::move(copies);
    m_clipboardSerializer = std::move(serializer);
    return static_cast<int>(m_clipboardGuids.size());
}

void ProjectManager::clearClipboard()
{
    m_clipboardOp = ClipboardOp::None;
    m_clipboardGuids.clear();
    m_clipboardCopies.clear();
    m_clipboardSerializer.reset();
}

std::vector<const ProjectItem*> ProjectManager::resolveClipboardSources() const
{
    std::vector<const ProjectItem*> out;
    if (!m_currentProject) return out;
    out.reserve(m_clipboardGuids.size());
    if (m_clipboardOp == ClipboardOp::Copy) {
        for (const auto& copy : m_clipboardCopies)
            out.push_back(copy.item.get());
        return out;
    }
    for (const QUuid& g : m_clipboardGuids) {
        if (ProjectItem* it = findItemByGuidInProject(m_currentProject.get(), g))
            out.push_back(it);
    }
    return out;
}

ProjectItem* ProjectManager::resolvePasteParent(ProjectItem* target, ProjectItem::Type childType) const
{
    if (!target) return nullptr;
    if (canBeChildOf(childType, target->type)) return target;
    if (target->parent() && canBeChildOf(childType, target->parent()->type))
        return target->parent();
    return nullptr;
}

std::shared_ptr<ProjectItem> ProjectManager::cloneSubtreeDetached(
    const ProjectItem* src, const ProjectItem* parent, const QString& folderPath,
    const ProjectSerializer* snapshotSerializer)
{
    if (!src || !m_currentProject) return nullptr;
    const auto authoring = validateNewAuthoring(*this, *src, nullptr);
    if (!authoring) {
        emit errorOccurred(authoring.message);
        return nullptr;
    }
    QString referenceError;
    if (!validatePlaybackReferences(*src, &referenceError)) {
        emit errorOccurred(referenceError);
        return nullptr;
    }
    if (!snapshotSerializer && !m_serializer.prepareReferenceWrite(*m_currentProject)) {
        emit errorOccurred(m_serializer.lastError());
        return nullptr;
    }

    const auto& serializer = snapshotSerializer ? *snapshotSerializer : m_serializer;
    const QJsonObject j = serializer.projectItemToJson(*src);
    if (j.isEmpty()) {
        emit errorOccurred(serializer.lastError());
        return nullptr;
    }
    auto clone = std::make_shared<ProjectItem>();
    if (!serializer.projectItemFromJson(j, *clone)) {
        emit errorOccurred(serializer.lastError());
        return nullptr;
    }

    QHash<QUuid, QUuid> guidMap;
    QHash<uint32_t, uint32_t> objectIdMap;
    if (!DetachedItemBuilder::remintSubtree(
            *clone, [this]() { return m_currentProject->generateObjectID(); },
            &guidMap, &objectIdMap)
        || !DetachedItemBuilder::setName(
            *clone, suggestUniqueName(src->type, src->name(), nullptr, {}, parent, folderPath))) {
        return nullptr;
    }
    std::function<void(ProjectItem*)> remintInternalEntities = [&](ProjectItem* node) {
        if (!node) return;
        if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(node->type)) {
            node->parentRef = ParentRef{};
            if (node->parent()
                && PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(node->parent()->type)) {
                node->parentRef.kind = ParentRef::Kind::Item;
                node->parentRef.guid = node->parent()->guid();
                node->parentRef.documentId = node->parent()->guid();
            }
        }
        if (node->type == ProjectItem::Type::Container) {
            for (auto* table : node->comp<VSelection>()->selections.tables()) {
                for (auto& row : table->entries) {
                    const auto mapped = guidMap.constFind(row.childGuid);
                    if (mapped != guidMap.cend()) row.childGuid = mapped.value();
                }
                for (auto& row : table->matchRows) row.target = guidMap.value(row.target, row.target);
            }
        }
        if (auto* selection = node->comp<VSelection>()) {
            QHash<QUuid, QUuid> rowGuids;
            auto& data = selection->selections;
            data.remapVariables(guidMap);
            for (auto& row : data.blendAxes) {
                rowGuids.insert(row.guid, QUuid::createUuid());
                row.guid = rowGuids.value(row.guid);
            }
            for (auto* table : data.tables())
                for (auto& entry : table->entries)
                    for (auto& curve : entry.curves) curve.rowGuid = rowGuids.value(curve.rowGuid, curve.rowGuid);
            for (TransitionRuleDef& rule : selection->transitions.rules) {
                for (auto* reference : {&rule.source, &rule.target}) {
                    if (!*reference) continue;
                    const auto mapped = guidMap.constFind(**reference);
                    if (mapped != guidMap.cend())
                        *reference = mapped.value();
                }
            }
        }
        if (auto* sound = node->comp<VSound>())
            SoundSourceSemantics::remintEntries(*sound);
        if (auto* mix = node->comp<VMixNode>()) {
            for (auto& send : mix->sends) {
                send.id = QUuid::createUuid();
                send.targetBusID = objectIdMap.value(send.targetBusID, send.targetBusID);
            }
            for (auto& sidechain : mix->sidechains) {
                sidechain.id = QUuid::createUuid();
                sidechain.targetBusID = objectIdMap.value(sidechain.targetBusID, sidechain.targetBusID);
            }
            auto bindings = mix->bindings.entries();
            for (auto& binding : bindings) {
                binding.guid = QUuid::createUuid();
                binding.variable = guidMap.value(binding.variable, binding.variable);
            }
            mix->bindings.replace(std::move(bindings));
            remintEffectIdentities(*node);
        }
        if (auto* timeline = node->comp<VTrack>()) {
            for (Clip& clip : timeline->clips.items) {
                clip.clipGuid = QUuid::createUuid();
                const auto target = guidMap.constFind(clip.targetGuid);
                if (target != guidMap.cend()) clip.targetGuid = target.value();
            }
        }
        if (auto* timeline = node->comp<VSegment>())
            for (Marker& marker : timeline->markers.items) {
                marker.markerGuid = QUuid::createUuid();
            }
        for (const auto& child : node->children())
            remintInternalEntities(child.get());
    };
    remintInternalEntities(clone.get());
    if (!validatePlaybackReferences(*clone, &referenceError)) {
        emit errorOccurred(referenceError);
        return nullptr;
    }
    const bool clearedCloneParent = DetachedItemBuilder::setParent(*clone, nullptr);
    Q_ASSERT(clearedCloneParent);
    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(clone->type))
        clone->parentRef = ParentRef{};
    PhysicalFolder* folder = parent ? m_currentProject->objectFolder(parent)
        : m_currentProject->findFolderByPath(
            ItemTypeCatalog::folderNameOf(ItemTypeCatalog::bucketOf(clone->type)), folderPath);
    const auto locate = [&](auto&& self, const ProjectItem* item) -> void {
        m_currentProject->setObjectFileLocation(item, folder, {});
        for (const auto& child : item->children())
            if (child) self(self, child.get());
    };
    locate(locate, clone.get());
    return clone;
}

class CloneClipTargetCommand final : public TransactionalUndoCommand
{
public:
    CloneClipTargetCommand(ProjectManager& manager, ProjectItem* parent,
                           std::shared_ptr<ProjectItem> item,
                           QHash<QUuid, ProjectDocumentBinding> locations)
        : TransactionalUndoCommand(QObject::tr("Copy clip target"), nullptr, false)
        , manager_(manager)
        , projectId_(manager.currentProject()->projectId)
        , parentGuid_(parent->guid())
        , item_(std::move(item))
        , locations_(std::move(locations))
    {}

private:
    bool apply(bool redo) override
    {
        auto* project = manager_.currentProject();
        if (!project || project->projectId != projectId_)
            return false;
        auto* parent = manager_.findItemByGuid(parentGuid_);
        if (!parent || parent->type != ProjectItem::Type::Track)
            return false;
        if (redo) {
            if (manager_.findItemByGuid(item_->guid()))
                return false;
            std::vector<QUuid> installed;
            for (auto it = locations_.cbegin(); it != locations_.cend(); ++it) {
                if (project->documentBindings.contains(it.key())) continue;
                project->documentBindings.insert(it.key(), it.value());
                installed.push_back(it.key());
            }
            if (!manager_.restoreItemInternal(parent, item_, index_, std::nullopt, nullptr, false)) {
                for (const auto& guid : installed) project->documentBindings.remove(guid);
                return false;
            }
            ProjectManager::restoreReferencesFromLog(references_, project);
            emit manager_.itemCreated(item_.get());
        } else {
            if (manager_.findItemByGuid(item_->guid()) != item_.get()
                || item_->parent() != parent
                || !manager_.deleteItemInternal(parent, item_, &index_, &references_))
                return false;
            emit manager_.itemDeleted(item_.get());
        }
        return true;
    }

    ProjectManager& manager_;
    QString projectId_;
    QUuid parentGuid_;
    std::shared_ptr<ProjectItem> item_;
    QHash<QUuid, ProjectDocumentBinding> locations_;
    int index_ = -1;
    DeletedSubtreeRefLog references_;
};

std::unique_ptr<TransactionalUndoCommand> ProjectManager::makeClipTargetCloneCommand(
    const ProjectItem* source, ProjectItem* destinationTrack,
    ProjectItem** clone, QString* error)
{
    if (clone) *clone = nullptr;
    if (error) error->clear();
    if (!m_currentProject || !source || !destinationTrack
        || destinationTrack->type != ProjectItem::Type::Track
        || !ItemTypeCatalog::isTimelineClipTarget(source->type)
        || findItemByGuid(source->guid()) != source
        || findItemByGuid(destinationTrack->guid()) != destinationTrack) {
        if (error) *error = tr("The clip target or destination Track is unavailable.");
        return {};
    }
    const auto authoring = validateNewAuthoring(*this, *source, destinationTrack);
    if (!authoring) {
        if (error) *error = authoring.message;
        return {};
    }
    auto identityGuard = guardFieldGroupIdentities(m_currentProject, source->type);
    auto copy = cloneSubtreeDetached(source, destinationTrack);
    if (!copy) {
        if (error) *error = tr("The clip target could not be copied.");
        return {};
    }
    identityGuard.dismiss();
    QHash<QUuid, ProjectDocumentBinding> locations;
    std::vector<ProjectItem*> pending{copy.get()};
    while (!pending.empty()) {
        auto* item = pending.back();
        pending.pop_back();
        locations.insert(item->guid(), m_currentProject->documentBindings.take(item->guid()));
        for (const auto& child : item->children()) pending.push_back(child.get());
    }
    if (clone) *clone = copy.get();
    return std::make_unique<CloneClipTargetCommand>(
        *this, destinationTrack, std::move(copy), std::move(locations));
}

bool ProjectManager::canPasteClipboard(ProjectItem* target) const
{
    if (!m_currentProject || !target || clipboardEmpty())
        return false;
    const auto sources = resolveClipboardSources();
    if (sources.empty() || sources.size() != m_clipboardGuids.size())
        return false;

    std::vector<FieldGroupParentSnapshot> placements;
    std::vector<FieldGroupCopySnapshot> copies;
    for (const ProjectItem* src : sources) {
        if (!src || !ItemTypeCatalog::isUserFacingType(src->type))
            return false;
        ProjectItem* parent = resolvePasteParent(target, src->type);
        if (!parent)
            return false;
        if (!PlayablePropertyAuthoringV1::validateContainerOccurrences(*parent)) return false;
        if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(src->type)) {
            if (m_clipboardOp == ClipboardOp::Cut)
                placements.push_back({src->guid(), parent->guid()});
            else
                copies.push_back({src, parent->guid()});
        }
        if (m_clipboardOp == ClipboardOp::Cut) {
            QString reason;
            if (!validateMoveConstraints(src, parent, &reason))
                return false;
        } else {
            if (!validatePlacement(src->type, parent, src, nullptr)
                || !validatePlaybackReferences(*src, nullptr))
                return false;
            if (!validateNewAuthoring(*this, *src, parent))
                return false;
            if (src->type == ProjectItem::Type::Bus) {
                QString reason;
                if (!validateStructuralPlacement(src->type, parent, &reason, nullptr))
                    return false;
            }
        }
    }
    return (placements.empty() && copies.empty())
        || validateFieldGroupProject(*m_currentProject, {}, placements, copies).ok();
}

bool ProjectManager::canPasteClipboardAtBucketRoot(const QString& bucketFolder) const
{
    if (!m_currentProject || clipboardEmpty())
        return false;
    if (m_clipboardOp == ClipboardOp::Cut)
        return false;
    if (!m_currentProject->getBucketForFolder(bucketFolder))
        return false;
    if (m_clipboardCopies.empty())
        return false;
    const std::vector<ProjectItem::Type> allowed = allowedTopLevelTypesForBucket(bucketFolder);
    std::vector<FieldGroupCopySnapshot> copies;
    for (const auto& copy : m_clipboardCopies) {
        const ProjectItem* src = copy.item.get();
        if (!src || !ItemTypeCatalog::isUserFacingType(src->type))
            return false;
        if (!validateNewAuthoring(*this, *src, nullptr))
            return false;
        if (!validatePlaybackReferences(*src, nullptr))
            return false;
        if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(src->type)) {
            if (!copy.rootGroups) return false;
            copies.push_back({src, {}, &*copy.rootGroups});
        }
        if (std::find(allowed.begin(), allowed.end(), src->type) == allowed.end())
            return false;
    }
    return copies.empty() || validateFieldGroupProject(*m_currentProject, {}, {}, copies).ok();
}

std::vector<ProjectItem*> ProjectManager::pasteClipboard(ProjectItem* target)
{
    std::vector<ProjectItem*> result;
    if (!m_currentProject) { emit errorOccurred("No project loaded."); return result; }
    if (!target)           { emit errorOccurred("Select a destination to paste into."); return result; }
    if (clipboardEmpty())  { emit errorOccurred("Clipboard is empty."); return result; }
    if (!canPasteClipboard(target)) {
        emit errorOccurred("Cannot paste here.");
        return result;
    }

    const auto sources = resolveClipboardSources();
    if (sources.empty()) {
        emit errorOccurred("Clipboard sources no longer exist.");
        clearClipboard();
        return result;
    }

    if (m_clipboardOp == ClipboardOp::Cut) {
        struct PastePair { ProjectItem* src; ProjectItem* parent; };
        std::vector<PastePair> pairs;
        pairs.reserve(sources.size());
        for (const ProjectItem* source : sources) {
            ProjectItem* src = findItemByGuid(source->guid());
            ProjectItem* parent = resolvePasteParent(target, src->type);
            QString reason;
            if (!parent || !validateMoveConstraints(src, parent, &reason)) {
                emit errorOccurred(reason.isEmpty()
                    ? QString("Cannot paste '%1' here.").arg(src->name())
                    : reason);
                return result;
            }
            pairs.push_back({ src, parent });
        }
        std::vector<PhysicalItemMove> physicalMoves;
        for (const PastePair& p : pairs) {
            if (p.src->parent() != p.parent && ItemTypeCatalog::isFolderAddressable(p.src->type))
                physicalMoves.push_back({p.src, m_currentProject->objectFolder(p.parent)});
        }
        std::vector<std::unique_ptr<TransactionalUndoCommand>> moves;
        for (const PastePair& p : pairs)
            if (p.src->parent() != p.parent)
                moves.push_back(std::make_unique<MoveItemCommand>(p.src, p.parent));
        if (!executePhysicalMoves(physicalMoves, {},
                makeMoveCommand(std::move(moves), tr("Cut / Paste")))) return result;
        for (const auto& pair : pairs) result.push_back(pair.src);
        if (!result.empty()) clearClipboard();
        return result;
    }

    struct PastePair { const ProjectItem* src; ProjectItem* parent; };
    std::vector<PastePair> pairs;
    pairs.reserve(sources.size());
    for (const ProjectItem* src : sources) {
        ProjectItem* parent = resolvePasteParent(target, src->type);
        const auto authoring = validateNewAuthoring(*this, *src, parent);
        if (!authoring) {
            emit errorOccurred(authoring.message);
            return result;
        }
        if (!parent) {
            emit errorOccurred(QString("Cannot paste '%1' here.").arg(src->name()));
            return result;
        }
        // Bus fan-out / depth limits apply to a pasted clone exactly as they do
        // to a moved bus; the send-loop sub-check is a move-only concern (a fresh
        // clone has no incoming edges yet), so instance is null here.
        if (src->type == ProjectItem::Type::Bus) {
            QString reason;
            if (!validateStructuralPlacement(src->type, parent, &reason, nullptr)) {
                emit errorOccurred(reason);
                return result;
            }
        }
        pairs.push_back({ src, parent });
    }
    if (pairs.empty()) {
        emit errorOccurred("Nothing could be pasted into the selected destination.");
        return result;
    }

    bool pasteMacroStarted = false;
    for (const PastePair& p : pairs) {
        auto identityGuard = guardFieldGroupIdentities(m_currentProject, p.src->type);
        auto clone = cloneSubtreeDetached(p.src, p.parent, {}, m_clipboardSerializer.get());
        if (!clone || !restoreItemInternal(p.parent, clone)) {
            emit errorOccurred(QString("Failed to paste '%1'; the batch was stopped.").arg(p.src->name()));
            break;
        }
        identityGuard.dismiss();

        if (!pasteMacroStarted) {
            UndoRedoManager::instance().beginMacro(tr("Paste"));
            pasteMacroStarted = true;
        }
        emit itemCreated(clone.get());
        UndoRedoManager::instance().push(new CreateProjectItemCommand(p.parent, clone));
        requestResync(clone.get());
        result.push_back(clone.get());
    }
    if (pasteMacroStarted) UndoRedoManager::instance().endMacro();
    return result;
}

std::vector<ProjectItem*> ProjectManager::pasteClipboardAtBucketRoot(const QString& bucketFolder)
{
    std::vector<ProjectItem*> result;
    if (!m_currentProject) { emit errorOccurred("No project loaded."); return result; }
    if (clipboardEmpty())  { emit errorOccurred("Clipboard is empty."); return result; }
    if (m_clipboardOp == ClipboardOp::Cut) {
        emit errorOccurred("Cut objects need an object destination; top-level paste only accepts copied objects.");
        return result;
    }

    auto* bucket = m_currentProject->getBucketForFolder(bucketFolder);
    if (!bucket) {
        emit errorOccurred(QString("Unknown bucket folder '%1'.").arg(bucketFolder));
        return result;
    }

    if (!canPasteClipboardAtBucketRoot(bucketFolder)) {
        emit errorOccurred("Nothing could be pasted at the top level of this section.");
        return result;
    }

    bool pasteMacroStarted = false;
    for (const auto& copy : m_clipboardCopies) {
        const ProjectItem* src = copy.item.get();
        auto identityGuard = guardFieldGroupIdentities(m_currentProject, src->type);
        auto clone = cloneSubtreeDetached(src, nullptr, {}, m_clipboardSerializer.get());
        if (!clone) {
            emit errorOccurred(QString("Failed to paste '%1'; the batch was stopped.").arg(src->name()));
            break;
        }
        if (copy.rootGroups) {
            clone->fieldGroups = *copy.rootGroups;
            remintEffectIdentities(*clone);
        }

        if (ProjectLoaderInternal::isLayersBucketRootType(clone->type)) {
            clone->parentRef = ParentRef{};
            clone->parentRef.kind = ParentRef::Kind::Root;
        }
        const auto* bucketFacts = ItemTypeCatalog::bucketFactsForFolder(bucketFolder);
        if (!bucketFacts
            || !m_currentProject->registry().attachRoot(
                clone, bucketFacts->bucket, m_currentProject->objectFolder(clone.get()))) {
            emit errorOccurred(QString("Failed to paste '%1'; the batch was stopped.").arg(src->name()));
            break;
        }
        if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(clone->type)
            && (!validateFieldGroupProject(*m_currentProject).ok()
                || !refreshFieldGroupDerivedViews(*m_currentProject))) {
            auto detached = m_currentProject->registry().detach(clone->guid());
            Q_ASSERT(detached != nullptr);
            emit errorOccurred(QString("Failed to paste '%1'; the batch was stopped.").arg(src->name()));
            break;
        }

        identityGuard.dismiss();
        clone->markDirty();

        if (!pasteMacroStarted) {
            UndoRedoManager::instance().beginMacro(tr("Paste"));
            pasteMacroStarted = true;
        }
        emit itemCreated(clone.get());
        UndoRedoManager::instance().push(new CreateProjectItemCommand(nullptr, clone));
        requestResync(clone.get());
        result.push_back(clone.get());
    }
    if (pasteMacroStarted) UndoRedoManager::instance().endMacro();
    return result;
}

std::optional<DefinitionFieldGroups> ProjectManager::captureRootFieldGroups(
    const ProjectItem* item, QString* error,
    std::span<const FieldGroupDefinitionSnapshot> replacements) const
{
    const auto fail = [error](const QString& message) -> std::optional<DefinitionFieldGroups> {
        if (error) *error = message;
        return {};
    };
    if (!m_currentProject || !item
        || !PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type))
        return fail(QStringLiteral("A field group definition is required"));
    if (findItemByGuid(item->guid()) != item)
        return fail(QStringLiteral("Field group definition is not in the project"));
    const auto validation = validateFieldGroupProject(*m_currentProject, replacements);
    if (!validation.ok()) return fail(validation.diagnostics.front().message);
    const auto groupsFor = [&](const ProjectItem& definition) {
        const auto replacement = std::find_if(replacements.begin(), replacements.end(),
            [&](const auto& snapshot) { return snapshot.definition == definition.guid(); });
        return replacement == replacements.end() ? &definition.fieldGroups : &replacement->groups;
    };
    const auto view = buildFieldGroupProjectView(*m_currentProject, groupsFor);
    const auto identity = toFieldGroupGuid(item->guid());
    const auto found = std::find_if(view.definitions.begin(), view.definitions.end(),
        [&](const auto& definition) {
            return definition.guid == identity;
        });
    if (found == view.definitions.end())
        return fail(QStringLiteral("Field group definition is not in the project"));
    const FieldGroupResolver resolver(view.definitions,
        toFieldGroupGuid(m_currentProject->busses().front().rootItem->guid()));
    std::vector<FieldGroupScope> scopes{std::nullopt};
    for (const auto& platform : m_currentProject->platforms)
        scopes.push_back(toFieldGroupGuid(platform.id));
    const auto& authored = *groupsFor(*item);
    auto result = authored;
    QHash<QUuid, QUuid> copiedEffects;
    const auto capture = [&]<typename Payload>(const AuthoredGroup<Payload>& before,
                                               AuthoredGroup<Payload>& after,
                                               FieldGroupId group) {
        std::vector<Payload> values(scopes.size());
        for (std::size_t i = 0; i < scopes.size(); ++i) {
            const auto resolved = resolver.Resolve(identity, scopes[i], group);
            if (!resolved.ok()) return false;
            values[i] = std::get<Payload>(resolved.value->payload);
            if constexpr (std::is_same_v<Payload, EffectFieldGroup>) {
                if (resolved.value->source.definition != identity) {
                    auto entries = values[i].effects.entries();
                    for (auto& entry : entries) {
                        if (!copiedEffects.contains(entry.guid))
                            copiedEffects.insert(entry.guid, QUuid::createUuid());
                        entry.guid = copiedEffects.value(entry.guid);
                    }
                    values[i].effects.replace(std::move(entries));
                }
            }
        }
        after.shared.localHistory = values[0];
        after.shared.localFields = FieldGroupPropertyMask(Payload::groupId);
        after.platforms.clear();
        if (IsFieldGroupRowList(group)) return true;
        for (std::size_t i = 1; i < scopes.size(); ++i) {
            const auto platform = *scopes[i];
            const auto original = before.platforms.find(platform);
            auto fields = FieldGroupDifferenceMask(values[i], values[0]);
            if (original != before.platforms.end() && original->second.localHistory)
                fields |= original->second.localFields;
            if (fields != 0) {
                if constexpr (std::is_same_v<Payload, MediaLoadingValues>)
                    fields = FieldGroupPropertyMask(group);
                Payload payload;
                CopyFieldGroupFields(payload, values[i], fields);
                after.platforms.emplace(platform, GroupState<Payload>{FieldGroupMode::UseShared, std::move(payload), fields});
            }
        }
        return true;
    };
    if (!capture(authored.output, result.output, FieldGroupId::Output)
        || !capture(authored.send, result.send, FieldGroupId::Send)
        || !capture(authored.sidechain, result.sidechain, FieldGroupId::Sidechain)
        || !capture(authored.spatialRating, result.spatialRating, FieldGroupId::SpatialRating)
        || !capture(authored.effects, result.effects, FieldGroupId::Effect)
        || !capture(authored.conversion, result.conversion, FieldGroupId::Conversion)
        || !capture(authored.mediaLoading, result.mediaLoading, FieldGroupId::MediaLoading))
        return fail(QStringLiteral("Cannot preserve the current field group values"));
    return result;
}

bool ProjectManager::isDuplicable(const ProjectItem* item)
{
    return isClipboardEligible(item);
}

bool ProjectManager::canDuplicateItems(const QList<ProjectItem*>& items) const
{
    if (!m_currentProject)
        return false;
    const QList<ProjectItem*> roots = normalizeSubtreeItems(items);
    if (roots.isEmpty())
        return false;
    for (ProjectItem* src : roots) {
        if (!isDuplicable(src) || src->guid().isNull())
            return false;
        if (!validateNewAuthoring(*this, *src, src->parent()))
            return false;
        if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(src->type)
            && !validateFieldGroupProject(*m_currentProject).ok()) return false;
        if (!validatePlaybackReferences(*src, nullptr)) return false;
        if (src->parent() && !validatePlacement(src->type, src->parent(), src, nullptr))
            return false;
        if (!src->parent()) {
            const ProjectFileBinding* owner = findFileBindingForItem(*m_currentProject, src);
            if (!owner || !m_currentProject->getBucketForFolder(owner->parentFolder))
                return false;
        } else if (src->type == ProjectItem::Type::Bus) {
            QString reason;
            if (!validateStructuralPlacement(src->type, src->parent(), &reason, nullptr))
                return false;
        }
    }
    return true;
}

std::vector<ProjectItem*> ProjectManager::duplicateItems(const QList<ProjectItem*>& items)
{
    std::vector<ProjectItem*> result;
    if (!m_currentProject) {
        emit errorOccurred("No project loaded.");
        return result;
    }
    const QList<ProjectItem*> roots = normalizeSubtreeItems(items);
    if (!canDuplicateItems(roots))
        return result;

    const bool macro = roots.size() > 1;
    if (macro)
        UndoRedoManager::instance().beginMacro(tr("Duplicate %1 items").arg(roots.size()));
    for (ProjectItem* src : roots) {
        ProjectItem* clone = duplicateItem(src);
        if (!clone) {
            if (macro)
                UndoRedoManager::instance().endMacro();
            return result;
        }
        result.push_back(clone);
    }
    if (macro)
        UndoRedoManager::instance().endMacro();
    return result;
}

ProjectItem* ProjectManager::duplicateItem(ProjectItem* src)
{
    if (!m_currentProject) { emit errorOccurred("No project loaded."); return nullptr; }
    if (!src) return nullptr;
    const auto authoring = validateNewAuthoring(*this, *src, src->parent());
    if (!authoring) {
        emit errorOccurred(authoring.message);
        return nullptr;
    }

    auto identityGuard = guardFieldGroupIdentities(m_currentProject, src->type);
    auto clone = cloneSubtreeDetached(src, src->parent(),
                                     m_currentProject->itemFolderPath(src));
    if (!clone) return nullptr;

    if (ProjectItem* parent = src->parent()) {
        if (src->type == ProjectItem::Type::Bus) {
            QString reason;
            if (!validateStructuralPlacement(src->type, parent, &reason, nullptr)) {
                emit errorOccurred(reason);
                return nullptr;
            }
        }
        if (!restoreItemInternal(parent, clone))
            return nullptr;
        identityGuard.dismiss();

        emit itemCreated(clone.get());
        UndoRedoManager::instance().push(new CreateProjectItemCommand(parent, clone));
        requestResync(clone.get());
        return clone.get();
    }

    const ProjectFileBinding* owner = findFileBindingForItem(*m_currentProject, src);
    const auto* bucket = owner ? m_currentProject->getBucketForFolder(owner->parentFolder)
                         : nullptr;
    const auto* bucketFacts = owner ? ItemTypeCatalog::bucketFactsForFolder(owner->parentFolder)
                                    : nullptr;
    if (!bucket || !bucketFacts) {
        emit errorOccurred(QString("Cannot duplicate '%1': it has no owning section.").arg(src->name()));
        return nullptr;
    }

    if (ProjectLoaderInternal::isLayersBucketRootType(clone->type)) {
        clone->parentRef = ParentRef{};
        clone->parentRef.kind = ParentRef::Kind::Root;
    }
    if (!m_currentProject->registry().attachRoot(
            clone, bucketFacts->bucket, m_currentProject->objectFolder(clone.get())))
        return nullptr;
    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(clone->type)
        && (!validateFieldGroupProject(*m_currentProject).ok()
            || !refreshFieldGroupDerivedViews(*m_currentProject))) {
        auto detached = m_currentProject->registry().detach(clone->guid());
        Q_ASSERT(detached != nullptr);
        return nullptr;
    }

    identityGuard.dismiss();
    clone->markDirty();

    emit itemCreated(clone.get());
    UndoRedoManager::instance().push(new CreateProjectItemCommand(nullptr, clone));
    requestResync(clone.get());
    return clone.get();
}

bool ProjectManager::pasteProperties(const ProjectItem* source, const QList<ProjectItem*>& targets)
{
    if (!canPasteProperties(source, targets)) return false;
    const auto unique = uniqueItemsByGuid(targets);
    const std::vector<ProjectItem*> applicable(unique.begin(), unique.end());

    auto* cmd = new PastePropertiesCommand(applicable, source);
    if (cmd->appliedCount() == 0) {
        delete cmd;
        return true;
    }
    UndoRedoManager::instance().push(cmd);
    return true;
}

bool ProjectManager::canPasteProperties(const ProjectItem* source, const QList<ProjectItem*>& targets) const
{
    if (!m_currentProject || !source || !source->comp<VMixNode>() || targets.isEmpty())
        return false;
    if (findItemByGuid(source->guid()) != source
        && std::none_of(m_clipboardCopies.begin(), m_clipboardCopies.end(),
            [source](const auto& copy) { return copy.item.get() == source; }))
        return false;
    for (ProjectItem* target : targets) {
        if (!target || target->type != source->type || !target->comp<VMixNode>()
            || findItemByGuid(target->guid()) != target)
            return false;
    }
    return true;
}

bool ProjectManager::canPastePropertiesFromClipboard(const QList<ProjectItem*>& targets) const
{
    if (clipboardCount() != 1) return false;
    const auto sources = resolveClipboardSources();
    return sources.size() == 1 && canPasteProperties(sources.front(), targets);
}

bool ProjectManager::pastePropertiesFromClipboard(const QList<ProjectItem*>& targets)
{
    if (!m_currentProject) { emit errorOccurred("No project loaded."); return false; }

    const auto sources = resolveClipboardSources();
    if (sources.size() != 1) {
        emit errorOccurred("Paste Properties needs exactly one copied source.");
        return false;
    }
    return pasteProperties(sources.front(), targets);
}

namespace {

std::vector<DeletedSubtreeRefLog::FieldGroupRef> fieldGroupReferenceRemovals(
    ProjectData& project, ProjectItem* deletedRoot, const ProjectItem* fallbackParent)
{
    std::set<harken::studio::project_schema::AuthoringGuid> deleted;
    QSet<QUuid> deletedGuids;
    std::function<void(ProjectItem*)> collect = [&](ProjectItem* item) {
        if (!item) return;
        deletedGuids.insert(item->guid());
        deleted.insert(toFieldGroupGuid(item->guid()));
        for (const auto& child : item->children()) collect(child.get());
    };
    collect(deletedRoot);
    std::vector<ProjectItem*> candidates;
    QSet<QUuid> seen;
    const auto& registry = project.registry();
    for (const QUuid& targetGuid : deletedGuids) {
        for (const ObjectReference& ref : registry.referencesTo(targetGuid)) {
            if (deletedGuids.contains(ref.source) || seen.contains(ref.source)) continue;
            if (ref.role != RefRole::OutputBus && ref.role != RefRole::Send
                && ref.role != RefRole::Sidechain && ref.role != RefRole::Attenuation
                && ref.role != RefRole::Conversion && ref.role != RefRole::Effect) {
                continue;
            }
            ProjectItem* owner = registry.item(ref.source);
            if (!owner || !PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(owner->type))
                continue;
            seen.insert(ref.source);
            candidates.push_back(owner);
        }
    }
    if (candidates.empty()) return {};
    std::sort(candidates.begin(), candidates.end(),
              [](const ProjectItem* a, const ProjectItem* b) { return a->guid() < b->guid(); });
    const ProjectItem* effectiveParent = fallbackParent ? fallbackParent : deletedRoot->parent();
    const auto* fallback = effectiveParent && effectiveParent->type == ProjectItem::Type::Bus
        ? effectiveParent : (project.busses().empty() ? nullptr : project.busses().front().rootItem.get());
    const auto fallbackGuid = fallback ? toFieldGroupGuid(fallback->guid()) : harken::studio::project_schema::AuthoringGuid{};
    std::vector<DeletedSubtreeRefLog::FieldGroupRef> result;
    const auto editActive = [](auto& group, bool root, const auto& edit) {
        bool sharedActive = root || group.shared.mode == FieldGroupMode::Local;
        for (auto& [platform, state] : group.platforms) {
            const auto local = ResolveFieldGroupLocal(group, platform);
            if (!root && local.mode != FieldGroupMode::Local) continue;
            sharedActive = true;
            if (state.localHistory) {
                auto value = *state.localHistory;
                edit(value);
                CopyFieldGroupFields(*state.localHistory, value, state.localFields);
            }
        }
        if (sharedActive && group.shared.localHistory) edit(*group.shared.localHistory);
    };
    for (auto* item : candidates) {
        ProjectItem* ancestor = item->parent();
        while (ancestor && ancestor->type == ProjectItem::Type::None)
            ancestor = ancestor->parent();
        const bool root = !ancestor || !PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(ancestor->type);
        auto after = item->fieldGroups;
        editActive(after.output, root, [&](OutputFieldGroup& output) {
            if (deleted.contains(output.outputBusRef)) output.outputBusRef = fallbackGuid;
        });
        editActive(after.send, root, [&](SendFieldGroup& send) {
            std::erase_if(send.sends, [&](const auto& row) { return deleted.contains(row.targetBusID); });
        });
        const auto clearSpatialReference = [&](auto& state) {
            if (state.localHistory && deleted.contains(state.localHistory->spatialAttenuationRef))
                state.localHistory->spatialAttenuationRef = {};
        };
        clearSpatialReference(after.spatialRating.shared);
        const auto clearConversionReference = [&](auto& state) {
            if (state.localHistory && deleted.contains(state.localHistory->settingsRef))
                state.localHistory->settingsRef = {};
        };
        clearConversionReference(after.conversion.shared);
        for (auto& [platform, state] : after.conversion.platforms)
            clearConversionReference(state);
        for (auto& [platform, state] : after.spatialRating.platforms)
            clearSpatialReference(state);
        VisitAuthoredEffectChains(after, [&](EffectChainLedger& ledger, FieldGroupScope) {
            auto effects = ledger.entries();
            std::erase_if(effects, [&](const auto& row) {
                return row.mode == EffectMode::Preset
                    && deleted.contains(toFieldGroupGuid(row.effectGuid));
            });
            ledger.replace(std::move(effects));
        });
        if (after != item->fieldGroups)
            result.push_back({item->guid(), item->fieldGroups, std::move(after)});
    }
    return result;
}

}

bool ProjectManager::deleteItemInternal(ProjectItem* parent, const std::shared_ptr<ProjectItem>& item, int* removedIndex,
                                        DeletedSubtreeRefLog* outLog)
{
    if (!parent || !item) return false;
    if (!PlayablePropertyAuthoringV1::validateContainerOccurrences(*parent))
        return false;

    auto it = std::find(parent->children().begin(), parent->children().end(), item);
    if (it == parent->children().end()) return false;

    if (auto* project = currentProject()) {
        std::vector<FieldGroupDefinitionSnapshot> candidates;
        for (const auto& change : fieldGroupReferenceRemovals(*project, item.get(), parent))
            candidates.push_back({change.definition, change.after});
        const auto validation = validateFieldGroupProject(*project, candidates);
        if (!validation.ok()) {
            emit errorOccurred(validation.diagnostics.front().message);
            return false;
        }
    }

    const auto* parentSelection = parent->comp<VSelection>();
    const auto previousSelections = parentSelection
        ? std::optional(parentSelection->selections) : std::nullopt;
    std::vector<SelectionEntry> removedOccurrences;
    if (parent->type == ProjectItem::Type::Container) {
        removedOccurrences =
            PlayablePropertyAuthoringV1::removeContainerChildOccurrences(
                *parent, item->guid());
    }

    if (removedIndex) {
        *removedIndex = static_cast<int>(std::distance(parent->children().begin(), it));
    }

    // Extension point ④: detach the bus subtree from the engine BusTree while
    // the items are still valid and parented. removeBus does not cascade to
    // child buses, so tear the whole subtree down post-order. Non-bus types are
    // removed from the runtime via the itemDeleted signal path instead.
    if (item->type == ProjectItem::Type::Bus) {
        std::function<void(ProjectItem*)> demat = [&](ProjectItem* node) {
            if (!node) return;
            for (auto& child : node->children()) demat(child.get());
            if (node->type == ProjectItem::Type::Bus)
                dematerializeRuntime(node);
        };
        demat(item.get());
    }

    ProjectData* project = currentProject();
    if (!project) return false;
    auto detached = project->registry().detach(item->guid());
    if (!detached) return false;
    parent->markDirty();
    project->registry().touch(parent->guid());

    {
        DeletedSubtreeRefLog log = cleanupReferencesToDeletedSubtree(detached.get(), project, parent);
        if (previousSelections)
            log.selections.push_back({parent->objectID, *previousSelections});
        log.containerChildOccurrences = std::move(removedOccurrences);
        if (outLog) *outLog = std::move(log);
    }

    return true;
}

DeletedSubtreeRefLog ProjectManager::cleanupIllegalPlaybackReferences(
    ProjectData* project, const QSet<QUuid>* affectedTargets)
{
    DeletedSubtreeRefLog log;
    if (!project) return log;
    auto& self = ProjectManager::instance();
    auto resolve = [project](const QUuid& guid) -> const ProjectItem* {
        return findItemByGuidInProject(project, guid);
    };
    auto clipTargetIllegal = [&](const ProjectItem* owner, const Clip& clip) {
        const ProjectItem* target = resolve(clip.targetGuid);
        return !target || target->parent() != owner
            || !ItemTypeCatalog::isTimelineClipTarget(target->type);
    };
    auto gridTargetIllegal = [](const ProjectItem& owner, const QUuid& target) {
        return !GridSemantics::isGridTargetCandidate(owner, target);
    };
    auto transitionEndpointIllegal = [&](const ProjectItem& owner,
                                         const std::optional<QUuid>& endpoint) {
        if (!endpoint) return false;
        const ProjectItem* candidate = resolve(*endpoint);
        return !candidate
            || !TransitionSemantics::isEndpointCandidate(owner, *candidate);
    };

    auto scrubOwner = [&](ProjectItem* owner) {
        if (!owner) return;
        bool touched = false;
        if (auto* timeline = owner->comp<VTrack>()) {
            std::vector<Clip> kept;
            kept.reserve(timeline->clips.items.size());
            for (size_t i = 0; i < timeline->clips.items.size(); ++i) {
                const Clip& clip = timeline->clips.items[i];
                if (clipTargetIllegal(owner, clip))
                    log.clips.push_back(
                        {owner->objectID, static_cast<int>(i), clip});
                else
                    kept.push_back(clip);
            }
            if (kept.size() != timeline->clips.items.size()) {
                timeline->clips.items = std::move(kept);
                owner->markDirty();
                touched = true;
                emit self.itemPropertyChanged(owner, QStringLiteral("clips"));
            }
        }
        if (auto* selection = owner->comp<VSelection>()) {
            SelectionData next = selection->selections;
            next.removeMembers([&](const auto& entry) { return gridTargetIllegal(*owner, entry.childGuid); });
            if (next != selection->selections) {
                log.selections.push_back({owner->objectID, selection->selections});
                selection->selections = std::move(next);
                owner->markDirty();
                touched = true;
                emit self.itemPropertyChanged(owner, QStringLiteral("selections"));
            }

            TransitionTableDef table = selection->transitions;
            std::erase_if(table.rules, [&](const TransitionRuleDef& rule) {
                return transitionEndpointIllegal(*owner, rule.source)
                    || transitionEndpointIllegal(*owner, rule.target);
            });
            if (table.rules.size() != selection->transitions.rules.size()) {
                log.transitions.push_back({owner->objectID, selection->transitions});
                selection->transitions = std::move(table);
                owner->markDirty();
                touched = true;
                emit self.itemPropertyChanged(owner, QStringLiteral("transitions"));
            }
        }
        if (touched)
            project->registry().touch(owner->guid());
    };

    if (affectedTargets) {
        std::vector<ProjectItem*> candidates;
        QSet<QUuid> seen;
        const auto& registry = project->registry();
        for (const QUuid& targetGuid : *affectedTargets) {
            for (const ObjectReference& ref : registry.referencesTo(targetGuid)) {
                if (ref.role != RefRole::ClipTarget && ref.role != RefRole::SelectionMember)
                    continue;
                if (seen.contains(ref.source)) continue;
                if (ProjectItem* owner = registry.item(ref.source)) {
                    seen.insert(ref.source);
                    candidates.push_back(owner);
                }
            }
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](const ProjectItem* a, const ProjectItem* b) { return a->guid() < b->guid(); });
        for (ProjectItem* owner : candidates)
            scrubOwner(owner);
    } else {
        const auto& registry = project->registry();
        std::vector<ProjectItem*> tracks = registry.itemsOfType(ProjectItem::Type::Track);
        std::vector<ProjectItem*> containers = registry.itemsOfType(ProjectItem::Type::Container);
        const auto byGuid = [](const ProjectItem* a, const ProjectItem* b) {
            return a->guid() < b->guid();
        };
        std::sort(tracks.begin(), tracks.end(), byGuid);
        std::sort(containers.begin(), containers.end(), byGuid);
        for (ProjectItem* owner : tracks)
            scrubOwner(owner);
        for (ProjectItem* owner : containers)
            scrubOwner(owner);
    }
    return log;
}

namespace {

QJsonObject folderComponentReferences(const ProjectItem& item)
{
    QJsonObject components;
    if (const auto* mix = item.comp<VMixNode>()) {
        QJsonObject platforms;
        for (const auto& [platform, effects] : mix->effectPlatforms)
            platforms.insert(ProjectPlatformSemantics::idString(platform), effects.toJson());
        components.insert(QStringLiteral("mixnode"), QJsonObject{
            {QStringLiteral("bindings"), mix->bindings.toJson()},
            {QStringLiteral("effects"), mix->effects.toJson()},
            {QStringLiteral("effectsPlatforms"), platforms}});
    }
    if (const auto* selection = item.comp<VSelection>())
        components.insert(QStringLiteral("selection"), QJsonObject{
            {QStringLiteral("selections"), selection->selections.toJson()},
            {QStringLiteral("transitions"), selection->transitions.toJson()}});
    return {{QStringLiteral("components"), components}};
}

void applyFolderComponentReferences(ProjectItem& item, const QJsonObject& state)
{
    const auto components = state.value(QStringLiteral("components")).toObject();
    QStringList changedProperties;
    if (auto* mix = item.comp<VMixNode>()) {
        const auto value = components.value(QStringLiteral("mixnode")).toObject();
        const auto bindings = value.value(QStringLiteral("bindings")).toArray();
        if (mix->bindings.toJson() != bindings) {
            mix->bindings = BindingLedger::fromJson(bindings);
            changedProperties.append(QStringLiteral("bindings"));
        }
        const auto effects = value.value(QStringLiteral("effects")).toArray();
        if (mix->effects.toJson() != effects) {
            mix->effects = EffectChainLedger::fromJson(effects);
            changedProperties.append(QStringLiteral("effects"));
        }
        std::map<ProjectPlatformId, EffectChainLedger> effectPlatforms;
        const auto platforms = value.value(QStringLiteral("effectsPlatforms")).toObject();
        for (auto it = platforms.begin(); it != platforms.end(); ++it)
            effectPlatforms.emplace(QUuid(it.key()), EffectChainLedger::fromJson(it.value().toArray()));
        if (mix->effectPlatforms != effectPlatforms) {
            mix->effectPlatforms = std::move(effectPlatforms);
            if (!changedProperties.contains(QStringLiteral("effects")))
                changedProperties.append(QStringLiteral("effects"));
        }
    }
    if (auto* selection = item.comp<VSelection>()) {
        const auto value = components.value(QStringLiteral("selection")).toObject();
        if (const auto selections = value.value(QStringLiteral("selections")).toObject();
            selection->selections.toJson() != selections) {
            if (const auto parsed = SelectionData::fromJson(selections)) {
                selection->selections = *parsed;
                changedProperties.append(QStringLiteral("selections"));
            }
        }
        if (const auto transitions = value.value(QStringLiteral("transitions")).toObject();
            selection->transitions.toJson() != transitions) {
            if (const auto parsed = TransitionTableDef::fromJson(transitions)) {
                selection->transitions = *parsed;
                changedProperties.append(QStringLiteral("transitions"));
            }
        }
    }
    if (changedProperties.isEmpty()) return;
    item.markDirty();
    for (const auto& property : changedProperties)
        emit ProjectManager::instance().itemPropertyChanged(&item, property);
}

QJsonObject folderProjectReferences()
{
    const auto* project = ProjectManager::instance().currentProject();
    QJsonObject defaults;
    if (project)
        for (auto it = project->defaultConversionRefs.cbegin(); it != project->defaultConversionRefs.cend(); ++it)
            defaults.insert(ProjectPlatformSemantics::idString(it.key()), it.value().toString(QUuid::WithoutBraces));
    QJsonArray targeting;
    for (const auto& target : ProjectManager::instance().getActionPackTargeting()) targeting.append(target.toJson());
    return {{QStringLiteral("actionPackTargeting"), targeting},
            {QStringLiteral("audio"), QJsonObject{{QStringLiteral("defaultConversions"), defaults}}}};
}

void applyFolderProjectReferences(const QJsonObject& state)
{
    std::vector<ActionPackTargeting> targeting;
    for (const auto& target : state.value(QStringLiteral("actionPackTargeting")).toArray())
        targeting.push_back(ActionPackTargeting::fromJson(target.toObject()));
    ProjectManager::instance().setActionPackTargetingInternal(std::move(targeting));
    if (auto* project = ProjectManager::instance().currentProject()) {
        const auto defaults = state.value(QStringLiteral("audio")).toObject()
            .value(QStringLiteral("defaultConversions")).toObject();
        QMap<ProjectPlatformId, QUuid> restored;
        for (auto it = defaults.begin(); it != defaults.end(); ++it) {
            const QUuid guid(it.value().toString());
            if (const auto platform = ProjectPlatformSemantics::parseId(it.key()); platform && !guid.isNull())
                restored.insert(*platform, guid);
        }
        const auto previous = project->defaultConversionRefs;
        project->defaultConversionRefs = restored;
        for (const auto& platform : project->platforms)
            if (previous.value(platform.id) != restored.value(platform.id))
                emit ProjectManager::instance().defaultConversionChanged(platform.id, restored.value(platform.id));
    }
}

}

DeletedSubtreeRefLog ProjectManager::cleanupReferencesToDeletedSubtree(
    ProjectItem* deletedRoot, ProjectData* project, const ProjectItem* fallbackParent)
{
    DeletedSubtreeRefLog log;
    if (!deletedRoot || !project) return log;

    auto& self = ProjectManager::instance();

    QHash<uint32_t, const ProjectItem*> deletedObjects;
    QSet<QUuid> deletedGuids;
    {
        std::function<void(ProjectItem*)> gather = [&](ProjectItem* pi) {
            if (!pi) return;
            deletedGuids.insert(pi->guid());
            if (pi->objectID != 0) deletedObjects.insert(pi->objectID, pi);
            for (auto& child : pi->children()) gather(child.get());
        };
        gather(deletedRoot);
    }

    struct ReferencerRoles
    {
        ProjectItem* item = nullptr;
        bool outputBus = false;
        bool actionSteps = false;
        bool folderComponent = false;
        bool busRoutes = false;
    };

    auto collectReferencers = [&]() {
        std::vector<ReferencerRoles> candidates;
        QHash<QUuid, size_t> indexByGuid;
        const auto& registry = project->registry();
        for (const QUuid& targetGuid : deletedGuids) {
            for (const ObjectReference& ref : registry.referencesTo(targetGuid)) {
                if (deletedGuids.contains(ref.source)) continue;
                size_t idx = 0;
                const auto existing = indexByGuid.constFind(ref.source);
                if (existing == indexByGuid.cend()) {
                    ProjectItem* owner = registry.item(ref.source);
                    if (!owner) continue;
                    idx = candidates.size();
                    indexByGuid.insert(ref.source, idx);
                    candidates.push_back(ReferencerRoles{owner});
                } else {
                    idx = existing.value();
                }
                ReferencerRoles& entry = candidates[idx];
                switch (ref.role) {
                case RefRole::Parent:
                case RefRole::Attenuation:
                case RefRole::Conversion:
                case RefRole::ClipTarget:
                    break;
                case RefRole::OutputBus:
                    entry.outputBus = true;
                    break;
                case RefRole::Send:
                case RefRole::Sidechain:
                    entry.busRoutes = true;
                    break;
                case RefRole::ActionTarget:
                case RefRole::ActionVariable:
                case RefRole::QuantizeReference:
                    entry.actionSteps = true;
                    break;
                case RefRole::Effect:
                case RefRole::BindingVariable:
                case RefRole::SelectionMember:
                case RefRole::MixingMember:
                case RefRole::Label:
                    entry.folderComponent = true;
                    break;
                }
            }
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](const ReferencerRoles& a, const ReferencerRoles& b) {
                      return a.item->guid() < b.item->guid();
                  });
        return candidates;
    };

    log.fieldGroups = fieldGroupReferenceRemovals(*project, deletedRoot, fallbackParent);
    if (!log.fieldGroups.empty()) {
        for (const auto& change : log.fieldGroups) {
            auto* item = project->registry().item(change.definition);
            if (!item) continue;
            item->fieldGroups = change.after;
            item->markDirty();
            project->registry().touch(item->guid());
        }
        refreshFieldGroupDerivedViews(*project);
        for (const auto& change : log.fieldGroups) {
            if (auto* item = project->registry().item(change.definition))
                emit self.itemPropertyChanged(item, QStringLiteral("fieldGroups"));
        }
    }

    if (deletedObjects.isEmpty())
        return log;

    const ProjectItem* effectiveParent = fallbackParent ? fallbackParent : deletedRoot->parent();
    const uint32_t fallbackBusID =
        effectiveParent ? effectiveParent->objectID : kMasterBusID;

    const std::vector<ReferencerRoles> referencers = collectReferencers();

    for (const ReferencerRoles& entry : referencers) {
        ProjectItem* pi = entry.item;
        if (!pi) continue;
        bool touched = false;

        if (entry.outputBus) {
            if (auto* mix = pi->comp<VMixNode>();
                mix && !PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(pi->type)
                && deletedObjects.contains(mix->outputBusId))
            {
                log.outputBusRefs.push_back({pi->objectID, mix->outputBusId});
                self.setItemOutputBusRefInternal(pi, fallbackBusID);
                touched = true;
            }
        }

        if (entry.actionSteps) {
            if (auto* action = pi->comp<VAction>();
                action && !deletedObjects.contains(pi->objectID)) {
                bool changed = false;
                for (size_t index = 0; index < action->steps.size(); ++index) {
                    auto& step = action->steps[index];
                    if (deletedObjects.contains(step.quantize.referenceObjectID)) {
                        log.actionTimingRefs.push_back(
                            {pi->objectID, index, step.quantize.referenceObjectID, step.quantize.referenceName});
                        step.quantize.referenceObjectID = 0;
                        step.quantize.referenceName.clear();
                        changed = true;
                    }
                    const ProjectItem* target = deletedObjects.value(step.targetObjectID, nullptr);
                    if (!target || !EditorUtils::canActionStepReferenceObject(
                            step.type, target->type, target->objectID, pi->objectID))
                        continue;
                    log.actionTargetRefs.push_back(
                        {pi->objectID, index, step.targetObjectID, step.targetName});
                    step.targetObjectID = 0;
                    step.targetName.clear();
                    changed = true;
                }
                if (changed) {
                    pi->markDirty();
                    touched = true;
                    emit self.itemPropertyChanged(pi, QStringLiteral("steps"));
                }
            }
        }

        if (entry.folderComponent) {
            if (pi->comp<VMixNode>())
                PropertyEditSession::cancelActiveFor(pi, QStringLiteral("effects"));
            const auto before = folderComponentReferences(*pi);
            const auto after = PhysicalFolderReferenceEdits::removeReferences(before, deletedGuids);
            if (before != after) {
                log.folderComponentRefs.push_back({pi->objectID, before, after});
                applyFolderComponentReferences(*pi, after);
                touched = true;
            }
        }

        if (entry.busRoutes && pi->type == ProjectItem::Type::Bus
            && !deletedObjects.contains(pi->objectID)
            && !PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(pi->type)) {
            if (const auto before = captureBusSendState(*pi)) {
                const auto keep = [&](std::vector<BusRoute> rows) {
                    std::erase_if(rows, [&](const BusRoute& row) { return deletedObjects.contains(row.targetBusID); });
                    return rows;
                };
                const BusSendState after{pi->guid(), keep(before->sends), keep(before->sidechains)};
                if (after != *before && restoreBusSendState(*pi, after)) {
                    log.sends.push_back({pi->objectID, before->sends, before->sidechains, after.sends, after.sidechains});
                    pi->markDirty();
                    touched = true;
                    AudioEngine::instance().runtimeSyncCoordinator().markCurrentWorldMutation();
                    emit self.busChanged(pi->objectID, QStringLiteral("send"));
                }
            }
        }

        if (touched)
            project->registry().touch(pi->guid());
    }

    {
        const auto before = folderProjectReferences();
        auto after = PhysicalFolderReferenceEdits::removeReferences(before, deletedGuids);
        QJsonArray targeting;
        for (const auto& value : after.value(QStringLiteral("actionPackTargeting")).toArray()) {
            const auto entry = ActionPackTargeting::fromJson(value.toObject());
            const bool removed = std::any_of(deletedObjects.cbegin(), deletedObjects.cend(),
                [&](const auto* item) { return item->runtimeId() == entry.stableId; });
            if (!removed) targeting.append(value);
        }
        after.insert(QStringLiteral("actionPackTargeting"), targeting);
        if (before != after) {
            log.folderProjectReferencesBefore = before;
            log.folderProjectReferencesAfter = after;
            applyFolderProjectReferences(after);
        }
    }

    DeletedSubtreeRefLog playback = cleanupIllegalPlaybackReferences(project, &deletedGuids);
    log.clips = std::move(playback.clips);
    log.selections.insert(log.selections.end(), playback.selections.begin(), playback.selections.end());
    log.transitions = std::move(playback.transitions);

    return log;
}

void ProjectManager::restoreReferencesFromLog(const DeletedSubtreeRefLog& log,
                                              ProjectData* project)
{
    if (!project) return;
    auto& self = ProjectManager::instance();

    auto findById = [project](uint32_t objectID) -> ProjectItem* {
        if (objectID == 0) return nullptr;
        return project->registry().item(project->registry().guidForObjectId(objectID));
    };

    if (!log.folderProjectReferencesBefore.isEmpty()) {
        auto current = folderProjectReferences();
        if (PhysicalFolderReferenceEdits::mergeReferences(current,
                log.folderProjectReferencesAfter, log.folderProjectReferencesBefore))
            applyFolderProjectReferences(current);
    }
    for (const auto& ref : log.folderComponentRefs) {
        auto* item = findById(ref.ownerObjectID);
        if (!item) continue;
        PropertyEditSession::cancelActiveFor(item, QStringLiteral("effects"));
        auto current = folderComponentReferences(*item);
        if (PhysicalFolderReferenceEdits::mergeReferences(current, ref.after, ref.before)) {
            applyFolderComponentReferences(*item, current);
            project->registry().touch(item->guid());
        }
    }

    if (!log.fieldGroups.empty()) {
        std::vector<FieldGroupDefinitionSnapshot> groups;
        bool matching = true;
        for (const auto& ref : log.fieldGroups) {
            const auto* item = project->registry().item(ref.definition);
            matching = matching && item != nullptr && item->fieldGroups == ref.after;
            groups.push_back({ref.definition, ref.before});
        }
        if (matching && validateFieldGroupProject(*project, groups).ok()) {
            for (const auto& ref : log.fieldGroups) {
                auto* item = project->registry().item(ref.definition);
                if (!item) continue;
                item->fieldGroups = ref.before;
                item->markDirty();
                project->registry().touch(item->guid());
            }
            refreshFieldGroupDerivedViews(*project);
            for (const auto& ref : log.fieldGroups) {
                if (auto* item = project->registry().item(ref.definition))
                    emit self.itemPropertyChanged(item, QStringLiteral("fieldGroups"));
            }
        }
    }

    for (const auto& ref : log.outputBusRefs) {
        if (ProjectItem* item = findById(ref.itemObjectID)) {
            self.setItemOutputBusRefInternal(item, ref.oldBusID);
            project->registry().touch(item->guid());
        }
    }

    for (const auto& ref : log.sends) {
        auto* owner = findById(ref.ownerObjectID);
        const auto current = owner ? captureBusSendState(*owner) : std::nullopt;
        if (!current || current->sends != ref.sendsAfter || current->sidechains != ref.sidechainsAfter
            || !restoreBusSendState(*owner, {owner->guid(), ref.sendsBefore, ref.sidechainsBefore})) continue;
        owner->markDirty();
        project->registry().touch(owner->guid());
        self.applyBusRuntimeState(owner);
        emit self.busChanged(owner->objectID, QStringLiteral("send"));
    }

    for (const auto& ref : log.selections) {
        auto* owner = findById(ref.ownerObjectID);
        auto* selection = owner ? owner->comp<VSelection>() : nullptr;
        if (!selection) continue;
        selection->selections = ref.selections;
        owner->markDirty();
        project->registry().touch(owner->guid());
        emit self.itemPropertyChanged(owner, QStringLiteral("selections"));
    }

    QSet<uint32_t> changedActionIDs;
    for (const auto& ref : log.actionTimingRefs) {
        ProjectItem* owner = findById(ref.ownerObjectID);
        auto* action = owner ? owner->comp<VAction>() : nullptr;
        if (!action || ref.stepIndex >= action->steps.size()) continue;
        auto& quantize = action->steps[ref.stepIndex].quantize;
        if (quantize.referenceObjectID != 0 || !quantize.referenceName.isEmpty()) continue;
        quantize.referenceObjectID = ref.targetObjectID;
        quantize.referenceName = ref.targetName;
        changedActionIDs.insert(ref.ownerObjectID);
    }
    for (const auto& ref : log.actionTargetRefs) {
        ProjectItem* owner = findById(ref.ownerObjectID);
        auto* action = owner ? owner->comp<VAction>() : nullptr;
        if (!action || ref.stepIndex >= action->steps.size()) continue;
        auto& step = action->steps[ref.stepIndex];
        if (step.targetObjectID != 0 || !step.targetName.isEmpty()) continue;
        step.targetObjectID = ref.targetObjectID;
        step.targetName = ref.targetName;
        changedActionIDs.insert(ref.ownerObjectID);
    }
    for (uint32_t objectID : changedActionIDs) {
        if (ProjectItem* owner = findById(objectID)) {
            owner->markDirty();
            project->registry().touch(owner->guid());
            emit self.itemPropertyChanged(owner, QStringLiteral("steps"));
        }
    }

    QSet<uint32_t> changedTrackIDs;
    for (const auto& ref : log.clips) {
        ProjectItem* owner = findById(ref.ownerObjectID);
        auto* timeline = owner ? owner->comp<VTrack>() : nullptr;
        if (!timeline) continue;
        const int index = std::clamp(
            ref.originalIndex, 0, static_cast<int>(timeline->clips.items.size()));
        timeline->clips.items.insert(timeline->clips.items.begin() + index, ref.clip);
        changedTrackIDs.insert(ref.ownerObjectID);
    }
    for (uint32_t objectID : changedTrackIDs) {
        if (ProjectItem* owner = findById(objectID)) {
            owner->markDirty();
            project->registry().touch(owner->guid());
            emit self.itemPropertyChanged(owner, QStringLiteral("clips"));
        }
    }

    for (const auto& ref : log.transitions) {
        ProjectItem* owner = findById(ref.ownerObjectID);
        auto* selection = owner ? owner->comp<VSelection>() : nullptr;
        if (!selection) continue;
        selection->transitions = ref.table;
        owner->markDirty();
        project->registry().touch(owner->guid());
        emit self.itemPropertyChanged(owner, QStringLiteral("transitions"));
    }
}

const ProjectFileBinding* ProjectManager::findRootBinding(ProjectData* project, const ProjectItem* item)
{
    if (!project || !item) return nullptr;
    return findFileBindingByRootGuid(*project, item->guid().toString(QUuid::WithoutBraces));
}

bool ProjectManager::detachRootBinding(ProjectData* project, const ProjectItem* item, RootBindingSlot* out)
{
    if (!project || !item || !out) return false;
    const ProjectFileBinding* binding = findRootBinding(project, item);
    if (!binding) return false;
    const auto idx = project->registry().rootBindingIndex(item->guid());
    out->binding = *binding;
    out->index = idx ? static_cast<int>(*idx) : -1;
    return project->registry().detach(item->guid()) != nullptr;
}

bool ProjectManager::attachRootBinding(ProjectData* project, const RootBindingSlot& slot)
{
    if (!project || !slot.valid()) return false;
    const auto* facts = ItemTypeCatalog::bucketFactsForFolder(slot.binding.parentFolder);
    if (!facts) return false;
    const auto& root = *slot.binding.rootItem;
    if (root.type == ProjectItem::Type::Action || root.type == ProjectItem::Type::Variable) {
        if (!NameValidator::validateItemName(root.name(), root.type)
            || !project->findItemsBySelector(root.name(), root.type).empty())
            return false;
    }
    ProjectItem* item = slot.binding.rootItem.get();
    const ParentRef oldParentRef = item->parentRef;
    if (!project->registry().attachRoot(
            slot.binding.rootItem, facts->bucket, project->objectFolder(item), slot.index))
        return false;
    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type)) {
        item->parentRef = ParentRef{};
        if (!validateFieldGroupProject(*project).ok()
            || !refreshFieldGroupDerivedViews(*project)) {
            auto detached = project->registry().detach(item->guid());
            Q_ASSERT(detached != nullptr);
            item->parentRef = oldParentRef;
            return false;
        }
    }
    item->markDirty();
    return true;
}

ProjectFolderBinding* ProjectManager::findRootFolderBinding(ProjectData* project, const PhysicalFolder* folder)
{
    if (!project || !folder) return nullptr;
    for (auto& binding : project->folders) {
        if (binding.rootFolder.get() == folder) return &binding;
    }
    return nullptr;
}

bool ProjectManager::detachRootFolderBinding(ProjectData* project, const PhysicalFolder* folder, RootFolderSlot* out)
{
    if (!project || !folder || !out) return false;
    for (size_t i = 0; i < project->folders.size(); ++i) {
        if (project->folders[i].rootFolder.get() == folder) {
            out->binding = project->folders[i];
            out->index = static_cast<int>(i);
            project->folders.erase(project->folders.begin() + i);
            return true;
        }
    }
    return false;
}

bool ProjectManager::attachRootFolderBinding(ProjectData* project, const RootFolderSlot& slot)
{
    if (!project || !slot.valid()) return false;
    const int insertAt = std::min(slot.index, static_cast<int>(project->folders.size()));
    if (insertAt < 0) {
        project->folders.push_back(slot.binding);
    } else {
        project->folders.insert(project->folders.begin() + insertAt, slot.binding);
    }
    slot.binding.rootFolder->parent = nullptr;
    return true;
}

bool ProjectManager::moveItemInternal(
    ProjectItem* item,
    ProjectItem* newParent,
    int insertIndex,
    const std::optional<SelectionEntry>& restoredDestination,
    std::optional<SelectionEntry>* removedSource,
    std::optional<SelectionEntry>* installedDestination,
    std::vector<SelectionEntry>* removedSources,
    bool restoreEmptySourceOccurrences,
    DeletedSubtreeRefLog* outLog,
    bool createDefaultClip)
{
    if (!item || !newParent) return false;
    if (item->parent() == newParent) return true;

    QString reason;
    if (!validateMoveConstraints(item, newParent, &reason)) {
        emit errorOccurred(reason);
        return false;
    }

    ProjectItem* oldParent = item->parent();
    if (!oldParent) return false;
    if (newParent->type != ProjectItem::Type::Container
        && restoredDestination)
        return false;
    if (!PlayablePropertyAuthoringV1::validateContainerOccurrences(*oldParent)
        || !PlayablePropertyAuthoringV1::validateContainerOccurrences(*newParent))
        return false;

    auto it = std::find_if(oldParent->children().begin(), oldParent->children().end(),
                           [item](const std::shared_ptr<ProjectItem>& ptr) { return ptr.get() == item; });
    if (it == oldParent->children().end()) return false;

    std::shared_ptr<ProjectItem> itemRef = *it;
    const auto originalIndex = std::distance(oldParent->children().begin(), it);
    const ParentRef oldParentRef = item->parentRef;
    const auto* oldSelection = oldParent->comp<VSelection>();
    const auto* newSelection = newParent->comp<VSelection>();
    const auto oldSelections = oldSelection ? std::optional(oldSelection->selections) : std::nullopt;
    const auto newSelections = newSelection ? std::optional(newSelection->selections) : std::nullopt;
    std::vector<SelectionEntry> removedRows;
    std::optional<SelectionEntry> installed;
    if (oldParent->type == ProjectItem::Type::Container) {
        removedRows =
            PlayablePropertyAuthoringV1::removeContainerChildOccurrences(
                *oldParent, item->guid());
    }

    // Extension point ④: buses commit the reparent to the engine BusTree
    // first — a runtime refusal aborts the move with the model untouched.
    if (item->type == ProjectItem::Type::Bus) {
        if (!reparentRuntime(item, busRuntimeHandle(newParent))) {
            if (oldSelections) oldParent->comp<VSelection>()->selections = *oldSelections;
            if (newSelections) newParent->comp<VSelection>()->selections = *newSelections;
            return false;
        }
    }

    const bool hasFieldGroups =
        PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type);
    if (hasFieldGroups) {
        itemRef->parentRef = ParentRef{};
        if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(newParent->type)) {
            itemRef->parentRef.kind = ParentRef::Kind::Item;
            itemRef->parentRef.guid = newParent->guid();
            itemRef->parentRef.documentId = newParent->guid();
        }
    }
    const int childCount = static_cast<int>(newParent->children().size());
    const int installedIndex = insertIndex >= 0 && insertIndex <= childCount
        ? insertIndex : childCount;
    if (!m_currentProject
        || !m_currentProject->registry().move(item->guid(), newParent->guid(), installedIndex)) {
        itemRef->parentRef = oldParentRef;
        if (oldSelections) oldParent->comp<VSelection>()->selections = *oldSelections;
        if (newSelections) newParent->comp<VSelection>()->selections = *newSelections;
        return false;
    }
    const auto rollback = [&] {
        itemRef->parentRef = oldParentRef;
        const bool movedBack = m_currentProject->registry().move(
            item->guid(), oldParent->guid(), static_cast<int>(originalIndex));
        Q_ASSERT(movedBack);
        if (oldSelections) oldParent->comp<VSelection>()->selections = *oldSelections;
        if (newSelections) newParent->comp<VSelection>()->selections = *newSelections;
        m_currentProject->registry().touch({item->guid(), oldParent->guid(), newParent->guid()});
    };
    if (newParent->type == ProjectItem::Type::Container
        && (!restoreEmptySourceOccurrences || restoredDestination)) {
        SelectionEntry row;
        if (!PlayablePropertyAuthoringV1::addContainerChildOccurrence(
            *newParent, item->guid(), restoredDestination, &row)) {
            rollback();
            return false;
        }
        installed = std::move(row);
    }

    if (!PlayablePropertyAuthoringV1::validateContainerOccurrences(*oldParent)
        || !PlayablePropertyAuthoringV1::validateContainerOccurrences(*newParent)
        || (hasFieldGroups && (!m_currentProject
            || !validateFieldGroupProject(*m_currentProject).ok()
            || !refreshFieldGroupDerivedViews(*m_currentProject)))) {
        rollback();
        return false;
    }
    if (createDefaultClip && !ensureTrackChildClip(newParent, item)) {
        rollback();
        return false;
    }

    oldParent->markDirty();
    newParent->markDirty();
    itemRef->markDirty();
    if (m_currentProject)
        m_currentProject->registry().touch({itemRef->guid(), oldParent->guid(), newParent->guid()});
    if (removedSource) removedSource->reset();
    if (installedDestination) installedDestination->reset();
    if (removedSources) removedSources->clear();
    if (removedSource && !removedRows.empty())
        *removedSource = removedRows.front();
    if (removedSources) *removedSources = std::move(removedRows);
    if (installedDestination) *installedDestination = std::move(installed);
    auto playbackLog = cleanupIllegalPlaybackReferences(currentProject());
    if (outLog && oldSelections)
        playbackLog.selections.push_back({oldParent->objectID, *oldSelections});
    if (outLog) *outLog = std::move(playbackLog);
    return true;
}

bool ProjectManager::mutateItemInternal(ProjectItem* item, const std::function<void(ProjectItem*)>& mutator,
                                        const QString& propertyName)
{
    if (!item || !mutator) return false;

    mutator(item);

    item->markDirty();
    if (!propertyName.isEmpty()) {
        emit itemPropertyChanged(item, propertyName);
    }
    return true;
}

namespace {

const PropertyDescriptor* findDescriptorByName(const PropertySchema& schema, const QString& name)
{
    for (const auto& d : schema) {
        if (d.field == name) return &d;
        for (const auto& alias : d.aliases)
            if (alias == name) return &d;
    }
    return nullptr;
}

QString canonicalAudioProperty(const QString& propertyName)
{
    static const QHash<QString, QString> kAliases = {
        {QStringLiteral("loop_count"),        QStringLiteral("loopCount")},
        {QStringLiteral("outputBus"),         QStringLiteral("outputBusId")},
        {QStringLiteral("output_bus"),        QStringLiteral("outputBusId")},
    };
    return kAliases.value(propertyName, propertyName);
}

}

bool ProjectManager::restoreFieldGroupsInternal(
    ProjectItem* item, const DefinitionFieldGroups& replacement,
    const std::optional<DefinitionFieldGroups>& expectedBefore,
    const QObject* originator)
{
    if (!item || !m_currentProject) return false;
    const auto source = harken::studio::bridge::canonicalRuntimeProjectSourceIndex(*m_currentProject);
    const auto found = source->byQtGuid.find(item->guid());
    if (found == source->byQtGuid.end() || found->second != item) return false;
    const auto prepared = prepareFieldGroupRestore(*m_currentProject, item->guid(),
                                                     replacement, expectedBefore);
    if (!prepared.ok()) return false;
    if (!prepared.changed) return true;
    const auto& validated = *prepared.after;
    item->fieldGroups.mediaLoading = validated.mediaLoading;
    const bool mediaLoadingOnly = item->fieldGroups == validated;
    if (!mediaLoadingOnly) {
        item->fieldGroups = validated;
        if (!refreshFieldGroupDerivedViews(*m_currentProject)) {
            item->fieldGroups = *prepared.before;
            return false;
        }
    }
    item->markDirty();
    emit itemPropertyChanged(item, mediaLoadingOnly ? QStringLiteral("mediaLoading") : QStringLiteral("fieldGroups"),
                            originator);
    return true;
}

bool ProjectManager::writeAudioPropertySilent(ProjectItem* item, const QString& propertyName, const QVariant& value)
{
    if (!item) return false;
    const QString canonical = canonicalAudioProperty(propertyName);
    if (canonical == QLatin1String("scheduleOffsetSec")) {
        auto* sound = item->comp<VSound>();
        bool valid = false;
        const double offset = value.toDouble(&valid);
        if (!sound || !valid || !std::isfinite(offset) || offset < 0.0) return false;
        sound->scheduleOffsetSec = offset;
        return true;
    }
    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type)) {
        const auto* field = PlayablePropertyAuthoringV1::fieldByName(canonical);
        if ((field && FieldGroupForProperty(static_cast<harkenplayableproperties::PlayablePropertyIdV1>(field->id)))
            || canonical.compare(QStringLiteral("outputBusId"), Qt::CaseInsensitive) == 0)
            return false;
    }
    if (const PropertyDescriptor* m = findDescriptorByName(VMixNode::schema(), canonical)) {
        if (!m->set) return false;
        auto* mix = item->compOrCreate<VMixNode>();
        mix->setHostItem(item);
        return m->set(mix, m->coerce ? m->coerce(value) : value);
    }
    if (const PropertyDescriptor* d = findDescriptorByName(VAudio::schema(), canonical)) {
        if (!d->set) return false;
        if (!ItemTypeCatalog::isContentObject(item->type)) return false;
        return d->set(item->compOrCreate<VAudio>(), d->coerce ? d->coerce(value) : value);
    }
    const PropertyDescriptor* s = findDescriptorByName(VSpatial::schema(), canonical);
    if (!s || !s->set) return false;
    if (!ItemTypeCatalog::hasSpatialCapability(item->type)) return false;
    auto* spatial = item->comp<VSpatial>();
    if (!spatial) return false;
    return s->set(spatial, s->coerce ? s->coerce(value) : value);
}

uint32_t ProjectManager::resolveEffectiveOutputBusId(const ProjectItem* item)
{
    return ReferenceSlotResolution::resolveEffectiveOutputBusId(item);
}

namespace {

FieldGroupEffectiveSnapshot currentFieldGroupSnapshot(const ProjectData* project)
{
    if (!project) return {};
    return buildFieldGroupEffectiveSnapshot(
        *project,
        toFieldGroupScope(currentWorldPlatformScope(PlatformContextService::instance().context())));
}

uint32_t outputBusIdFromSnapshot(
    const ProjectItem* item, const FieldGroupEffectiveSnapshot& snapshot)
{
    if (!item || !snapshot.ok()) return 0;
    const auto guid = toFieldGroupGuid(item->guid());
    const auto owner = snapshot.objects.find(guid);
    const auto effective = snapshot.definitions.find(guid);
    if (owner == snapshot.objects.end() || owner->second != item
        || effective == snapshot.definitions.end())
        return 0;
    return snapshot.objects.at(effective->second.output.outputBusRef)->objectID;
}

}

float ProjectManager::aggregatePitchForItem(const ProjectItem* item) const
{
    return aggregatePitchForItem(item, findBusItem(resolveEffectiveOutputBusId(item)));
}

float ProjectManager::aggregatePitchForItem(
    const ProjectItem* item, const ProjectItem* outputBus) const
{
    float accum = 0.0f;
    for (const ProjectItem* p = item; p; p = p->parent()) {
        if (const auto* m = p->comp<VMixNode>())
            accum += m->pitch;
    }
    const ProjectItem* bus = outputBus;
    while (bus && bus->comp<VBus>()) {
        if (const auto* m = bus->comp<VMixNode>())
            accum += m->pitch;
        bus = bus->parent();
    }
    return accum;
}

void ProjectManager::pushItemPitchLive(ProjectItem* item)
{
    if (!item || item->type != ProjectItem::Type::Sound) return;
    AudioEngine::instance().setVoicePitchByName(item->name(), aggregatePitchForItem(item));
}

void ProjectManager::pushItemPitchLive(
    ProjectItem* item, const FieldGroupEffectiveSnapshot& snapshot)
{
    if (!item || item->type != ProjectItem::Type::Sound) return;
    AudioEngine::instance().setVoicePitchByName(
        item->name(), aggregatePitchForItem(item, findBusItem(outputBusIdFromSnapshot(item, snapshot))));
}

void ProjectManager::propagateItemPitchLive(ProjectItem* item)
{
    if (!item) return;
    const auto snapshot = currentFieldGroupSnapshot(m_currentProject.get());
    const auto visit = [&](ProjectItem* node, const auto& self) -> void {
        pushItemPitchLive(node, snapshot);
        for (const auto& child : node->children())
            self(child.get(), self);
    };
    visit(item, visit);
}

float ProjectManager::aggregateVolumeDbForItem(const ProjectItem* item) const
{
    float accum = 0.0f;
    for (const ProjectItem* p = item; p; p = p->parent()) {
        if (p->type == ProjectItem::Type::Bus) break;
        if (const auto* m = p->comp<VMixNode>())
            accum += m->volume;
    }
    return accum;
}

float ProjectManager::effectiveOutputVolumeDbForItem(const ProjectItem* item) const
{
    if (!item)
        return 0.0f;
    if (item->type == ProjectItem::Type::Bus) {
        const auto* mix = item->comp<VMixNode>();
        return mix ? mix->outputBusVolume : 0.0f;
    }
    if (!m_currentProject)
        return 0.0f;
    return effectiveOutputVolumeDbForItem(item, currentFieldGroupSnapshot(m_currentProject.get()));
}

float ProjectManager::effectiveOutputVolumeDbForItem(
    const ProjectItem* item, const FieldGroupEffectiveSnapshot& snapshot) const
{
    const auto guid = toFieldGroupGuid(item->guid());
    const auto owner = snapshot.objects.find(guid);
    const auto effective = snapshot.definitions.find(guid);
    if (!snapshot.ok() || owner == snapshot.objects.end() || owner->second != item
        || effective == snapshot.definitions.end())
        return 0.0f;
    return effective->second.output.outputBusVolume;
}

float ProjectManager::effectiveBusVolumeDb(const ProjectItem* busItem) const
{
    const auto* mix = busItem ? busItem->comp<VMixNode>() : nullptr;
    return mix ? mix->volume : 0.0f;
}

void ProjectManager::pushItemVolumeLive(ProjectItem* item)
{
    if (!item) return;
    if (item->type != ProjectItem::Type::Sound &&
        item->type != ProjectItem::Type::Layer) return;
    pushItemVolumeLive(item, currentFieldGroupSnapshot(m_currentProject.get()));
}

void ProjectManager::pushItemVolumeLive(
    ProjectItem* item, const FieldGroupEffectiveSnapshot& snapshot)
{
    if (!item || (item->type != ProjectItem::Type::Sound
        && item->type != ProjectItem::Type::Layer)) return;
    AudioEngine::instance().setVoiceVolumeByName(item->name(), aggregateVolumeDbForItem(item));
    AudioEngine::instance().setVoiceOutputVolumeByName(
        item->name(), effectiveOutputVolumeDbForItem(item, snapshot));
}

void ProjectManager::propagateItemVolumeLive(ProjectItem* item)
{
    if (!item || item->type == ProjectItem::Type::Bus) return;
    const auto snapshot = currentFieldGroupSnapshot(m_currentProject.get());
    const auto visit = [&](ProjectItem* node, const auto& self) -> void {
        if (!node || node->type == ProjectItem::Type::Bus) return;
        pushItemVolumeLive(node, snapshot);
        for (const auto& child : node->children())
            self(child.get(), self);
    };
    visit(item, visit);
}

std::vector<Send> ProjectManager::aggregateVoiceSendsForItem(const ProjectItem* item) const
{
    if (!item || !m_currentProject)
        return {};
    return aggregateVoiceSendsForItem(item, currentFieldGroupSnapshot(m_currentProject.get()));
}

std::vector<Send> ProjectManager::aggregateVoiceSendsForItem(
    const ProjectItem* item, const FieldGroupEffectiveSnapshot& snapshot) const
{
    std::vector<Send> out;
    const auto guid = toFieldGroupGuid(item->guid());
    const auto owner = snapshot.objects.find(guid);
    const auto effective = snapshot.definitions.find(guid);
    if (!snapshot.ok() || owner == snapshot.objects.end() || owner->second != item
        || effective == snapshot.definitions.end())
        return out;
    for (const auto& send : effective->second.send.sends)
        out.push_back({snapshot.objects.at(send.targetBusID)->objectID,
                       VMixNode::dbToLinear(send.sendLevel), SendType::Send, false});
    for (const auto& sidechain : effective->second.sidechain.sidechains)
        out.push_back({snapshot.objects.at(sidechain.targetBusID)->objectID,
                       VMixNode::dbToLinear(sidechain.sendLevel), SendType::Sidechain, sidechain.duckTarget});
    return out;
}

void ProjectManager::pushItemSendsLive(ProjectItem* item)
{
    if (!item || item->type != ProjectItem::Type::Sound) return;
    pushItemSendsLive(item, currentFieldGroupSnapshot(m_currentProject.get()));
}

void ProjectManager::pushItemSendsLive(
    ProjectItem* item, const FieldGroupEffectiveSnapshot& snapshot)
{
    if (!item || item->type != ProjectItem::Type::Sound) return;
    std::vector<std::pair<harken::studio::types::ObjectId, float>> runtimeSends;
    for (const Send& s : aggregateVoiceSendsForItem(item, snapshot)) {
        if (s.type != SendType::Send) continue;
        if (!findVBus(s.targetBusID)) continue;
        runtimeSends.emplace_back(busRuntimeHandleForId(s.targetBusID),
                                  VMixNode::linearToDb(s.sendLevel));
    }
    AudioEngine::instance().setVoiceSendsByName(item->name(), runtimeSends);
}

void ProjectManager::propagateItemSendsLive(ProjectItem* item)
{
    if (!item || item->type == ProjectItem::Type::Bus) return;
    const auto snapshot = currentFieldGroupSnapshot(m_currentProject.get());
    const auto visit = [&](ProjectItem* node, const auto& self) -> void {
        if (!node || node->type == ProjectItem::Type::Bus) return;
        if (node->type == ProjectItem::Type::Sound) {
            pushItemSendsLive(node, snapshot);
            return;
        }
        for (const auto& child : node->children())
            self(child.get(), self);
    };
    visit(item, visit);
}

float ProjectManager::runtimeSpatMixForValue(float spatializationMix)
{
    return qBound(0.0f, spatializationMix, 1.0f);
}

void ProjectManager::pushItemSpatMixLive(ProjectItem* item)
{
    if (!item || item->type != ProjectItem::Type::Sound) return;
    const auto* sp = item->comp<VSpatial>();
    AudioEngine::instance().setVoiceSpatMixByName(
        item->name(), runtimeSpatMixForValue(sp ? sp->spatializationMix : 1.0f));
}

void ProjectManager::propagateItemSpatMixLive(ProjectItem* item)
{
    if (!item || item->type == ProjectItem::Type::Bus) return;
    pushItemSpatMixLive(item);
    for (auto& child : item->children())
        propagateItemSpatMixLive(child.get());
}

float ProjectManager::runtimeDistanceScaleForValue(float distanceScaling)
{
    return qBound(0.01f, distanceScaling, 100.0f);
}

void ProjectManager::pushItemDistanceScaleLive(ProjectItem* item)
{
    if (!item || item->type != ProjectItem::Type::Sound || !m_currentProject) return;
    pushItemDistanceScaleLive(item, currentFieldGroupSnapshot(m_currentProject.get()));
}

void ProjectManager::pushItemDistanceScaleLive(
    ProjectItem* item, const FieldGroupEffectiveSnapshot& snapshot)
{
    if (!item || item->type != ProjectItem::Type::Sound) return;
    const auto effective = snapshot.definitions.find(toFieldGroupGuid(item->guid()));
    if (!snapshot.ok() || effective == snapshot.definitions.end())
        return;
    AudioEngine::instance().setVoiceDistanceScaleByName(
        item->name(),
        runtimeDistanceScaleForValue(
            effective->second.spatialRating.spatialAttenuationDistanceScaling));
}

void ProjectManager::propagateItemDistanceScaleLive(ProjectItem* item)
{
    if (!item || item->type == ProjectItem::Type::Bus || !m_currentProject) return;
    const auto snapshot = currentFieldGroupSnapshot(m_currentProject.get());
    const auto visit = [&](ProjectItem* node, const auto& self) -> void {
        if (!node || node->type == ProjectItem::Type::Bus) return;
        pushItemDistanceScaleLive(node, snapshot);
        for (const auto& child : node->children())
            self(child.get(), self);
    };
    visit(item, visit);
}

void ProjectManager::pushAudioPropertyLive(ProjectItem* item, const QString& propertyName)
{
    if (!item) return;

    const QString canonical = canonicalAudioProperty(propertyName);
    if (canonical == QStringLiteral("pitch")) {
        pushItemPitchLive(item);
        return;
    }
    if (canonical == QStringLiteral("spatializationMix")) {
        return;
    }
    if (canonical == QStringLiteral("attenuationDistanceScaling")) {
        propagateItemDistanceScaleLive(item);
        return;
    }
    if (canonical == QStringLiteral("volume") ||
        canonical == QStringLiteral("outputBusVolume"))
    {
        propagateItemVolumeLive(item);
    }
}

bool ProjectManager::applyItemPropertyLive(ProjectItem* item, const QString& propertyName, const QVariant& value)
{
    if (!writeAudioPropertySilent(item, propertyName, value)) return false;
    pushAudioPropertyLive(item, propertyName);
    return true;
}

bool ProjectManager::setAudioPropertyInternal(ProjectItem* item, const QString& propertyName, const QVariant& value,
                                              const QObject* originator)
{
    if (!writeAudioPropertySilent(item, propertyName, value)) return false;
    item->markDirty();
    emit itemPropertyChanged(item, propertyName, originator);
    return true;
}

bool ProjectManager::setItemVolumeInternal(ProjectItem* item, float volume, const QObject* originator)
{
    return setAudioPropertyInternal(item, QStringLiteral("volume"), volume, originator);
}

bool ProjectManager::setItemPitchInternal(ProjectItem* item, float pitch, const QObject* originator)
{
    return setAudioPropertyInternal(item, QStringLiteral("pitch"), pitch, originator);
}

bool ProjectManager::setItemLoopCountInternal(ProjectItem* item, uint32_t loopCount, const QObject* originator)
{
    return setAudioPropertyInternal(
        item, QStringLiteral("loopCount"),
        QVariant::fromValue(static_cast<qulonglong>(loopCount)), originator);
}

bool ProjectManager::setItemOutputBusRefInternal(ProjectItem* item, uint32_t busID, const QObject* originator)
{
    return setAudioPropertyInternal(item, QStringLiteral("outputBus"), busID, originator);
}

bool ProjectManager::reorderItemChildrenInternal(
    ProjectItem* parent,
    const std::vector<std::shared_ptr<ProjectItem>>& orderedChildren)
{
    if (!parent) return false;
    if (!PlayablePropertyAuthoringV1::validateContainerOccurrences(*parent))
        return false;
    if (!m_currentProject || !m_currentProject->registry().reorderChildren(parent->guid(), orderedChildren))
        return false;
    parent->markDirty();
    emit itemPropertyChanged(parent, QStringLiteral("childOrder"));
    return true;
}

ProjectItem* ProjectManager::getMasterBusItem() const
{
    if (!m_currentProject) return nullptr;
    if (m_currentProject->busses().empty()) return nullptr;
    return m_currentProject->busses()[0].rootItem.get();
}

ProjectItem* ProjectManager::findBusItem(const QUuid& guid) const
{
    if (!m_currentProject || guid.isNull()) return nullptr;
    ProjectItem* item = m_currentProject->registry().item(guid);
    return (item && item->type == ProjectItem::Type::Bus) ? item : nullptr;
}

ProjectItem* ProjectManager::findBusItem(uint32_t objectID) const
{
    if (!m_currentProject) return nullptr;
    if (objectID == kMasterBusID) return getMasterBusItem();
    const auto& registry = m_currentProject->registry();
    ProjectItem* bus = registry.item(registry.guidForObjectId(objectID));
    return (bus && bus->type == ProjectItem::Type::Bus) ? bus : nullptr;
}

harken::studio::types::ObjectId ProjectManager::busRuntimeHandle(const ProjectItem* item) const
{
    if (!item)
        return {};
    return item->runtimeId();
}

harken::studio::types::ObjectId ProjectManager::busRuntimeHandleForId(uint32_t objectID) const
{
    return busRuntimeHandle(findBusItem(objectID));
}

VBus* ProjectManager::findVBus(uint32_t busID)
{
    ProjectItem* item = findBusItem(busID);
    return item ? item->comp<VBus>() : nullptr;
}

const VBus* ProjectManager::findVBus(uint32_t busID) const
{
    ProjectItem* item = findBusItem(busID);
    return item ? item->comp<VBus>() : nullptr;
}

std::vector<ProjectItem*> ProjectManager::collectBusItems() const
{
    std::vector<ProjectItem*> out;
    ProjectItem* master = getMasterBusItem();
    if (!master) return out;
    std::function<void(ProjectItem*)> walk = [&](ProjectItem* node) {
        if (!node) return;
        out.push_back(node);
        for (auto& child : node->children()) walk(child.get());
    };
    walk(master);
    return out;
}


uint32_t ProjectManager::masterBusID() const
{
    return m_currentProject ? kMasterBusID : 0u;
}

ProjectItem* ProjectManager::findBusItemByName(const QString& name) const
{
    return m_currentProject ? m_currentProject->findItemBySelector(name, ProjectItem::Type::Bus) : nullptr;
}

std::vector<ProjectItem*> ProjectManager::getChildBusItems(uint32_t parentBusID) const
{
    std::vector<ProjectItem*> out;
    ProjectItem* parent = findBusItem(parentBusID);
    if (!parent) return out;
    for (const auto& child : parent->children()) {
        if (child && child->comp<VBus>())
            out.push_back(child.get());
    }
    return out;
}

void ProjectManager::forEachMixNodeItem(const std::function<void(ProjectItem*, VMixNode*)>& fn) const
{
    if (!m_currentProject) return;
    QSet<const ProjectItem*> seen;
    std::function<void(ProjectItem*)> walk = [&](ProjectItem* item) {
        if (!item || seen.contains(item)) return;
        seen.insert(item);
        if (auto* mix = item->comp<VMixNode>()) fn(item, mix);
        for (auto& child : item->children()) walk(child.get());
    };
    for (auto* binding : m_currentProject->allFileBindings())
        if (binding && binding->rootItem)
            walk(binding->rootItem.get());
    walk(getMasterBusItem());
}

bool ProjectManager::busHasIncomingSends(uint32_t busId) const
{
    return !collectIncomingSends(busId).empty();
}

std::vector<IncomingSendInfo> ProjectManager::collectIncomingSends(uint32_t busId) const
{
    std::vector<IncomingSendInfo> out;
    if (!m_currentProject) return out;
    const ProjectItem* targetBus = findBusItem(busId);
    if (!targetBus) return out;
    const auto& registry = m_currentProject->registry();
    std::vector<ProjectItem*> sources;
    QSet<QUuid> seen;
    bool hasFieldGroupSource = false;
    for (const ObjectReference& ref : registry.referencesTo(targetBus->guid())) {
        if (ref.role != RefRole::Send && ref.role != RefRole::Sidechain) continue;
        if (seen.contains(ref.source)) continue;
        if (ProjectItem* item = registry.item(ref.source)) {
            seen.insert(ref.source);
            sources.push_back(item);
            if (!item->comp<VBus>())
                hasFieldGroupSource = true;
        }
    }
    if (sources.empty()) return out;
    std::sort(sources.begin(), sources.end(),
              [](const ProjectItem* a, const ProjectItem* b) { return a->guid() < b->guid(); });
    const auto scope = currentWorldPlatformScope(PlatformContextService::instance().context());
    std::optional<FieldGroupEffectiveSnapshot> snapshot;
    if (hasFieldGroupSource)
        snapshot = buildFieldGroupEffectiveSnapshot(*m_currentProject, toFieldGroupScope(scope));
    for (ProjectItem* item : sources) {
        if (item->comp<VBus>()) {
            const auto sends = effectiveBusSends(*item, scope);
            if (!sends) continue;
            for (const auto& send : *sends) {
                if (send.targetBusID == busId)
                    out.push_back({item->objectID, item->guid(), item->name(), send.sendLevel, send.type, send.duckTarget});
            }
            continue;
        }
        const auto guid = toFieldGroupGuid(item->guid());
        const auto effective = snapshot->definitions.find(guid);
        if (effective == snapshot->definitions.end()) continue;
        if (effective->second.sendSource.definition == guid)
            for (const auto& send : effective->second.send.sends)
                if (snapshot->objects.at(send.targetBusID)->objectID == busId)
                    out.push_back({item->objectID, item->guid(), item->name(),
                                   VMixNode::dbToLinear(send.sendLevel), SendType::Send, false});
        if (effective->second.sidechainSource.definition == guid)
            for (const auto& sidechain : effective->second.sidechain.sidechains)
                if (snapshot->objects.at(sidechain.targetBusID)->objectID == busId)
                    out.push_back({item->objectID, item->guid(), item->name(),
                                   VMixNode::dbToLinear(sidechain.sendLevel), SendType::Sidechain, sidechain.duckTarget});
    }
    return out;
}

std::vector<MainInputInfo> ProjectManager::collectMainInputs(uint32_t busId) const
{
    std::vector<MainInputInfo> out;
    if (!m_currentProject) return out;
    const auto scope = currentWorldPlatformScope(PlatformContextService::instance().context());
    constexpr auto gain = static_cast<uint8_t>(harkenplayableproperties::PlayablePropertyIdV1::OutputBusVolume);
    for (auto* bus : getChildBusItems(busId)) {
        const auto locator = PlayablePropertyAuthoringV1::definitionLocator(*bus);
        if (!locator) continue;
        const auto state = PlayablePropertyAuthoringV1::readProperty(*bus, *locator, gain, scope);
        if (state && state->value.isDouble())
            out.push_back({bus->objectID, static_cast<float>(state->value.toDouble()), bus->guid(), bus->name()});
    }
    const ProjectItem* targetBus = findBusItem(busId);
    if (!targetBus) return out;
    const auto& registry = m_currentProject->registry();
    std::vector<ProjectItem*> sources;
    QSet<QUuid> seen;
    for (const ObjectReference& ref : registry.referencesTo(targetBus->guid())) {
        if (ref.role != RefRole::OutputBus || seen.contains(ref.source)) continue;
        if (ProjectItem* item = registry.item(ref.source)) {
            if (!item->comp<VMixNode>()) continue;
            seen.insert(ref.source);
            sources.push_back(item);
        }
    }
    if (sources.empty()) return out;
    std::sort(sources.begin(), sources.end(),
              [](const ProjectItem* a, const ProjectItem* b) { return a->guid() < b->guid(); });
    const auto snapshot = buildFieldGroupEffectiveSnapshot(*m_currentProject, toFieldGroupScope(scope));
    for (ProjectItem* item : sources) {
        const auto guid = toFieldGroupGuid(item->guid());
        const auto effective = snapshot.definitions.find(guid);
        if (effective == snapshot.definitions.end()
            || effective->second.outputSource.definition != guid)
            continue;
        const auto& output = effective->second.output;
        if (snapshot.objects.at(output.outputBusRef)->objectID == busId)
            out.push_back({item->objectID, output.outputBusVolume, item->guid(), item->name()});
    }
    return out;
}

QString ProjectManager::getBusPath(uint32_t busID) const
{
    QStringList path;
    ProjectItem* master  = getMasterBusItem();
    ProjectItem* current = findBusItem(busID);
    while (current) {
        path.prepend(current->name());
        if (current == master || !current->parent()) break;
        current = current->parent();
    }
    return path.join("/");
}

bool ProjectManager::isDescendantOfBus(uint32_t busID, uint32_t ancestorID) const
{
    ProjectItem* master  = getMasterBusItem();
    ProjectItem* current = findBusItem(busID);
    while (current && current != master && current->parent()) {
        current = current->parent();
        if (current && current->objectID == ancestorID) return true;
    }
    return false;
}

namespace {

BusRouteSnapshot buildBusRouteSnapshot(const ProjectManager& pm, PlatformScope scope)
{
    BusRouteSnapshot g;
    const std::vector<ProjectItem*> buses = pm.collectBusItems();
    const ProjectItem* master = pm.getMasterBusItem();

    QSet<uint32_t> busIDs;
    for (const ProjectItem* item : buses) {
        if (item && item->objectID != 0) busIDs.insert(item->objectID);
    }

    for (const ProjectItem* item : buses) {
        if (!item || item->objectID == 0) continue;
        const bool hasBusParent =
            item != master && item->parent() && busIDs.contains(item->parent()->objectID);
        g.parentOf.insert(item->objectID, hasBusParent ? item->parent()->objectID : 0u);

        const auto sends = effectiveBusSends(*item, scope);
        if (!sends) continue;
        QVector<uint32_t> targets;
        for (const auto& send : *sends) {
            if (send.targetBusID != 0 && busIDs.contains(send.targetBusID))
                targets.push_back(send.targetBusID);
        }
        if (!targets.isEmpty()) g.sendTargets.insert(item->objectID, targets);
    }
    return g;
}

}

bool ProjectManager::sendWouldCycle(uint32_t fromBusID, uint32_t toBusID) const
{
    if (fromBusID == 0 || toBusID == 0) return false;
    if (fromBusID == toBusID) return true;
    if (!m_currentProject) return false;
    for (const auto& scope : busRoutingScopes(*m_currentProject))
        if (busFlowReaches(buildBusRouteSnapshot(*this, scope), toBusID, fromBusID)) return true;
    return false;
}

bool ProjectManager::busMoveWouldCycle(const ProjectItem* moved, const ProjectItem* newParent) const
{
    if (!moved || !newParent) return false;
    if (moved == newParent) return true;
    // A cycle exists iff, in the post-move graph, audio from newParent flows
    // back into moved. Reaching moved terminates the search, so moved's own
    // (replaced) parent edge is never traversed and the current snapshot is
    // sufficient.
    if (!m_currentProject) return false;
    for (const auto& scope : busRoutingScopes(*m_currentProject))
        if (busFlowReaches(buildBusRouteSnapshot(*this, scope), newParent->objectID, moved->objectID)) return true;
    return false;
}

bool ProjectManager::validateStructuralPlacement(ProjectItem::Type type,
                                                 const ProjectItem* parent,
                                                 QString* err,
                                                 const ProjectItem* instance) const
{
    auto fail = [err](const QString& message) {
        if (err) *err = message;
        return false;
    };

    // Only buses currently carry per-instance placement rules beyond the
    // type-level canBeChildOf() gate; every other type passes through.
    if (type != ProjectItem::Type::Bus)
        return true;

    if (!validateBusHierarchyPlacement(parent, getMasterBusItem(), err))
        return false;

    if (instance && busMoveWouldCycle(instance, parent))
        return fail(QStringLiteral("Cannot move '%1' under '%2': the move would close a send loop "
                                   "(audio would feed back into itself through a send).")
                        .arg(instance->name(), parent->name()));

    return true;
}

void ProjectManager::materializeRuntime(ProjectItem* item, harken::studio::types::ObjectId parentRuntimeId)
{
    if (!item) return;
    using T = ProjectItem::Type;
    if (item->type == T::Bus) {
        Q_UNUSED(parentRuntimeId);
        AudioEngine::instance().runtimeSyncCoordinator().markCurrentWorldMutation();
        return;
    }
    if (item->type == T::Action) {
        syncActionNameForPreview(item);
        return;
    }
    // Non-bus objects live in the runtime object registry; the resync path
    // recomputes their runtime parent itself, so the bus-oriented
    // parentRuntimeId argument is unused for them.
    resyncItemToRuntime(item);
}

void ProjectManager::materializeBusSubtree(ProjectItem* item, harken::studio::types::ObjectId parentRuntimeId)
{
    Q_UNUSED(item);
    Q_UNUSED(parentRuntimeId);
    AudioEngine::instance().runtimeSyncCoordinator().markCurrentWorldMutation();
}

void ProjectManager::dematerializeRuntime(ProjectItem* item)
{
    if (!item) return;
    using T = ProjectItem::Type;
    if (item->type == T::Bus) {
        AudioEngine::instance().runtimeSyncCoordinator().markCurrentWorldMutation();
        return;
    }
    unregisterItemFromRuntime(item);
}

bool ProjectManager::reparentRuntime(ProjectItem* item, harken::studio::types::ObjectId newParentRuntimeId)
{
    if (!item) return false;
    using T = ProjectItem::Type;
    if (item->type == T::Bus) {
        Q_UNUSED(newParentRuntimeId);
        return true;
    }
    resyncItemToRuntime(item);
    return true;
}

void ProjectManager::applyBusRuntimeState(ProjectItem* item)
{
    if (!item || item->type != ProjectItem::Type::Bus)
        return;

    AudioEngine::instance().runtimeSyncCoordinator().markCurrentWorldMutation();
}

void ProjectManager::syncBusTreeToRuntime(
    ProjectData* project,
    std::shared_ptr<const harken::studio::bus_compiler::CompiledBusResultV1> compiledBus)
{
    Q_UNUSED(project);
    Q_UNUSED(compiledBus);
    AudioEngine::instance().runtimeSyncCoordinator().markCurrentWorldMutation();
}

namespace {

bool writePlayableDefinitionOverride(ProjectItem& owner,
                                    const QString& propertyName,
                                    const QVariant& value)
{
    const auto* field = PlayablePropertyAuthoringV1::fieldByName(propertyName);
    if (!field || !PlayablePropertyAuthoringV1::isDefinitionType(owner.type)
        || !PlayablePropertyAuthoringV1::isSlotApplicable(owner.type, field->id))
        return false;
    const auto locator = PlayablePropertyAuthoringV1::definitionLocator(owner);
    if (!locator) return false;
    const auto wire = PlayablePropertyAuthoringV1::wireValueFromVariant(field->id, value);
    if (!wire) return false;
    return PlayablePropertyAuthoringV1::setOverride(
        owner, *locator, field->id, *wire, std::nullopt);
}

}

bool ProjectManager::writeBusPropertySilent(ProjectItem* busItem, const QString& propertyName, const QVariant& value)
{
    if (!busItem) return false;
    const auto* field = PlayablePropertyAuthoringV1::fieldByName(propertyName);
    if (busItem->type == ProjectItem::Type::Bus
        && field
        && field->id == static_cast<uint8_t>(
               harkenplayableproperties::PlayablePropertyIdV1::OutputBusVolume)) {
        const PropertyDescriptor* mixField =
            findDescriptorByName(VMixNode::schema(), QStringLiteral("outputBusVolume"));
        if (!mixField || !mixField->set) return false;
        auto* mix = busItem->compOrCreate<VMixNode>();
        mix->setHostItem(busItem);
        if (!mixField->set(mix, mixField->coerce ? mixField->coerce(value) : value))
            return false;
        busItem->playablePropertyPresence.Set(
            harkenplayableproperties::PlayablePropertyIdV1::OutputBusVolume);
        return true;
    }
    if (field
        && PlayablePropertyAuthoringV1::isDefinitionType(busItem->type)
        && PlayablePropertyAuthoringV1::isSlotApplicable(busItem->type, field->id))
        return writePlayableDefinitionOverride(*busItem, propertyName, value);
    if (!busItem->comp<VBus>()) return false;
    if (const PropertyDescriptor* m = findDescriptorByName(VMixNode::schema(), propertyName)) {
        if (!m->set) return false;
        auto* mix = busItem->compOrCreate<VMixNode>();
        mix->setHostItem(busItem);
        return m->set(mix, m->coerce ? m->coerce(value) : value);
    }
    const PropertyDescriptor* d = findDescriptorByName(VBus::schema(), propertyName);
    if (!d || !d->set) return false;
    return d->set(busItem->comp<VBus>(), d->coerce ? d->coerce(value) : value);
}

void ProjectManager::pushBusPropertyLive(ProjectItem* busItem, const QString& propertyName)
{
    auto* mix = busItem ? busItem->comp<VMixNode>() : nullptr;
    if (!mix) return;
    if (propertyName == QStringLiteral("volume")
        || propertyName == QStringLiteral("outputBusVolume"))
        AudioEngine::instance().runtimeSyncCoordinator().markCurrentWorldMutation();
    else if (propertyName == QStringLiteral("pitch"))
        propagateBusPitchLive(busItem);
}

void ProjectManager::propagateBusPitchLive(ProjectItem* busItem)
{
    if (!busItem || !m_currentProject) return;
    const uint32_t changedBusID = busItem->objectID;
    const auto snapshot = currentFieldGroupSnapshot(m_currentProject.get());
    std::function<void(ProjectItem*)> visit = [&](ProjectItem* item) {
        if (!item) return;
        if (item->type == ProjectItem::Type::Sound) {
            const ProjectItem* routed = findBusItem(outputBusIdFromSnapshot(item, snapshot));
            if (routed && (routed == busItem ||
                           isDescendantOfBus(routed->objectID, changedBusID)))
                AudioEngine::instance().setVoicePitchByName(
                    item->name(), aggregatePitchForItem(item, routed));
        }
        for (auto& child : item->children())
            visit(child.get());
    };
    if (m_currentProject->root)
        visit(m_currentProject->root.get());
    for (auto* binding : m_currentProject->allFileBindings())
        if (binding && binding->rootItem)
            visit(binding->rootItem.get());
}

bool ProjectManager::applyBusPropertyLive(ProjectItem* busItem, const QString& propertyName, const QVariant& value)
{
    if (!writeBusPropertySilent(busItem, propertyName, value)) return false;
    pushBusPropertyLive(busItem, propertyName);
    return true;
}

bool ProjectManager::setBusVolumeInternal(uint32_t busID, float volumeDb, const QObject* originator)
{
    ProjectItem* item = findBusItem(busID);
    if (!writeBusPropertySilent(item, QStringLiteral("volume"), volumeDb)) return false;
    pushBusPropertyLive(item, QStringLiteral("volume"));
    emit busChanged(busID, QStringLiteral("volume"), originator);
    return true;
}

bool ProjectManager::setBusPanInternal(uint32_t busID, float pan, const QObject* originator)
{
    ProjectItem* item = findBusItem(busID);
    if (!writeBusPropertySilent(item, QStringLiteral("pan"), pan)) return false;
    emit busChanged(busID, QStringLiteral("pan"), originator);
    return true;
}

bool ProjectManager::setBusChannelConfigInternal(uint32_t busID, uint8_t channelConfig)
{
    auto* bc = findVBus(busID);
    if (!bc) return false;
    bc->channelConfig = channelConfig;

    emit busChanged(busID, QStringLiteral("channelConfig"));
    return true;
}

bool ProjectManager::setBusListenerRelativeInternal(uint32_t busID, bool enabled)
{
    auto* bc = findVBus(busID);
    if (!bc) return false;
    bc->listenerRelativeRouting = enabled;

    emit busChanged(busID, QStringLiteral("listenerRelativeRouting"));
    return true;
}

bool ProjectManager::setBusMuteInternal(uint32_t busID, bool mute, const QObject* originator)
{
    ProjectItem* item = findBusItem(busID);
    if (!item || !item->comp<VBus>()) return false;
    const harken::studio::types::ObjectId busId = busRuntimeHandle(item);
    m_auditionOverlay.setMuted(busId, mute);
    (void)AudioEngine::instance().applyInstalledBusMuteOverlay(busId, mute, 0);
    emit busChanged(busID, QStringLiteral("mute"), originator);
    return true;
}

bool ProjectManager::setBusSoloInternal(uint32_t busID, bool solo, const QObject* originator)
{
    ProjectItem* item = findBusItem(busID);
    if (!item || !item->comp<VBus>()) return false;
    const harken::studio::types::ObjectId busId = busRuntimeHandle(item);
    m_auditionOverlay.setSoloed(busId, solo);
    (void)AudioEngine::instance().applyInstalledBusSoloOverlay(busId, solo, 0);
    emit busChanged(busID, QStringLiteral("solo"), originator);
    return true;
}

bool ProjectManager::setBusPitchInternal(uint32_t busID, float cents, const QObject* originator)
{
    ProjectItem* item = findBusItem(busID);
    if (!writeBusPropertySilent(item, QStringLiteral("pitch"), cents)) return false;
    pushBusPropertyLive(item, QStringLiteral("pitch"));
    emit busChanged(busID, QStringLiteral("pitch"), originator);
    return true;
}

bool ProjectManager::setBusOutputBusVolumeInternal(uint32_t busID, float outputBusVolumeDb, const QObject* originator)
{
    ProjectItem* item = findBusItem(busID);
    if (!writeBusPropertySilent(item, QStringLiteral("outputBusVolume"), outputBusVolumeDb)) return false;
    pushBusPropertyLive(item, QStringLiteral("outputBusVolume"));
    emit busChanged(busID, QStringLiteral("outputBusVolume"), originator);
    return true;
}

ProjectItem* ProjectManager::findSendOwnerItem(uint32_t objectID) const
{
    if (ProjectItem* bus = findBusItem(objectID)) return bus;
    return findItemByObjectIDInProject(m_currentProject.get(), objectID);
}

bool ProjectManager::sendTargetSelectable(uint32_t srcObjectID, uint32_t targetBusID, SendType type, bool duckTarget) const
{
    if (!sendTargetStructurallySelectable(srcObjectID, targetBusID, type, duckTarget)) return false;
    const auto* mix = findSendOwnerItem(srcObjectID)->comp<VMixNode>();
    const auto& rows = type == SendType::Sidechain ? mix->sidechains : mix->sends;
    for (const auto& scope : busRoutingScopes(*m_currentProject))
        for (const auto& row : rows) {
            const auto route = row.forPlatform(scope);
            if (route.targetBusID == targetBusID && route.duckTarget == duckTarget) return false;
        }
    return true;
}

bool ProjectManager::sendTargetStructurallySelectable(
    uint32_t srcObjectID, uint32_t targetBusID, SendType type, bool duckTarget) const
{
    if (!project_schema::IsValidSendRoute(type, duckTarget)) return false;
    if (targetBusID == 0 || targetBusID == srcObjectID) return false;
    if (!findVBus(targetBusID)) return false;

    ProjectItem* src = findSendOwnerItem(srcObjectID);
    const auto* mix = src ? src->comp<VMixNode>() : nullptr;
    if (!mix) return false;

    const ProjectItem* mainOut = src->type == ProjectItem::Type::Bus
        ? src->parent()
        : findBusItem(resolveEffectiveOutputBusId(src));
    if ((type == SendType::Send || duckTarget) && mainOut && mainOut->objectID == targetBusID) return false;

    if (src->type == ProjectItem::Type::Bus && sendWouldCycle(srcObjectID, targetBusID))
        return false;
    return true;
}

bool ProjectManager::outputBusSelectable(uint32_t srcObjectID, uint32_t candidateBusID) const
{
    if (candidateBusID == 0 || candidateBusID == srcObjectID) return false;
    if (!findVBus(candidateBusID)) return false;

    ProjectItem* src = findSendOwnerItem(srcObjectID);
    const auto* mix = src ? src->comp<VMixNode>() : nullptr;
    if (!mix || !m_currentProject) return true;

    for (const auto& scope : busRoutingScopes(*m_currentProject))
        for (const auto& send : mix->effectiveSends(scope))
            if ((send.type == SendType::Send || send.duckTarget) && send.targetBusID == candidateBusID) return false;
    return true;
}

bool ProjectManager::upsertSendInternal(uint32_t srcObjectID, uint32_t targetBusID, float sendLevel,
                                       SendType type, bool duckTarget)
{
    if (!project_schema::IsValidSendRoute(type, duckTarget) || !m_currentProject) return false;
    ProjectItem* srcItem = findBusItem(srcObjectID);
    if (!srcItem || !findVBus(targetBusID)) return false;
    auto next = captureBusSendState(*srcItem);
    if (!next) return false;
    auto& rows = type == SendType::Sidechain ? next->sidechains : next->sends;
    const auto found = std::find_if(rows.begin(), rows.end(), [&](const BusRoute& row) {
        return row.targetBusID == targetBusID && row.duckTarget == duckTarget;
    });
    if (found != rows.end())
        found->sendLevelDb = VMixNode::linearToDb(sendLevel);
    else
        rows.push_back({QUuid::createUuid(), targetBusID, VMixNode::linearToDb(sendLevel), duckTarget, {}});
    if (!validateBusRouting(*m_currentProject, {*next}).isEmpty() || !restoreBusSendState(*srcItem, *next))
        return false;
    AudioEngine::instance().runtimeSyncCoordinator().markCurrentWorldMutation();
    emit busChanged(srcObjectID, QStringLiteral("send"));
    return true;
}

bool ProjectManager::removeSendInternal(uint32_t srcObjectID, uint32_t targetBusID, SendType type, bool duckTarget)
{
    ProjectItem* srcItem = findBusItem(srcObjectID);
    auto next = srcItem ? captureBusSendState(*srcItem) : std::nullopt;
    if (!next) return false;
    auto& rows = type == SendType::Sidechain ? next->sidechains : next->sends;
    if (!std::erase_if(rows, [&](const BusRoute& row) {
            return row.targetBusID == targetBusID && row.duckTarget == duckTarget;
        }) || !restoreBusSendState(*srcItem, *next))
        return false;
    AudioEngine::instance().runtimeSyncCoordinator().markCurrentWorldMutation();
    emit busChanged(srcObjectID, QStringLiteral("send"));
    return true;
}



namespace {

QString projectItemTypeString(ProjectItem::Type type)
{
    return ItemTypeCatalog::blueprintChainName(type);
}

SignalChainNode itemToChainNode(const ProjectItem* item,
                               const FieldGroupEffectiveSnapshot* groups,
                               const QString& AudioSourcesDir = QString())
{
    SignalChainNode node;
    if (!item) return node;
    node.objectID   = item->objectID;
    node.name       = item->name();
    node.type       = projectItemTypeString(item->type);
    node.itemType   = item->type;
    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type)) {
        if (groups && groups->ok()) {
            const auto guid = toFieldGroupGuid(item->guid());
            const auto owner = groups->objects.find(guid);
            const auto definition = groups->definitions.find(guid);
            if (owner != groups->objects.end() && owner->second == item
                && definition != groups->definitions.end()) {
                const auto& source = definition->second.outputSource;
                node.outputBusOverride = !source.isDefault && source.definition == guid;
            }
        }
    } else {
        node.outputBusOverride = item->isOutputBusOverride();
    }
    if (auto* mc = item->comp<VMixNode>()) {
        node.volume = mc->volume;
        node.pitch  = mc->pitch;
    }
    node.childCount = static_cast<int>(item->children().size());

    const QString mediaPath = item->type == ProjectItem::Type::Sound
        ? SoundSourceEditing::activeRelativePath(
              *item, PlatformContextService::instance().context().primary,
              SoundSourceEditing::previewLanguage(
                  *item, LanguageContextService::instance().language()))
        : QString{};
    if (!mediaPath.isEmpty() && !AudioSourcesDir.isEmpty()) {
        node.mediaPath = QDir(AudioSourcesDir).filePath(mediaPath);
    }
    return node;
}

const ProjectItem* findBusItemInProject(const ProjectData* project, uint32_t busID)
{
    if (project->busses().empty() || !project->busses()[0].rootItem) return nullptr;
    const ProjectItem* root = project->busses()[0].rootItem.get();
    if (busID == 0) return root;
    std::function<const ProjectItem*(const ProjectItem*)> walk =
        [&](const ProjectItem* node) -> const ProjectItem* {
            if (!node) return nullptr;
            if (node->objectID == busID) return node;
            for (const auto& child : node->children()) {
                if (auto* found = walk(child.get())) return found;
            }
            return nullptr;
        };
    return walk(root);
}

void appendBusChain(const ProjectData* project, const ProjectItem* busItem,
                    SignalChainView& view)
{
    int busDepthGuard = 0;
    constexpr int kMaxBusDepth = 32;
    while (busItem && busDepthGuard < kMaxBusDepth) {
        ++busDepthGuard;
        const auto* bc  = busItem->comp<VBus>();
        const auto* mix = busItem->comp<VMixNode>();
        if (!bc || !mix) break;

        BusChainNode bNode;
        bNode.busID  = busItem->objectID;
        bNode.name   = busItem->name();
        bNode.volume = mix->volume;

        if (!busItem->parent())
            bNode.type = QStringLiteral("Master");
        else if (ProjectManager::instance().busHasIncomingSends(busItem->objectID))
            bNode.type = QStringLiteral("Receive");
        else
            bNode.type = QStringLiteral("Standard");

        const auto sends = effectiveBusSends(*busItem,
            currentWorldPlatformScope(PlatformContextService::instance().context()));
        if (!sends) break;
        for (const auto& send : *sends) {
            SendViewInfo info;
            info.targetBusID = send.targetBusID;
            info.sendLevel   = send.sendLevel;
            info.type = send.type;
            info.duckTarget = send.duckTarget;
            const ProjectItem* targetItem = findBusItemInProject(project, send.targetBusID);
            info.targetBusName = targetItem ? targetItem->name() : QStringLiteral("(unknown)");
            bNode.sends.push_back(info);
        }

        view.busChain.push_back(bNode);

        if (!busItem->parent()) break;

        busItem = busItem->parent();
    }
}

void appendSlotSource(SignalChainView& view, const QString& slot,
                      const ProjectItem* owner,
                      ReferenceSlotResolution::ResolutionSource source,
                      const QString& via)
{
    if (!owner) return;
    view.slotSources.push_back({
        slot,
        owner->objectID,
        owner->name(),
        ReferenceSlotResolution::resolutionSourceName(source),
        via,
    });
}

SignalChainView buildSignalChainViewFromScope(
    const ProjectData* project, const ProjectItem* item,
    const ReferenceSlotResolution::ResolutionScope& scope)
{
    SignalChainView view;
    if (!item || !project) return view;

    QString AudioSourcesDir;
    if (!project->projectPath.isEmpty()) {
        AudioSourcesDir = QDir(QFileInfo(project->projectPath).absolutePath()).filePath("AudioSources");
    }

    view.self = itemToChainNode(item, scope.effectiveGroups.get(), AudioSourcesDir);

    for (const auto& child : item->children())
        view.children.push_back(itemToChainNode(child.get(), scope.effectiveGroups.get(), AudioSourcesDir));

    for (const ProjectItem* parent : scope.placementChain)
        view.placementChain.push_back(itemToChainNode(parent, scope.effectiveGroups.get()));
    for (const ProjectItem* parent : scope.organizationChain)
        view.organizationChain.push_back(itemToChainNode(parent, scope.effectiveGroups.get()));

    std::vector<QString> crumbs;
    for (const ProjectItem* current = item; current; current = current->parent())
        crumbs.push_back(current->name());
    for (auto it = crumbs.rbegin(); it != crumbs.rend(); ++it)
        view.breadcrumb.push_back(*it);

    view.placementContextValid = scope.placementContextValid;
    view.placementContextError = scope.placementContextError;

    const auto output = ReferenceSlotResolution::resolveOutputBusSlot(scope);
    if (output.owner) {
        view.busSlotOwnerObjectID = output.owner->objectID;
        appendSlotSource(view, QStringLiteral("outputBus"), output.owner,
                         output.source, output.via);
    }

    const auto attenuation =
        ReferenceSlotResolution::resolveEffectiveAttenuation(scope);
    appendSlotSource(view, QStringLiteral("attenuation"), attenuation.owner,
                     attenuation.source, attenuation.via);

    const auto sends = ReferenceSlotResolution::resolveEffectiveSends(scope);
    appendSlotSource(view, QStringLiteral("sends"), sends.owner,
                     sends.source, sends.via);

    const BindingAddress voiceVolume = BindingContractSemantics::addressOf(
        static_cast<uint8_t>(harkenplayableproperties::PlayablePropertyIdV1::Volume),
        item->type);
    const BindingAddress voicePitch = BindingContractSemantics::addressOf(
        static_cast<uint8_t>(harkenplayableproperties::PlayablePropertyIdV1::Pitch),
        item->type);
    for (const auto& binding : ReferenceSlotResolution::resolveParameterBindings(
             scope, voiceVolume)) {
        appendSlotSource(view, QStringLiteral("binding.volume"), binding.owner,
                         binding.source, binding.via);
    }
    for (const auto& binding : ReferenceSlotResolution::resolveParameterBindings(
             scope, voicePitch)) {
        appendSlotSource(view, QStringLiteral("binding.pitch"), binding.owner,
                         binding.source, binding.via);
    }

    appendBusChain(
        project,
        findBusItemInProject(
            project, ReferenceSlotResolution::resolveEffectiveOutputBusId(scope)),
        view);
    return view;
}

}

SignalChainView ProjectManager::buildSignalChainView(const ProjectItem* item) const
{
    return buildSignalChainView(m_currentProject.get(), item);
}

SignalChainView ProjectManager::buildSignalChainView(
    const ProjectItem* item, const PlacementContext& placement) const
{
    return buildSignalChainView(m_currentProject.get(), item, placement);
}

SignalChainView ProjectManager::buildSignalChainView(const ProjectData* project,
                                                     const ProjectItem* item)
{
    if (!project)
        return {};
    return buildSignalChainViewFromScope(
        project, item, ReferenceSlotResolution::buildResolutionScope(
            *project, item,
            toFieldGroupScope(currentWorldPlatformScope(PlatformContextService::instance().context()))));
}

SignalChainView ProjectManager::buildSignalChainView(
    const ProjectData* project, const ProjectItem* item,
    const PlacementContext& placement)
{
    if (!project)
        return {};
    const auto scope = ReferenceSlotResolution::buildResolutionScope(
        *project, item, placement, [project](const QUuid& guid) {
            return findItemByGuidInProject(const_cast<ProjectData*>(project), guid);
        }, toFieldGroupScope(currentWorldPlatformScope(PlatformContextService::instance().context())));
    return buildSignalChainViewFromScope(project, item, scope);
}

SignalChainView ProjectManager::buildSignalChainViewForBus(uint32_t busID) const
{
    SignalChainView view;
    const ProjectData* project = m_currentProject.get();
    if (!project) return view;

    const ProjectItem* busItem = findBusItem(busID);
    if (!busItem || !busItem->comp<VBus>()) return view;

    appendBusChain(project, busItem, view);
    view.incomingSends = collectIncomingSends(busID);
    return view;
}


std::vector<ProjectManager::ActionReference>
ProjectManager::findReferencingActions(uint32_t objectID) const
{
    return findReferencingActions(m_currentProject.get(), objectID);
}

std::vector<ProjectManager::ActionReference>
ProjectManager::findReferencingActions(const ProjectData* project, uint32_t objectID)
{
    std::vector<ActionReference> refs;
    if (!project || objectID == 0) return refs;

    const auto& registry = project->registry();
    const QUuid targetGuid = registry.guidForObjectId(objectID);
    if (targetGuid.isNull()) return refs;

    std::vector<const ProjectItem*> owners;
    QSet<QUuid> seen;
    for (const ObjectReference& entry : registry.referencesTo(targetGuid)) {
        if (entry.role != RefRole::ActionTarget && entry.role != RefRole::ActionVariable)
            continue;
        if (seen.contains(entry.source)) continue;
        const ProjectItem* item = registry.item(entry.source);
        if (!item || item->type != ProjectItem::Type::Action) continue;
        seen.insert(entry.source);
        owners.push_back(item);
    }
    std::sort(owners.begin(), owners.end(),
              [](const ProjectItem* a, const ProjectItem* b) { return a->guid() < b->guid(); });
    for (const ProjectItem* item : owners) {
        const auto* actionComponent = item->comp<VAction>();
        if (!actionComponent) continue;
        for (const auto& step : actionComponent->steps) {
            if (step.targetObjectID == objectID) {
                ActionReference ref;
                ref.actionName = item->name();
                ref.actionObjectID = item->objectID;
                ref.actionType = step.typeString();
                refs.push_back(ref);
                break;
            }
        }
    }

    return refs;
}

}

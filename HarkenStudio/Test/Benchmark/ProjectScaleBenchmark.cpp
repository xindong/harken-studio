#include "Core/AssetPipeline/AssetRegistry.h"
#include "Core/Components/VSound.h"
#include "Core/FieldGroupDerivedView.h"
#include "Core/FieldGroupEditing.h"
#include "Core/FieldGroupProjectAdapter.h"
#include "Core/FolderSaveState.h"
#include "Core/IntegrityScanner.h"
#include "Core/ObjectRegistry.h"
#include "Core/PlaybackReferenceValidation.h"
#include "Core/ProjectContract.h"
#include "Core/ProjectIndex.h"
#include "Core/ProjectItemSaveState.h"
#include "Core/ProjectManager.h"
#include "Core/ProjectPlatform.h"
#include "Core/ProjectSerializer.h"
#include "Core/SoundSourceSemantics.h"
#include "Core/UndoCommands.h"
#include "Core/VariableSemantics.h"
#include "Tooling/Harkenizer/Core/ProjectLoader.h"
#include "Tooling/Harkenizer/Core/ProjectLoaderPrivate.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTextStream>
#include <QUuid>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <random>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#endif

using namespace harken::studio;

namespace {

struct MemorySnapshot {
    double workingSetMb = 0.0;
    double peakWorkingSetMb = 0.0;
};

MemorySnapshot currentMemoryMb()
{
    MemorySnapshot snap;
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                             sizeof(pmc))) {
        snap.workingSetMb = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
        snap.peakWorkingSetMb = static_cast<double>(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0);
    }
#endif
    return snap;
}

double elapsedMs(const QElapsedTimer& timer)
{
    return static_cast<double>(timer.nsecsElapsed()) / 1e6;
}

void collectGuids(const ProjectItem* item, std::vector<QUuid>& out)
{
    if (!item)
        return;
    out.push_back(item->guid());
    for (const auto& child : item->children())
        collectGuids(child.get(), out);
}

ProjectItem* findFirstOfType(const ProjectData& project, ProjectItem::Type type)
{
    ProjectItem* found = nullptr;
    std::function<void(ProjectItem*)> walk = [&](ProjectItem* node) {
        if (!node || found)
            return;
        if (node->type == type) {
            found = node;
            return;
        }
        for (const auto& child : node->children())
            walk(child.get());
    };
    for (const ProjectFileBinding* binding : project.allFileBindings()) {
        if (binding && binding->rootItem)
            walk(binding->rootItem.get());
        if (found)
            break;
    }
    return found;
}

PreparedProject prepareProjectMeasured(const QString& projectPath, QJsonObject& stages)
{
    PreparedProject prepared;
    prepared.project = std::make_unique<ProjectData>();
    ProjectSerializer serializer;
    QElapsedTimer totalTimer;
    QElapsedTimer stageTimer;
    totalTimer.start();

    stageTimer.start();
    if (!serializer.loadProject(projectPath, *prepared.project, false, {}, {},
                                &prepared.validationContext,
                                ProjectSerializer::LoadMode::RecoverTransactions)) {
        prepared.error = serializer.lastError();
        prepared.project.reset();
        return prepared;
    }
    const double parseHspMs = elapsedMs(stageTimer);
    prepared.upgrade = serializer.upgradeResult();
    prepared.upgradePending = prepared.upgrade.ok && prepared.upgrade.changed;

    const QString projectRoot = QFileInfo(prepared.project->projectPath).absolutePath();
    stageTimer.restart();
    const bool registryLoaded = (!prepared.upgradePending || prepared.upgrade.migratedAssetRegistry) &&
        AssetRegistry::loadSnapshotFromFile(projectRoot, prepared.assets);
    prepared.rebuildAssetRegistry = AssetRegistry::reconcileSnapshot(
        projectRoot, prepared.project->sourceAssets, prepared.assets, true) || !registryLoaded;
    const double assetReconcileMs = elapsedMs(stageTimer);

    stageTimer.restart();
    prepared.index = std::make_unique<ProjectIndex>();
    if (!prepared.upgradePending)
        prepared.index->loadFromCache(projectRoot);
    prepared.index->scanProjectRoot(projectRoot);
    const double projectIndexMs = elapsedMs(stageTimer);

    stageTimer.restart();
    QString bucketErr;
    if (!ProjectLoaderInternal::loadBussesPacksImpl(projectRoot, *prepared.project, serializer, &bucketErr)) {
        prepared.error = bucketErr;
        prepared.project.reset();
        return prepared;
    }
    if (!ProjectLoaderInternal::loadActions(projectRoot, *prepared.project, serializer, &bucketErr)) {
        prepared.error = bucketErr;
        prepared.project.reset();
        return prepared;
    }
    for (const auto& spec : ProjectLoaderInternal::s3Specs()) {
        if (!ProjectLoaderInternal::loadS3Hierarchy(projectRoot, spec, *prepared.project, serializer, &bucketErr)) {
            prepared.error = bucketErr;
            prepared.project.reset();
            return prepared;
        }
    }
    ProjectLoaderInternal::loadLayersPacksImpl(projectRoot, *prepared.project, serializer,
                                               &bucketErr, &prepared.audioLoadFailures);
    prepared.diagnostics.append(serializer.warnings());
    if (!serializer.lastError().isEmpty() || !bucketErr.isEmpty() || prepared.audioLoadFailures > 0) {
        prepared.error = !serializer.lastError().isEmpty() ? serializer.lastError() : bucketErr;
        prepared.project.reset();
        return prepared;
    }
    const double parseBucketsMs = elapsedMs(stageTimer);

    stageTimer.restart();
    if (!prepared.project->registry().loadFromProject(*prepared.project, &prepared.error, true)
        || !ProjectPlatformSemantics::validateProject(*prepared.project, &prepared.error)) {
        prepared.project.reset();
        return prepared;
    }
    const double validateIdentitiesMs = elapsedMs(stageTimer);

    stageTimer.restart();
    prepared.diagnostics.append(VariableSemantics::restoreLoadedLabelReferences(*prepared.project));
    const double restoreLabelsMs = elapsedMs(stageTimer);

    stageTimer.restart();
    if (!validatePlaybackReferences(*prepared.project, &prepared.error)) {
        prepared.project.reset();
        return prepared;
    }
    const double validatePlaybackMs = elapsedMs(stageTimer);

    stageTimer.restart();
    const auto fieldGroupValidation = validateFieldGroupProject(*prepared.project);
    if (!fieldGroupValidation.ok()) {
        prepared.error = fieldGroupValidation.diagnostics.front().message;
        prepared.project.reset();
        return prepared;
    }
    const double validateFieldGroupsMs = elapsedMs(stageTimer);

    prepared.loadedDocuments = serializer.loadedDocuments();

    stageTimer.restart();
    prepared.folderSaveState = FolderSaveState::capture(*prepared.project, &prepared.error);
    if (!prepared.folderSaveState) {
        prepared.project.reset();
        return prepared;
    }
    refreshFieldGroupDerivedViews(*prepared.project);
    for (AssetInfo& asset : prepared.assets) {
        if (asset.metadata.fileSize == 0 && !asset.absolutePath.isEmpty())
            asset.metadata.fileSize = static_cast<uint64_t>(QFileInfo(asset.absolutePath).size());
    }
    {
        QHash<uint32_t, AssetInfo*> assetsById;
        for (auto& asset : prepared.assets)
            assetsById.insert(asset.sourceID, &asset);
        std::function<void(const ProjectItem*, const QString&)> collect =
            [&](const ProjectItem* item, const QString& ownerGuid) {
                if (!item)
                    return;
                if (const auto* sound = item->type == ProjectItem::Type::Sound ? item->comp<VSound>() : nullptr) {
                    for (const auto* set : SoundSourceSemantics::sourceSets(sound->sources)) {
                        for (const SoundSourceDef& source : set->entries) {
                            if (source.sourceId == 0)
                                continue;
                            auto* asset = assetsById.value(source.sourceId);
                            if (asset && asset->ownerObjectGuid.isEmpty())
                                asset->ownerObjectGuid = ownerGuid;
                        }
                    }
                }
                for (const auto& child : item->children())
                    collect(child.get(), ownerGuid);
            };
        for (const auto* binding : prepared.project->allFileBindings()) {
            if (!binding || !binding->rootItem)
                continue;
            collect(binding->rootItem.get(),
                    binding->rootItem->guid().toString(QUuid::WithoutBraces));
        }
    }
    const double folderAndViewsMs = elapsedMs(stageTimer);

    stageTimer.restart();
    prepared.integrityScanner = std::make_unique<IntegrityScanner>();
    IntegrityScanner::Report cached;
    const bool hasCached = !prepared.upgradePending
        && prepared.integrityScanner->loadFromCache(projectRoot, cached);
    const QByteArray indexHash = prepared.index->contentHash();
    if (!prepared.rebuildAssetRegistry && hasCached
        && !indexHash.isEmpty() && cached.indexHash == indexHash) {
        prepared.integrityReport = std::move(cached);
    } else {
        prepared.integrityReport =
            prepared.integrityScanner->scan(*prepared.project, prepared.assets);
        prepared.integrityReport.indexHash = indexHash;
    }
    const double integrityScanMs = elapsedMs(stageTimer);

    const double prepareTotalMs = elapsedMs(totalTimer);

    double saveBaselineMs = 0.0;
    {
        ProjectItemSaveState probeSaveState;
        stageTimer.restart();
        probeSaveState.markSaved(*prepared.project);
        saveBaselineMs = elapsedMs(stageTimer);
    }

    stages.insert(QStringLiteral("parse_hsp_ms"), parseHspMs);
    stages.insert(QStringLiteral("parse_buckets_ms"), parseBucketsMs);
    stages.insert(QStringLiteral("parse_total_ms"), parseHspMs + parseBucketsMs);
    stages.insert(QStringLiteral("asset_reconcile_ms"), assetReconcileMs);
    stages.insert(QStringLiteral("project_index_ms"), projectIndexMs);
    stages.insert(QStringLiteral("validate_identities_ms"), validateIdentitiesMs);
    stages.insert(QStringLiteral("restore_labels_ms"), restoreLabelsMs);
    stages.insert(QStringLiteral("validate_playback_ms"), validatePlaybackMs);
    stages.insert(QStringLiteral("validate_field_groups_ms"), validateFieldGroupsMs);
    stages.insert(QStringLiteral("validate_total_ms"),
                  validateIdentitiesMs + restoreLabelsMs + validatePlaybackMs + validateFieldGroupsMs);
    stages.insert(QStringLiteral("folder_and_views_ms"), folderAndViewsMs);
    stages.insert(QStringLiteral("integrity_scan_ms"), integrityScanMs);
    stages.insert(QStringLiteral("save_baseline_ms"), saveBaselineMs);
    stages.insert(QStringLiteral("prepare_total_ms"), prepareTotalMs);
    stages.insert(QStringLiteral("integrity_issues"), static_cast<int>(prepared.integrityReport.issues.size()));
    return prepared;
}

constexpr double kCreateSoundRefreshCalls = 1.0;
constexpr double kMoveSoundRefreshCalls = 2.0;

bool measureFieldGroupOps(ProjectManager& pm, ProjectData& project, QJsonObject& out)
{
    QElapsedTimer timer;
    timer.start();
    if (!refreshFieldGroupDerivedViews(project)) {
        QTextStream(stderr) << "refreshFieldGroupDerivedViews failed\n";
        return false;
    }
    const double refreshMs = elapsedMs(timer);

    const auto& layers = project.registry().itemsOfType(ProjectItem::Type::Layer);
    if (layers.size() < 2) {
        QTextStream(stderr) << "Need two layers for field group benchmark\n";
        return false;
    }
    ProjectItem* const createParent = layers.front();
    ProjectItem* const moveParent = layers[1];
    ProjectItem* moving = nullptr;
    for (ProjectItem* sound : project.registry().itemsOfType(ProjectItem::Type::Sound)) {
        if (sound && sound->parent() && sound->parent() != moveParent) {
            moving = sound;
            break;
        }
    }
    if (!moving) {
        QTextStream(stderr) << "No movable Sound found\n";
        return false;
    }

    timer.restart();
    ProjectItem* created = pm.createItem(createParent, QStringLiteral("FieldGroupBenchSound"),
                                         ProjectItem::Type::Sound);
    const double createMs = elapsedMs(timer);
    if (!created) {
        QTextStream(stderr) << "createItem failed for field group benchmark\n";
        return false;
    }

    timer.restart();
    if (!pm.moveItem(moving, moveParent)) {
        QTextStream(stderr) << "moveItem failed for field group benchmark\n";
        return false;
    }
    const double moveMs = elapsedMs(timer);

    const auto ratio = [](double part, double total) {
        return total > 0.0 ? part / total : 0.0;
    };
    out.insert(QStringLiteral("field_group_refresh_ms"), refreshMs);
    out.insert(QStringLiteral("create_sound_ms"), createMs);
    out.insert(QStringLiteral("create_sound_refresh_ms"), kCreateSoundRefreshCalls * refreshMs);
    out.insert(QStringLiteral("create_sound_refresh_ratio"),
               ratio(kCreateSoundRefreshCalls * refreshMs, createMs));
    out.insert(QStringLiteral("move_sound_ms"), moveMs);
    out.insert(QStringLiteral("move_sound_refresh_ms"), kMoveSoundRefreshCalls * refreshMs);
    out.insert(QStringLiteral("move_sound_refresh_ratio"),
               ratio(kMoveSoundRefreshCalls * refreshMs, moveMs));
    return true;
}

}

int main(int argc, char* argv[])
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");

    QApplication app(argc, argv);

    QCommandLineParser parser;
    parser.addHelpOption();
    QCommandLineOption projectOption(QStringLiteral("project"), QStringLiteral("Project .hsp path"), QStringLiteral("path"));
    QCommandLineOption lookupsOption(QStringLiteral("lookups"), QStringLiteral("Random findItemByGuid count"), QStringLiteral("count"), QStringLiteral("10000"));
    QCommandLineOption outputOption(QStringLiteral("output"), QStringLiteral("Optional JSON output path"), QStringLiteral("path"));
    QCommandLineOption scenarioOption(QStringLiteral("scenario"),
                                      QStringLiteral("full or field-group"),
                                      QStringLiteral("name"), QStringLiteral("full"));
    parser.addOption(projectOption);
    parser.addOption(lookupsOption);
    parser.addOption(outputOption);
    parser.addOption(scenarioOption);
    parser.process(app);

    const QString projectPath = QFileInfo(parser.value(projectOption)).absoluteFilePath();
    if (projectPath.isEmpty() || !QFileInfo::exists(projectPath)) {
        QTextStream(stderr) << "Missing or invalid --project path\n";
        return 2;
    }
    const int lookups = std::max(1, parser.value(lookupsOption).toInt());
    const bool fieldGroupOnly = parser.value(scenarioOption) == QLatin1String("field-group");

    QJsonObject stages;
    PreparedProject prepared = prepareProjectMeasured(projectPath, stages);
    if (!prepared.project) {
        QTextStream(stderr) << "prepareProjectMeasured failed: " << prepared.error << "\n";
        return 1;
    }
    const double prepareProjectMs = stages.value(QStringLiteral("prepare_total_ms")).toDouble();

    auto& pm = ProjectManager::instance();
    QElapsedTimer timer;
    timer.start();
    if (!pm.commitPreparedProject(std::move(prepared))) {
        QTextStream(stderr) << "commitPreparedProject failed\n";
        return 1;
    }
    const double commitPreparedMs = elapsedMs(timer);
    const MemorySnapshot memAfterOpen = currentMemoryMb();

    ProjectData* project = pm.currentProject();
    if (!project) {
        QTextStream(stderr) << "No active project after commit\n";
        return 1;
    }

    std::vector<QUuid> guids;
    for (const ProjectFileBinding* binding : project->allFileBindings()) {
        if (binding && binding->rootItem)
            collectGuids(binding->rootItem.get(), guids);
    }

    QJsonObject fieldGroup;
    double findGuidTotalMs = 0.0;
    double findGuidAvgUs = 0.0;
    int hits = 0;
    uintptr_t checksum = 0;
    double saveAfterPropertyMs = 0.0;
    double saveAfterStructureMs = 0.0;
    if (!fieldGroupOnly) {
        std::mt19937_64 rng(20261215ULL);
        std::uniform_int_distribution<size_t> dist(0, guids.size() - 1);
        std::vector<QUuid> sampleGuids;
        sampleGuids.reserve(static_cast<size_t>(lookups));
        for (int i = 0; i < lookups; ++i)
            sampleGuids.push_back(guids[dist(rng)]);

        timer.restart();
        for (const QUuid& guid : sampleGuids) {
            ProjectItem* item = pm.findItemByGuid(guid);
            if (item) {
                ++hits;
                checksum ^= reinterpret_cast<uintptr_t>(item);
            }
        }
        findGuidTotalMs = elapsedMs(timer);
        findGuidAvgUs = (findGuidTotalMs * 1000.0) / static_cast<double>(lookups);

        ProjectItem* targetSound = findFirstOfType(*project, ProjectItem::Type::Sound);
        if (!targetSound) {
            QTextStream(stderr) << "No Sound item found for property save benchmark\n";
            return 1;
        }
        const uint32_t nextColor = (targetSound->color == 0xFF336699u) ? 0xFF669933u : 0xFF336699u;
        if (!pm.setItemColor(targetSound, nextColor)) {
            QTextStream(stderr) << "Failed to modify Sound property\n";
            return 1;
        }
        timer.restart();
        if (!pm.saveProject()) {
            QTextStream(stderr) << "saveProject failed after property edit\n";
            return 1;
        }
        saveAfterPropertyMs = elapsedMs(timer);

        ProjectItem* targetContainer = findFirstOfType(*project, ProjectItem::Type::Container);
        if (!targetContainer) {
            QTextStream(stderr) << "No Container item found for structural save benchmark\n";
            return 1;
        }
        ProjectItem* created = pm.createItem(targetContainer,
                                             QStringLiteral("ScaleBenchmarkCreatedSound"),
                                             ProjectItem::Type::Sound);
        if (!created) {
            QTextStream(stderr) << "createItem failed for structural save benchmark\n";
            return 1;
        }
        timer.restart();
        if (!pm.saveProject()) {
            QTextStream(stderr) << "saveProject failed after structural edit\n";
            return 1;
        }
        saveAfterStructureMs = elapsedMs(timer);
    }

    const int undoBase = UndoRedoManager::instance().undoStack()->index();
    if (!measureFieldGroupOps(pm, *project, fieldGroup))
        return 1;
    auto& undo = UndoRedoManager::instance();
    while (undo.undoStack()->index() > undoBase) {
        if (!undo.undo())
            break;
    }

    pm.closeProject();

    QJsonObject result;
    result.insert(QStringLiteral("project"), projectPath);
    result.insert(QStringLiteral("configuration"), QStringLiteral(HARKEN_BENCHMARK_CONFIGURATION));
    result.insert(QStringLiteral("object_count"), static_cast<int>(guids.size()));
    result.insert(QStringLiteral("open_stages"), stages);
    result.insert(QStringLiteral("prepare_project_ms"), prepareProjectMs);
    result.insert(QStringLiteral("commit_prepared_ms"), commitPreparedMs);
    result.insert(QStringLiteral("open_total_ms"), prepareProjectMs + commitPreparedMs);
    result.insert(QStringLiteral("rss_after_open_mb"), memAfterOpen.workingSetMb);
    result.insert(QStringLiteral("peak_rss_after_open_mb"), memAfterOpen.peakWorkingSetMb);
    result.insert(QStringLiteral("find_guid_lookups"), lookups);
    result.insert(QStringLiteral("find_guid_hits"), hits);
    result.insert(QStringLiteral("find_guid_checksum"), static_cast<qint64>(checksum));
    result.insert(QStringLiteral("find_guid_total_ms"), findGuidTotalMs);
    result.insert(QStringLiteral("find_guid_avg_us"), findGuidAvgUs);
    if (!fieldGroupOnly) {
        result.insert(QStringLiteral("save_after_property_ms"), saveAfterPropertyMs);
        result.insert(QStringLiteral("save_after_structure_ms"), saveAfterStructureMs);
    }
    for (auto it = fieldGroup.begin(); it != fieldGroup.end(); ++it)
        result.insert(it.key(), it.value());

    const QByteArray payload = QJsonDocument(result).toJson(QJsonDocument::Indented);
    QTextStream(stdout) << QString::fromUtf8(payload);

    const QString outPath = parser.value(outputOption);
    if (!outPath.isEmpty()) {
        QFile outFile(outPath);
        if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QTextStream(stderr) << "Failed to write output file: " << outPath << "\n";
            return 1;
        }
        outFile.write(payload);
    }
    return 0;
}

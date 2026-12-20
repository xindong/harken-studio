#include "Core/EditorBootstrap.h"
#include "Core/FieldGroupDerivedView.h"
#include "Core/IPC/IPCServer.h"
#include "Core/ObjectRegistry.h"
#include "Core/PhysicalFolderOperations.h"
#include "Core/ProjectManager.h"
#include "Core/UndoCommands.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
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

constexpr int kPathResolutions = 1000;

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

    const QString bucket = ItemTypeCatalog::folderNameOf(ItemTypeCatalog::bucketOf(ProjectItem::Type::Variable));
    auto folder = std::make_shared<PhysicalFolder>();
    folder->name = QStringLiteral("ScaleBenchmarkFolder");
    if (!createPhysicalFolder(nullptr, folder, bucket)
        || !renamePhysicalFolder(folder.get(), QStringLiteral("ScaleBenchmarkFolderRenamed"))) {
        QTextStream(stderr) << "Folder rename failed for field group benchmark\n";
        return false;
    }
    timer.restart();
    if (!pm.setItemColor(moving, moving->color == 0xFF336699u ? 0xFF669933u : 0xFF336699u)
        || !refreshFieldGroupDerivedViews(project)) {
        QTextStream(stderr) << "Edit after folder rename failed\n";
        return false;
    }
    const double editAfterFolderRenameMs = elapsedMs(timer);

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
    out.insert(QStringLiteral("edit_after_folder_rename_ms"), editAfterFolderRenameMs);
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

    initializeEditorSingletons();
    auto& pm = ProjectManager::instance();
    QElapsedTimer timer;
    timer.start();
    PreparedProject prepared = ProjectManager::prepareProject(projectPath);
    const double prepareProjectMs = elapsedMs(timer);
    if (!prepared.project) {
        QTextStream(stderr) << "prepareProject failed: " << prepared.error << "\n";
        return 1;
    }
    timer.restart();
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
    double resolvePathTotalMs = 0.0;
    int resolvePathHits = 0;
    double listItemsFirstPageMs = 0.0;
    double searchObjectsFirstMs = 0.0;
    double searchObjectsWarmMs = 0.0;
    int searchObjectsFirstTotal = 0;
    int searchObjectsWarmTotal = 0;
    double queryObjectsMs = 0.0;
    int queryObjectsTotal = 0;
    MemorySnapshot memAfterSearch{};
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

        const auto& registry = project->registry();
        std::vector<std::pair<QString, QUuid>> samplePaths;
        samplePaths.reserve(kPathResolutions);
        for (int i = 0; i < kPathResolutions; ++i) {
            const QUuid guid = guids[dist(rng)];
            samplePaths.emplace_back(registry.path(guid), guid);
        }
        timer.restart();
        for (const auto& [path, guid] : samplePaths) {
            if (registry.resolve(path).guid == guid)
                ++resolvePathHits;
        }
        resolvePathTotalMs = elapsedMs(timer);

        IPCServer server(nullptr);
        server.setProjectManager(&pm);
        timer.restart();
        const QJsonObject listed = server.dispatchCommand(QStringLiteral("list_items"), QJsonObject{});
        listItemsFirstPageMs = elapsedMs(timer);
        if (listed.value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
            QTextStream(stderr) << "list_items failed\n";
            return 1;
        }

        ProjectItem* targetSound = findFirstOfType(*project, ProjectItem::Type::Sound);
        if (!targetSound) {
            QTextStream(stderr) << "No Sound item found for property save benchmark\n";
            return 1;
        }
        const QString soundPrefix = targetSound->name().left(
            std::min<qsizetype>(5, targetSound->name().size()));
        const QJsonObject searchArgs{
            {QStringLiteral("text"), soundPrefix},
            {QStringLiteral("take"), 100}
        };
        timer.restart();
        const QJsonObject searchFirst = server.dispatchCommand(QStringLiteral("search_objects"), searchArgs);
        searchObjectsFirstMs = elapsedMs(timer);
        if (searchFirst.value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
            QTextStream(stderr) << "search_objects (first) failed\n";
            return 1;
        }
        searchObjectsFirstTotal = searchFirst.value(QStringLiteral("result")).toObject()
            .value(QStringLiteral("total")).toInt();

        timer.restart();
        const QJsonObject searchWarm = server.dispatchCommand(QStringLiteral("search_objects"), searchArgs);
        searchObjectsWarmMs = elapsedMs(timer);
        if (searchWarm.value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
            QTextStream(stderr) << "search_objects (warm) failed\n";
            return 1;
        }
        searchObjectsWarmTotal = searchWarm.value(QStringLiteral("result")).toObject()
            .value(QStringLiteral("total")).toInt();
        memAfterSearch = currentMemoryMb();

        const QJsonObject queryArgs{
            {QStringLiteral("types"), QJsonArray{QStringLiteral("Sound")}},
            {QStringLiteral("where"), QJsonArray{QJsonObject{
                {QStringLiteral("field"), QStringLiteral("name")},
                {QStringLiteral("op"), QStringLiteral("starts_with")},
                {QStringLiteral("value"), soundPrefix}
            }}},
            {QStringLiteral("take"), 100}
        };
        timer.restart();
        const QJsonObject queryRes = server.dispatchCommand(QStringLiteral("query_objects"), queryArgs);
        queryObjectsMs = elapsedMs(timer);
        if (queryRes.value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
            QTextStream(stderr) << "query_objects failed\n";
            return 1;
        }
        queryObjectsTotal = queryRes.value(QStringLiteral("result")).toObject()
            .value(QStringLiteral("total")).toInt();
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
        result.insert(QStringLiteral("resolve_path_count"), kPathResolutions);
        result.insert(QStringLiteral("resolve_path_hits"), resolvePathHits);
        result.insert(QStringLiteral("resolve_path_total_ms"), resolvePathTotalMs);
        result.insert(QStringLiteral("list_items_first_page_ms"), listItemsFirstPageMs);
        result.insert(QStringLiteral("search_objects_first_ms"), searchObjectsFirstMs);
        result.insert(QStringLiteral("search_objects_first_total"), searchObjectsFirstTotal);
        result.insert(QStringLiteral("search_objects_warm_ms"), searchObjectsWarmMs);
        result.insert(QStringLiteral("search_objects_warm_total"), searchObjectsWarmTotal);
        result.insert(QStringLiteral("peak_rss_after_search_mb"), memAfterSearch.peakWorkingSetMb);
        result.insert(QStringLiteral("query_objects_ms"), queryObjectsMs);
        result.insert(QStringLiteral("query_objects_total"), queryObjectsTotal);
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

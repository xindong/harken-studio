#include "Support/ProjectPlatformTestUtils.h"
#include "Tooling/Harkenizer/Core/CanonicalPackSetExport.h"
#include "Core/Components/VSelection.h"
#include "Core/ActionManager.h"
#include "Core/AssetPipeline/AssetConverter.h"
#include "Core/AssetPipeline/AssetImporter.h"
#include "Core/AssetPipeline/AssetRegistry.h"
#include "Core/AssetPipeline/PathUtils.h"
#include "Core/Components/VAction.h"
#include "Core/Components/VConversion.h"
#include "Core/Components/VMixNode.h"
#include "Core/Components/VTrack.h"
#include "Core/IPC/IPCServer.h"
#include "Core/MemorySettingsStorage.h"
#include "Core/PackBuildRunner.h"
#include "Core/PlatformContextService.h"
#include "Tooling/Harkenizer/BuildIdentity.h"
#include "Tooling/Harkenizer/Core/PackBuildState.h"
#include "Tooling/Harkenizer/Core/ProjectBuildSnapshot.h"
#include "Tooling/Harkenizer/Core/ProjectPackBuildService.h"
#include "Core/ProjectManager.h"
#include "Tooling/Harkenizer/Core/ProjectPackExporter.h"
#include "Core/RuntimeContentBundleBuilderInternal.h"
#include "Core/UndoCommands.h"

#include "harken_studio_build/PackImage.h"

#include <gtest/gtest.h>
#include <QApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QMap>
#include <QProcess>
#include <QTemporaryDir>
#include <QScopeGuard>

#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>
#endif

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

namespace {
using namespace harken::studio;
namespace Platforms = ProjectPlatformSemantics;

QByteArray bytes(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

QMap<QString, QByteArray> directoryContents(const QString& root, const QStringList& filters = {})
{
    QMap<QString, QByteArray> result;
    QDirIterator files(root, filters, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const QString path = files.next();
        const QString relative = QDir(root).relativeFilePath(path);
        if (!relative.startsWith(QStringLiteral(".cache/")))
            result.insert(relative, bytes(path));
    }
    return result;
}

struct StudioCliResult
{
    bool finished = false;
    int exitCode = -1;
    QByteArray output;
    QByteArray error;
};

StudioCliResult runStudioCli(const QStringList& arguments)
{
    QProcess process;
    process.start(QString::fromUtf8(HARKEN_STUDIO_CLI_PATH), arguments);
    const bool finished = process.waitForStarted(10000) && process.waitForFinished(60000);
    if (!finished) {
        process.kill();
        process.waitForFinished(1000);
    }
    return {finished && process.exitStatus() == QProcess::NormalExit, process.exitCode(),
        process.readAllStandardOutput(), process.readAllStandardError()};
}

#ifdef Q_OS_WIN
TEST(RuntimeContentBundleActivation, SharingLockPreservesDirectories)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString source = directory.filePath(QStringLiteral("staged"));
    const QString target = directory.filePath(QStringLiteral("Bundles/candidate"));
    ASSERT_TRUE(QDir().mkpath(source));
    ASSERT_TRUE(QDir().mkpath(QFileInfo(target).absolutePath()));
    const QString sourceFile = QDir(source).filePath(QStringLiteral("content.bytes"));
    {
        QFile file(sourceFile);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        ASSERT_EQ(file.write("captured content"), 16);
    }
    const QString nativeSourceFile = QDir::toNativeSeparators(sourceFile);
    HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(nativeSourceFile.utf16()), GENERIC_READ,
        0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(handle, INVALID_HANDLE_VALUE);
    const auto closeHandle = qScopeGuard([&]() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    });
    QString error;
    EXPECT_FALSE(activateRuntimeContentBundleDirectory(source, target, &error));
    EXPECT_TRUE(QFileInfo(source).isDir());
    EXPECT_TRUE(QFileInfo::exists(sourceFile));
    EXPECT_FALSE(QFileInfo::exists(target));

    ASSERT_TRUE(CloseHandle(handle));
    handle = INVALID_HANDLE_VALUE;
    EXPECT_EQ(bytes(sourceFile), QByteArray("captured content"));
    ASSERT_TRUE(activateRuntimeContentBundleDirectory(source, target, &error)) << error.toStdString();
    EXPECT_FALSE(QFileInfo::exists(source));
    EXPECT_EQ(bytes(QDir(target).filePath(QStringLiteral("content.bytes"))), QByteArray("captured content"));
}
#endif

class ProjectPlatformBuild : public testing::Test
{
protected:
    void SetUp() override
    {
        if (!qApp) {
            static int argc = 1;
            static char name[] = "harken_studio_tests";
            static char* argv[] = {name, nullptr};
            static QApplication app(argc, argv);
        }
        if (manager().isProjectOpen()) manager().closeProject();
        PlatformContextService::instance().setStorageForTesting(std::make_unique<MemorySettingsStorage>());
        ASSERT_TRUE(directory.isValid());
        ProjectConfig config;
        config.name = "PlatformBuild";
        config.location = directory.path();
        ASSERT_TRUE(manager().createProject(config));
        ActionManager::instance().clearAllForTesting();
        registerProjectActions(ActionManager::instance(), &manager(), nullptr);
        low = createPlatform("Android_Low");
        high = createPlatform("Android_High");
        ASSERT_FALSE(low.isNull());
        ASSERT_FALSE(high.isNull());
        setRate(low, 22050);
        setRate(high, 44100);
        layer = manager().createItem(nullptr, "MediaLayer", ProjectItem::Type::Layer);
        sound = manager().createItem(layer, "Tone", ProjectItem::Type::Sound);
        action = manager().createItem(nullptr, "PlayTone", ProjectItem::Type::Action);
        ASSERT_NE(sound, nullptr);
        ASSERT_NE(action, nullptr);
        VActionStep step;
        step.targetGuid = sound->guid();
        action->comp<VAction>()->steps.push_back(step);
        source = addAsset(101, 0.3f);
        auto* component = sound->comp<VSound>();
        component->sources.plain.entries = {{QUuid::createUuid(), source.sourceID, {}}};
        component->sources.plain.active = component->sources.plain.entries.front().entryId;
        sound->sourceID = source.sourceID;
        UndoRedoManager::instance().clear();
    }

    void TearDown() override
    {
        QCoreApplication::processEvents();
        UndoRedoManager::instance().clear();
        if (manager().isProjectOpen()) manager().closeProject();
        ActionManager::instance().clearAllForTesting();
    }

    ProjectManager& manager() { return ProjectManager::instance(); }
    ProjectData& project() { return *manager().currentProject(); }
    ActionResult run(const QString& name, const QJsonObject& args)
    {
        return ActionManager::instance().execute(name, args, ActionSource::IPC);
    }
    ProjectPlatformId createPlatform(const QString& name)
    {
        const auto result = run("create_project_platform", {{"name", name}, {"base_platform", "Android"}});
        EXPECT_TRUE(result.success) << result.errorMessage.toStdString();
        return QUuid(result.data.value("platform_id").toString());
    }
    AssetInfo addAsset(uint32_t id, float amplitude)
    {
        AssetInfo asset;
        asset.sourceID = id;
        asset.relativePath = QString::number(id) + ".wav";
        asset.absolutePath = QDir(PathUtils::getAudioSourcesDir(AssetRegistry::instance().projectRoot()))
            .filePath(asset.relativePath);
        std::vector<float> samples(4800 * 2);
        for (size_t i = 0; i < 4800; ++i) {
            samples[i * 2] = amplitude * std::sin(static_cast<float>(i) * 0.07f);
            samples[i * 2 + 1] = amplitude * std::cos(static_cast<float>(i) * 0.13f);
        }
        EXPECT_TRUE(AssetConverter::writeFloatWav(asset.absolutePath, samples, 2, 48000));
        AssetImporter importer;
        asset.metadata = importer.analyzeFile(asset.absolutePath);
        asset.contentHash = AssetImporter::computeContentHash(asset.absolutePath);
        EXPECT_TRUE(AssetRegistry::instance().registerAsset(asset));
        AudioSourceData entry;
        entry.sourceID = id;
        entry.relativePath = asset.relativePath;
        project().audioSources.push_back(entry);
        return asset;
    }
    void setRate(ProjectPlatformId id, uint32_t rate)
    {
        auto* item = manager().createItem(nullptr, QStringLiteral("Rate%1").arg(rate), ProjectItem::Type::Conversion);
        ASSERT_NE(item, nullptr);
        item->comp<VConversion>()->config.rules = {{std::nullopt, rate}};
        item->touch();
        ASSERT_TRUE(manager().setDefaultConversion(id, item->guid()));
    }
    ProjectPackExporter::ExportResult exportPlatform(ProjectPlatformId id, const QString& path,
        std::vector<ProjectPackExporter::PackBuildRecord>& records)
    {
        ProjectPackExporter exporter;
        ProjectPackExporter::ExportOptions options;
        options.platform = Platforms::idString(id);
        return exporter.ExportAllPacks(project(), path, options, &records);
    }
    QString contentPath(const std::vector<ProjectPackExporter::PackBuildRecord>& records)
    {
        for (const auto& record : records)
            if (record.objectGuid == action->guid()) return record.outputPath;
        return {};
    }

    // A Pack holds every Action its own Action posts, so this grows the Pack of `owner`.
    ProjectItem* postAnotherAction(ProjectItem* owner)
    {
        auto& steps = owner->comp<VAction>()->steps;
        auto* posted = manager().createItem(nullptr, QStringLiteral("Posted%1").arg(steps.size()), ProjectItem::Type::Action);
        VActionStep play;
        play.targetGuid = sound->guid();
        posted->comp<VAction>()->steps.push_back(play);
        VActionStep post;
        post.type = VActionStep::Type::PostAction;
        post.targetGuid = posted->guid();
        steps.push_back(post);
        return posted;
    }

    QMap<QString, QByteArray> publicationBytes(const QString& path, ProjectPlatformId id)
    {
        QJsonArray rows;
        QStringList files;
        QString error;
        EXPECT_TRUE(ReadPackPublication(path, project().projectId, Platforms::idString(id),
            &rows, &files, &error)) << error.toStdString();
        QMap<QString, QByteArray> result;
        for (const auto& file : files) result.insert(file, bytes(QDir(path).filePath(file)));
        return result;
    }

    QTemporaryDir directory;
    ProjectPlatformId low, high;
    ProjectItem* layer = nullptr;
    ProjectItem* sound = nullptr;
    ProjectItem* action = nullptr;
    AssetInfo source;
};

TEST_F(ProjectPlatformBuild, LeasedProjectBuildsAfterTheActiveProjectCloses)
{
    ASSERT_TRUE(manager().saveProject());
    const auto projectLease = manager().currentProjectLease();
    const auto snapshot = ProjectBuildSnapshot::capture(*projectLease);
    ASSERT_TRUE(snapshot);
    const auto oldActionGuid = action->guid();
    ASSERT_TRUE(manager().closeProject());
    sound = nullptr;
    action = nullptr;
    ProjectPackExporter exporter;
    ProjectPackExporter::ExportOptions options;
    options.platform = Platforms::idString(low);
    options.snapshot = snapshot;
    std::vector<ProjectPackExporter::PackBuildRecord> records;
    const auto result = exporter.ExportAllPacks(snapshot->project, directory.filePath("Closed"), options, &records);
    ASSERT_TRUE(result.success) << result.error.toStdString();
    const auto record = std::find_if(records.begin(), records.end(), [oldActionGuid](const auto& value) {
        return value.objectGuid == oldActionGuid;
    });
    ASSERT_NE(record, records.end());
    const auto content = bytes(record->outputPath);
    harken::studio::build::PackCanonicalImage image;
    ASSERT_EQ(harken::studio::build::kPackOk, harken::studio::build::ParsePackCanonicalImage(
        reinterpret_cast<const uint8_t*>(content.constData()), content.size(), &image));
    EXPECT_FALSE(image.media.empty());
    QCoreApplication::processEvents();
}

TEST_F(ProjectPlatformBuild, IndependentBuildMatchesSavedProjectPublication)
{
    project().buildExportProjectData = true;
    project().buildExportPackMetadata = true;
    ASSERT_TRUE(manager().saveProject());
    const auto snapshot = ProjectBuildSnapshot::capture(project());
    ASSERT_TRUE(snapshot);
    const QString projectPath = project().projectPath;
    const QString projectRoot = QFileInfo(projectPath).absolutePath();
    const QString referenceRoot = directory.filePath("Reference");
    const QString consoleRoot = directory.filePath("Console");
    const QStringList platforms{Platforms::idString(low), Platforms::idString(high)};
    QMap<QString, QJsonArray> outputs;
    ProjectPackExporter exporter;
    for (const auto& id : platforms) {
        ProjectPackExporter::ExportOptions options;
        options.platform = id;
        options.snapshot = snapshot;
        const auto* definition = Platforms::find(snapshot->project.platforms, QUuid(id));
        ASSERT_NE(definition, nullptr);
        const auto result = exporter.ExportAllPacks(snapshot->project,
            ProjectPackExporter::platformOutputDir(referenceRoot, *definition), options);
        ASSERT_TRUE(result.success) << result.error.toStdString();
        outputs.insert(id, result.outputs);
    }
    const auto finalization = ProjectPackExporter::FinalizePackExport(
        referenceRoot, snapshot->project, platforms, false, outputs);
    ASSERT_TRUE(finalization.success) << finalization.error.toStdString();
    const auto reference = directoryContents(referenceRoot, {"*.bytes", "*.json"});
    ASSERT_GE(reference.size(), 9);
    ASSERT_TRUE(reference.contains(QStringLiteral("Project.json")));
    ASSERT_TRUE(manager().closeProject());
    const auto saved = directoryContents(projectRoot);

    const auto targets = runStudioCli({"list-targets", "--project", projectPath, "--json"});
    ASSERT_TRUE(targets.finished) << targets.error.toStdString();
    ASSERT_EQ(targets.exitCode, 0) << targets.error.toStdString();
    QJsonParseError parseError;
    const auto targetDocument = QJsonDocument::fromJson(targets.output, &parseError);
    ASSERT_EQ(parseError.error, QJsonParseError::NoError) << targets.output.toStdString();
    ASSERT_TRUE(targetDocument.isObject());
    EXPECT_TRUE(targets.output.contains(platforms.front().toUtf8()));
    EXPECT_TRUE(targets.output.contains(platforms.back().toUtf8()));
    EXPECT_EQ(directoryContents(projectRoot), saved);

    QStringList arguments{"build", "--project", projectPath, "--all", "--clean-redundant", "off",
        "--platform-id", platforms.front(), "--platform-id", platforms.back(), "--output", consoleRoot};
    for (const bool force : {false, false, true}) {
        auto current = arguments;
        if (force) current.append("--force");
        const auto result = runStudioCli(current);
        ASSERT_TRUE(result.finished) << result.error.toStdString();
        ASSERT_EQ(result.exitCode, 0) << result.error.toStdString() << result.output.toStdString();
        EXPECT_EQ(directoryContents(consoleRoot, {"*.bytes", "*.json"}), reference);
        EXPECT_EQ(directoryContents(projectRoot), saved);
    }
}

TEST_F(ProjectPlatformBuild, IndependentBuildRejectsUnavailableInputsWithoutChangingPublication)
{
    ASSERT_TRUE(manager().saveProject());
    const QString projectPath = project().projectPath;
    const QString projectRoot = QFileInfo(projectPath).absolutePath();
    const QString outputRoot = directory.filePath("ConsoleRejected");
    const QStringList arguments{"build", "--project", projectPath, "--all", "--clean-redundant", "off",
        "--platform-id", Platforms::idString(low), "--output", outputRoot};
    const auto saved = directoryContents(projectRoot);
    const auto occupied = runStudioCli(arguments);
    ASSERT_TRUE(occupied.finished) << occupied.error.toStdString();
    EXPECT_EQ(occupied.exitCode, 1) << occupied.output.toStdString();
    EXPECT_FALSE(QFileInfo::exists(outputRoot));
    EXPECT_EQ(directoryContents(projectRoot), saved);
    ASSERT_TRUE(manager().closeProject());

    const auto incomplete = runStudioCli({"build", "--project", projectPath});
    ASSERT_TRUE(incomplete.finished) << incomplete.error.toStdString();
    EXPECT_EQ(incomplete.exitCode, 2);
    EXPECT_FALSE(QFileInfo::exists(outputRoot));

    QString error;
    const auto lock = ProjectPackExporter::LockPackOutputRoot(outputRoot, &error);
    ASSERT_TRUE(lock) << error.toStdString();
    const auto original = directoryContents(outputRoot);
    const auto competing = runStudioCli(arguments);
    ASSERT_TRUE(competing.finished) << competing.error.toStdString();
    EXPECT_EQ(competing.exitCode, 1) << competing.output.toStdString();
    EXPECT_EQ(directoryContents(outputRoot), original);
    EXPECT_EQ(directoryContents(projectRoot), saved);
}

TEST_F(ProjectPlatformBuild, BuildingPreservesAuthoredComponentsAndParentAliases)
{
    auto* track = manager().createItem(layer, "Track", ProjectItem::Type::Track);
    ASSERT_NE(track, nullptr);
    auto* container = manager().createItem(track, "Container", ProjectItem::Type::Container);
    ASSERT_NE(container, nullptr);
    auto* child = manager().createItem(container, "Child", ProjectItem::Type::Sound);
    ASSERT_NE(child, nullptr);
    child->comp<VSound>()->sources = sound->comp<VSound>()->sources;
    PlatformOverrideLedgerV1 ledger;
    ASSERT_TRUE(ledger.ensure(low)->properties.setValue(
        harkenplayableproperties::PlayablePropertyIdV1::Volume, -6.0f));
    sound->platformOverrides = ledger;
    auto& random = container->comp<harken::studio::VSelection>()->selections.random;
    EXPECT_TRUE(random.shared.setOccurrenceRows({{child->guid(), 0, 50}}));
    random.platforms[low] = random.shared;
    random.platforms[low].entries.front().occurrences.front().weight = 25;
    const auto selectionsJson = container->comp<harken::studio::VSelection>()->selections.toJson();
    Clip clip;
    clip.clipGuid = QUuid::createUuid();
    clip.targetGuid = container->guid();
    clip.duration = 4800;
    clip.platformOverrides = ledger;
    track->comp<VTrack>()->clips.items.push_back(clip);
    const auto trackJson = track->comp<VTrack>()->toJson();
    const auto soundJson = sound->comp<VSound>()->toJson();
    const auto snapshot = ProjectBuildSnapshot::capture(project());
    ASSERT_TRUE(snapshot);
    ProjectPackExporter exporter;
    ProjectPackExporter::ExportOptions options;
    options.platform = Platforms::idString(low);
    options.snapshot = snapshot;
    const auto result = exporter.ExportAllPacks(project(), directory.filePath("ReadOnly"), options);
    ASSERT_TRUE(result.success) << result.error.toStdString();
    for (const auto* item : {sound, track, container, child}) {
        const auto* parent = item == child ? container : item == container ? track : layer;
        EXPECT_EQ(item->parent(), parent);
        EXPECT_TRUE(std::any_of(parent->children().begin(), parent->children().end(),
            [item](const auto& child) { return child.get() == item; }));
    }
    EXPECT_EQ(sound->comp<VSound>()->hostItem(), sound);
    EXPECT_EQ(sound->comp<VMixNode>()->hostItem(), sound);
    EXPECT_EQ(sound->platformOverrides, ledger);
    EXPECT_EQ(sound->comp<VSound>()->toJson(), soundJson);
    EXPECT_EQ(track->comp<VTrack>()->toJson(), trackJson);
    EXPECT_EQ(container->comp<harken::studio::VSelection>()->selections.toJson(), selectionsJson);
}

TEST_F(ProjectPlatformBuild, CancelTargetsOnlyTheRequestedRun)
{
    IPCServer server(nullptr);
    server.setProjectManager(&manager());
    server.setAppState(IPCServer::AppState::Ready);

    ProjectPackBuildService::Request editorRequest;
    editorRequest.outputRoot = directory.filePath("EditorDelivery");
    editorRequest.platforms = {Platforms::idString(low)};
    editorRequest.options.snapshot = ProjectBuildSnapshot::capture(project());
    const quint64 editorRunId = PackBuildRunner::instance().start(
        std::move(editorRequest), PackBuildRunner::Origin::Editor, manager());
    ASSERT_NE(editorRunId, 0u);
    server.waitForPendingOperations();
    const auto editorStatus = server.dispatchCommand("get_pack_build_status", {}).value("result").toObject();
    EXPECT_EQ(editorStatus.value("origin"), QStringLiteral("editor"));
    EXPECT_EQ(editorStatus.value("state"), QStringLiteral("succeeded"));

    const auto start = [&] {
        return server.dispatchCommand("export_pack", {{"output_path", directory.filePath("Delivery")},
            {"platform_id", Platforms::idString(low)}, {"force", true}}).value("result").toObject();
    };
    const auto first = start();
    ASSERT_TRUE(first.contains("run_id"));
    server.waitForPendingOperations();
    const auto second = start();
    ASSERT_TRUE(second.contains("run_id"));
    ASSERT_NE(first.value("run_id"), second.value("run_id"));
    const auto previous = first.value("operation").toObject().value("cancel_args").toObject();
    EXPECT_EQ(server.dispatchCommand("cancel_pack_build", previous).value("result").toObject().value("state"),
              QStringLiteral("succeeded"));
    EXPECT_EQ(server.dispatchCommand("cancel_pack_build", {{"run_id", "18446744073709551615"}}).value("code"),
              QStringLiteral("RUN_NOT_FOUND"));
    EXPECT_EQ(server.dispatchCommand("cancel_pack_build", {}).value("code"), QStringLiteral("INVALID_ARGUMENTS"));
    server.waitForPendingOperations();
    const auto status = server.dispatchCommand("get_pack_build_status",
        {{"run_id", second.value("run_id")}}).value("result").toObject();
    EXPECT_EQ(status.value("origin"), QStringLiteral("command"));
    EXPECT_EQ(status.value("state"), QStringLiteral("succeeded"));
    EXPECT_EQ(server.dispatchCommand("get_pack_build_status", previous).value("code"), QStringLiteral("RUN_NOT_FOUND"));

    ASSERT_TRUE(manager().closeProject());
    EXPECT_EQ(server.dispatchCommand("get_pack_build_status", {}).value("result").toObject().value("state"),
              QString());
    EXPECT_EQ(server.dispatchCommand("get_pack_build_status", {{"run_id", second.value("run_id")}}).value("code"),
              QStringLiteral("RUN_NOT_FOUND"));
}

TEST_F(ProjectPlatformBuild, BlockedOutputsLeaveEveryPlatformAndCleanupTargetUntouched)
{
    const QDir root(directory.filePath("Delivery"));
    ProjectPackBuildService::Request request;
    request.outputRoot = root.path();
    request.platforms = {Platforms::idString(low), Platforms::idString(high)};
    request.options.snapshot = ProjectBuildSnapshot::capture(project());
    request.options.cleanRedundantExports = true;
    request.options.forceReexport = true;
    ASSERT_TRUE(ProjectPackBuildService::run(request).allPlatformsSucceeded);
    const auto pack = root.filePath("Android_High/PlayTone.bytes");
    const auto obsolete = root.filePath("Android_Low/Obsolete.bytes");
    ASSERT_TRUE(QFile::copy(pack, obsolete));
    ASSERT_TRUE(QFile::remove(root.filePath("Android_Low/Init.json")));
    const auto occupied = root.filePath("Android_High/Init.json");
    ASSERT_TRUE(QFile::remove(occupied));
    ASSERT_TRUE(QDir().mkpath(occupied));
    const auto before = directoryContents(root.path());
    const auto permissions = QFile::permissions(pack);
    const auto restore = qScopeGuard([&] {
        QFile::setPermissions(pack, permissions);
        QFile::setPermissions(obsolete, permissions);
    });
    for (const auto& path : {pack, obsolete})
        ASSERT_TRUE(QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::ReadUser));
    const auto blocked = ProjectPackBuildService::run(request);
    EXPECT_FALSE(blocked.allPlatformsSucceeded);
    QSet<QString> paths;
    for (const auto& entry : blocked.blockedPaths) {
        EXPECT_FALSE(entry.toObject().value("reason").toString().isEmpty());
        paths.insert(entry.toObject().value("path").toString());
    }
    EXPECT_EQ(paths, (QSet<QString>{QDir::cleanPath(pack), QDir::cleanPath(obsolete), QDir::cleanPath(occupied)}));
    EXPECT_EQ(directoryContents(root.path()), before);

    IPCServer server(nullptr);
    server.setProjectManager(&manager());
    server.setAppState(IPCServer::AppState::Ready);
    const auto started = server.dispatchCommand("export_pack", {
        {"output_path", root.path()},
        {"platform_ids", QJsonArray{Platforms::idString(low), Platforms::idString(high)}},
        {"force", true}, {"clean_redundant", true}}).value("result").toObject();
    ASSERT_TRUE(started.contains("run_id"));
    server.waitForPendingOperations();
    const auto status = server.dispatchCommand("get_pack_build_status",
        {{"run_id", started.value("run_id")}}).value("result").toObject();
    EXPECT_EQ(status.value("state"), QStringLiteral("failed"));
    const auto finalResult = status.value("result").toObject();
    EXPECT_EQ(finalResult.value("code"), QStringLiteral("OUTPUT_NOT_WRITABLE"));
    QSet<QString> commandPaths;
    for (const auto& entry : finalResult.value("result").toObject().value("blocked_paths").toArray())
        commandPaths.insert(entry.toObject().value("path").toString());
    EXPECT_EQ(commandPaths, paths);
    EXPECT_EQ(directoryContents(root.path()), before);
}

TEST_F(ProjectPlatformBuild, PreflightCoversEveryDiskMutation)
{
    const QDir root(directory.filePath("Delivery"));
    const QDir waveforms(directory.filePath("Waveforms"));
    project().buildExportProjectData = true;
    project().buildExportWaveforms = true;
    project().buildWaveformOutputDir = waveforms.path();

    ProjectPackBuildService::Request request;
    request.outputRoot = root.path();
    request.platforms = {Platforms::idString(low), Platforms::idString(high)};
    request.options.snapshot = ProjectBuildSnapshot::capture(project());
    request.options.cleanRedundantExports = true;
    request.options.forceReexport = true;
    ASSERT_TRUE(ProjectPackBuildService::run(request).allPlatformsSucceeded);

    const QString obsolete = root.filePath("Android_Low/Obsolete.bytes");
    ASSERT_TRUE(QFile::copy(root.filePath("Android_Low/PlayTone.bytes"), obsolete));
    ASSERT_TRUE(QFile::remove(root.filePath("Android_High/Init.json")));

    const auto beforeOutput = directoryContents(root.path());
    const auto beforeWaveforms = directoryContents(waveforms.path());

    std::shared_ptr<const PackOutputApproval> approval;
    {
        auto preflightOptions = request.options;
        preflightOptions.buildContext = ProjectPackExporter::createBuildContext(project());
        preflightOptions.packBuildState = std::make_shared<PackBuildState>(
            preflightOptions.snapshot, QByteArray(Harkenizer::projectBuildIdentity()));
        const auto cleanupScope = preflightOptions.packBuildState->redundantExportScope(root.path(), request.platforms);
        preflightOptions.cleanRedundantExports = false;
        const auto preflight = PreflightPackOutputs(
            root.path(), project(), request.platforms, preflightOptions, cleanupScope, {});
        ASSERT_TRUE(preflight.blockedPaths.isEmpty()) << preflight.error.toStdString();
        approval = preflight.approval;
    }
    ASSERT_TRUE(approval != nullptr);

    const auto built = ProjectPackBuildService::run(request);
    ASSERT_TRUE(built.allPlatformsSucceeded) << built.preflightError.toStdString();
    ASSERT_TRUE(built.finalizationResult.success) << built.finalizationResult.error.toStdString();

    const auto afterOutput = directoryContents(root.path());
    const auto afterWaveforms = directoryContents(waveforms.path());
    const auto checkMutations = [&](const QDir& base, const QMap<QString, QByteArray>& before,
                                    const QMap<QString, QByteArray>& after) {
        for (auto it = after.cbegin(); it != after.cend(); ++it) {
            if (it.key().endsWith(QStringLiteral(".lock"))) continue;
            if (!before.contains(it.key()) || before.value(it.key()) != it.value()) {
                const QString full = base.filePath(it.key());
                EXPECT_TRUE(approval->allowsWrite(full)) << full.toStdString();
            }
        }
        for (auto it = before.cbegin(); it != before.cend(); ++it) {
            if (it.key().endsWith(QStringLiteral(".lock"))) continue;
            if (!after.contains(it.key())) {
                const QString full = base.filePath(it.key());
                EXPECT_TRUE(approval->allowsRemove(full)) << full.toStdString();
            }
        }
    };
    checkMutations(root, beforeOutput, afterOutput);
    checkMutations(waveforms, beforeWaveforms, afterWaveforms);
}

TEST_F(ProjectPlatformBuild, MetadataTogglePreservesReadOnlyBinaryPacks)
{
    const QDir root(directory.filePath("Delivery"));
    project().buildExportPackMetadata = false;
    ProjectPackBuildService::Request request;
    request.outputRoot = root.path();
    request.platforms = {Platforms::idString(low)};
    request.options.snapshot = ProjectBuildSnapshot::capture(project());
    ASSERT_TRUE(ProjectPackBuildService::run(request).allPlatformsSucceeded);

    const QString initBytes = root.filePath("Android_Low/Init.bytes");
    const QString packBytes = root.filePath("Android_Low/PlayTone.bytes");
    const QByteArray initBefore = bytes(initBytes);
    const QByteArray packBefore = bytes(packBytes);
    const auto initPerms = QFile::permissions(initBytes);
    const auto packPerms = QFile::permissions(packBytes);
    const auto restore = qScopeGuard([&] {
        QFile::setPermissions(initBytes, initPerms);
        QFile::setPermissions(packBytes, packPerms);
    });
    ASSERT_TRUE(QFile::setPermissions(initBytes, QFileDevice::ReadOwner | QFileDevice::ReadUser));
    ASSERT_TRUE(QFile::setPermissions(packBytes, QFileDevice::ReadOwner | QFileDevice::ReadUser));

    project().buildExportPackMetadata = true;
    request.options.snapshot = ProjectBuildSnapshot::capture(project());
    const auto updated = ProjectPackBuildService::run(request);
    EXPECT_TRUE(updated.allPlatformsSucceeded) << updated.preflightError.toStdString();
    EXPECT_TRUE(updated.blockedPaths.isEmpty());
    EXPECT_EQ(bytes(initBytes), initBefore);
    EXPECT_EQ(bytes(packBytes), packBefore);
    const QJsonObject sidecar = QJsonDocument::fromJson(bytes(root.filePath("Android_Low/PlayTone.json"))).object();
    EXPECT_TRUE(sidecar.contains(QStringLiteral("metadata")));
}

TEST_F(ProjectPlatformBuild, WaveformDirOccupiedBlocksBuildEvenWithoutMedia)
{
    action->comp<VAction>()->steps.clear();
    action->touch();
    const QString blockedWaveforms = directory.filePath("occupied-waveforms");
    {
        QFile occupied(blockedWaveforms);
        ASSERT_TRUE(occupied.open(QIODevice::WriteOnly));
        ASSERT_EQ(occupied.write("occupied"), 8);
    }
    project().buildExportWaveforms = true;
    project().buildWaveformOutputDir = blockedWaveforms;

    const QDir root(directory.filePath("Delivery"));
    ProjectPackBuildService::Request request;
    request.outputRoot = root.path();
    request.platforms = {Platforms::idString(low)};
    request.options.snapshot = ProjectBuildSnapshot::capture(project());
    const auto blocked = ProjectPackBuildService::run(request);
    EXPECT_FALSE(blocked.allPlatformsSucceeded);
    EXPECT_FALSE(blocked.blockedPaths.isEmpty());
    EXPECT_FALSE(QFileInfo::exists(root.filePath("Android_Low/Init.bytes")));
    EXPECT_EQ(bytes(blockedWaveforms), QByteArray("occupied"));
}

TEST_F(ProjectPlatformBuild, CapacityGrowthPreflightsAndApprovesUnaffectedPackRewrites)
{
    auto* growAction = manager().createItem(nullptr, QStringLiteral("PlayGrow"), ProjectItem::Type::Action);
    ASSERT_NE(growAction, nullptr);
    postAnotherAction(growAction);

    const QDir root(directory.filePath("Delivery"));
    ProjectPackBuildService::Request request;
    request.outputRoot = root.path();
    request.platforms = {Platforms::idString(low)};
    request.options.snapshot = ProjectBuildSnapshot::capture(project());
    ASSERT_TRUE(ProjectPackBuildService::run(request).allPlatformsSucceeded);

    // Exceed default maxActionDefinitions (64) in PlayGrow so harmonizePublicationCapacity
    // must rewrite the otherwise untouched PlayTone.bytes pack as well.
    while (growAction->comp<VAction>()->steps.size() < 64) postAnotherAction(growAction);
    request.options.snapshot = ProjectBuildSnapshot::capture(project());

    const QString untouchedPack = root.filePath("Android_Low/PlayTone.bytes");
    const auto before = directoryContents(root.path());
    const auto perms = QFile::permissions(untouchedPack);
    const auto restore = qScopeGuard([&] { QFile::setPermissions(untouchedPack, perms); });
    ASSERT_TRUE(QFile::setPermissions(untouchedPack, QFileDevice::ReadOwner | QFileDevice::ReadUser));

    const auto blocked = ProjectPackBuildService::run(request);
    EXPECT_FALSE(blocked.allPlatformsSucceeded);
    QSet<QString> blockedSet;
    for (const auto& item : blocked.blockedPaths)
        blockedSet.insert(QDir::cleanPath(item.toObject().value("path").toString()));
    EXPECT_TRUE(blockedSet.contains(QDir::cleanPath(untouchedPack))) << blocked.preflightError.toStdString();
    EXPECT_EQ(directoryContents(root.path()), before);

    ASSERT_TRUE(QFile::setPermissions(untouchedPack, perms));
    const auto rebuilt = ProjectPackBuildService::run(request);
    ASSERT_TRUE(rebuilt.allPlatformsSucceeded)
        << rebuilt.preflightError.toStdString()
        << (rebuilt.platforms.empty() ? "" : rebuilt.platforms.front().result.error.toStdString());
}

TEST_F(ProjectPlatformBuild, BusVolumeChangePreflightsAndUpdatesContentPacks)
{
    const QDir root(directory.filePath("Delivery"));
    ProjectPackBuildService::Request request;
    request.outputRoot = root.path();
    request.platforms = {Platforms::idString(low)};
    request.options.snapshot = ProjectBuildSnapshot::capture(project());
    ASSERT_TRUE(ProjectPackBuildService::run(request).allPlatformsSucceeded);

    auto* master = project().busses().front().rootItem.get();
    ASSERT_NE(master, nullptr);
    master->comp<VMixNode>()->volume = -6.0f;
    master->playablePropertyPresence.Set(harkenplayableproperties::PlayablePropertyIdV1::Volume);
    request.options.snapshot = ProjectBuildSnapshot::capture(project());

    const QString contentPack = root.filePath("Android_Low/PlayTone.bytes");
    const auto before = directoryContents(root.path());
    const auto perms = QFile::permissions(contentPack);
    const auto restore = qScopeGuard([&] { QFile::setPermissions(contentPack, perms); });
    ASSERT_TRUE(QFile::setPermissions(contentPack, QFileDevice::ReadOwner | QFileDevice::ReadUser));

    const auto blocked = ProjectPackBuildService::run(request);
    EXPECT_FALSE(blocked.allPlatformsSucceeded);
    QSet<QString> blockedSet;
    for (const auto& item : blocked.blockedPaths)
        blockedSet.insert(QDir::cleanPath(item.toObject().value("path").toString()));
    EXPECT_TRUE(blockedSet.contains(QDir::cleanPath(contentPack))) << blocked.preflightError.toStdString();
    EXPECT_EQ(directoryContents(root.path()), before);

    ASSERT_TRUE(QFile::setPermissions(contentPack, perms));
    const auto rebuilt = ProjectPackBuildService::run(request);
    ASSERT_TRUE(rebuilt.allPlatformsSucceeded)
        << rebuilt.preflightError.toStdString()
        << (rebuilt.platforms.empty() ? "" : rebuilt.platforms.front().result.error.toStdString());
}

TEST_F(ProjectPlatformBuild, ProtectedWaveformDirBlocksBeforeAnyPlatformWrites)
{
    const QString protectedDir = QDir(PathUtils::getAudioSourcesDir(
        QFileInfo(project().projectPath).absolutePath())).filePath("Waveforms");
    project().buildExportWaveforms = true;
    project().buildWaveformOutputDir = protectedDir;

    const QDir root(directory.filePath("Delivery"));
    ProjectPackBuildService::Request request;
    request.outputRoot = root.path();
    request.platforms = {Platforms::idString(low)};
    request.options.snapshot = ProjectBuildSnapshot::capture(project());
    const auto blocked = ProjectPackBuildService::run(request);
    EXPECT_FALSE(blocked.allPlatformsSucceeded);
    EXPECT_FALSE(blocked.blockedPaths.isEmpty());
    EXPECT_FALSE(QFileInfo::exists(root.filePath("Android_Low/Init.bytes")));
}

TEST_F(ProjectPlatformBuild, BusyWaveformLockDuringPreflightDoesNotFailFinalization)
{
    const QString waveformDir = directory.filePath("Waveforms");
    project().buildExportWaveforms = true;
    project().buildWaveformOutputDir = waveformDir;

    const QDir root(directory.filePath("Delivery"));
    ProjectPackBuildService::Request request;
    request.outputRoot = root.path();
    request.platforms = {Platforms::idString(low)};
    request.options.cleanRedundantExports = true;
    request.options.snapshot = ProjectBuildSnapshot::capture(project());
    ASSERT_TRUE(ProjectPackBuildService::run(request).allPlatformsSucceeded);

    // Disable waveform export so the previously written .vkd becomes a redundant cleanup candidate.
    // Hold the waveform lock during preflight, then release it once preflight completes.
    project().buildExportWaveforms = false;
    request.options.snapshot = ProjectBuildSnapshot::capture(project());
    auto lock = std::make_unique<QLockFile>(QDir(waveformDir).filePath(QStringLiteral(".harken-waveforms.lock")));
    lock->setStaleLockTime(0);
    ASSERT_TRUE(lock->tryLock());
    request.preflightFinished = [&] { lock.reset(); };

    const auto built = ProjectPackBuildService::run(request);
    ASSERT_TRUE(built.allPlatformsSucceeded)
        << built.preflightError.toStdString()
        << (built.platforms.empty() ? "" : built.platforms.front().result.error.toStdString());
    EXPECT_TRUE(built.finalizationResult.success) << built.finalizationResult.error.toStdString();
}

TEST_F(ProjectPlatformBuild, ShrunkPackPreviousCapacityMergesDuringPreflight)
{
    auto* growAction = manager().createItem(nullptr, QStringLiteral("PlayShrink"), ProjectItem::Type::Action);
    ASSERT_NE(growAction, nullptr);
    postAnotherAction(growAction);

    const QDir root(directory.filePath("Delivery"));
    ProjectPackBuildService::Request fullReq;
    fullReq.outputRoot = root.path();
    fullReq.platforms = {Platforms::idString(low)};
    fullReq.options.snapshot = ProjectBuildSnapshot::capture(project());
    ASSERT_TRUE(ProjectPackBuildService::run(fullReq).allPlatformsSucceeded);

    // Save the 64-capacity PlayTone pack, then grow PlayShrink via updateSelectedOnly so its authored orders
    // stay disjoint from PlayTone while PlayShrink.bytes on disk grows to capacity 128.
    const QString toneBytesPath = root.filePath("Android_Low/PlayTone.bytes");
    const QString toneJsonPath = root.filePath("Android_Low/PlayTone.json");
    const QByteArray smallToneBytes = bytes(toneBytesPath);
    const QByteArray smallToneJson = bytes(toneJsonPath);
    std::vector<ProjectItem*> extras;
    while (growAction->comp<VAction>()->steps.size() < 64) extras.push_back(postAnotherAction(growAction));
    ProjectPackBuildService::Request growReq;
    growReq.outputRoot = root.path();
    growReq.platforms = {Platforms::idString(low)};
    growReq.options.updateSelectedOnly = true;
    growReq.options.onlyUnits = {QStringLiteral("PlayShrink")};
    growReq.options.snapshot = ProjectBuildSnapshot::capture(project());
    ASSERT_TRUE(ProjectPackBuildService::run(growReq).allPlatformsSucceeded);

    // Simulate a partial-failure disk state: PlayShrink.bytes has capacity 128 while PlayTone still has 64.
    const auto restoreFile = [](const QString& path, const QByteArray& content) {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_EQ(f.write(content), content.size());
    };
    ASSERT_NO_FATAL_FAILURE(restoreFile(toneBytesPath, smallToneBytes));
    ASSERT_NO_FATAL_FAILURE(restoreFile(toneJsonPath, smallToneJson));
    // Shrink PlayShrink back to one posted Action and run updateSelectedOnly on PlayShrink alone.
    growAction->comp<VAction>()->steps.resize(1);
    for (ProjectItem* extra : extras)
        ASSERT_TRUE(manager().deleteItem(extra));

    ProjectPackBuildService::Request partialReq;
    partialReq.outputRoot = root.path();
    partialReq.platforms = {Platforms::idString(low)};
    partialReq.options.updateSelectedOnly = true;
    partialReq.options.onlyUnits = {QStringLiteral("PlayShrink")};
    partialReq.options.snapshot = ProjectBuildSnapshot::capture(project());

    const auto before = directoryContents(root.path());
    const auto perms = QFile::permissions(toneBytesPath);
    const auto restore = qScopeGuard([&] { QFile::setPermissions(toneBytesPath, perms); });
    ASSERT_TRUE(QFile::setPermissions(toneBytesPath, QFileDevice::ReadOwner | QFileDevice::ReadUser));

    const auto blocked = ProjectPackBuildService::run(partialReq);
    EXPECT_FALSE(blocked.allPlatformsSucceeded);
    QSet<QString> blockedSet;
    for (const auto& item : blocked.blockedPaths)
        blockedSet.insert(QDir::cleanPath(item.toObject().value("path").toString()));
    EXPECT_TRUE(blockedSet.contains(QDir::cleanPath(toneBytesPath))) << blocked.preflightError.toStdString();
    EXPECT_EQ(directoryContents(root.path()), before);

    ASSERT_TRUE(QFile::setPermissions(toneBytesPath, perms));
    const auto rebuilt = ProjectPackBuildService::run(partialReq);
    ASSERT_TRUE(rebuilt.allPlatformsSucceeded)
        << rebuilt.preflightError.toStdString()
        << (rebuilt.platforms.empty() ? "" : rebuilt.platforms.front().result.error.toStdString());
}

#ifdef Q_OS_WIN
TEST_F(ProjectPlatformBuild, RetainedPackSidecarCaseSpellingApprovedOnUpdateSelectedOnly)
{
    auto* secondAction = manager().createItem(nullptr, QStringLiteral("PlaySecond"), ProjectItem::Type::Action);
    ASSERT_NE(secondAction, nullptr);
    VActionStep step;
    step.targetGuid = sound->guid();
    secondAction->comp<VAction>()->steps.push_back(step);

    const QDir root(directory.filePath("Delivery"));
    ProjectPackBuildService::Request fullReq;
    fullReq.outputRoot = root.path();
    fullReq.platforms = {Platforms::idString(low)};
    fullReq.options.snapshot = ProjectBuildSnapshot::capture(project());
    ASSERT_TRUE(ProjectPackBuildService::run(fullReq).allPlatformsSucceeded);

    const QString sidecarUpper = root.filePath("Android_Low/PlayTone.json");
    const QString sidecarLower = root.filePath("Android_Low/playtone.json");
    ASSERT_TRUE(MoveFileExW(
        reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(sidecarUpper).utf16()),
        reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(sidecarLower).utf16()),
        MOVEFILE_REPLACE_EXISTING));

    ProjectPackBuildService::Request partialReq;
    partialReq.outputRoot = root.path();
    partialReq.platforms = {Platforms::idString(low)};
    partialReq.options.updateSelectedOnly = true;
    partialReq.options.onlyUnits = {QStringLiteral("PlaySecond")};
    partialReq.options.snapshot = ProjectBuildSnapshot::capture(project());
    const auto rebuilt = ProjectPackBuildService::run(partialReq);
    ASSERT_TRUE(rebuilt.allPlatformsSucceeded)
        << rebuilt.preflightError.toStdString()
        << (rebuilt.platforms.empty() ? "" : rebuilt.platforms.front().result.error.toStdString());
}
#endif

TEST_F(ProjectPlatformBuild, ObsoletePlatformEmptyDirectoryRemovalIsApproved)
{
    const QDir root(directory.filePath("Delivery"));
    ProjectPackBuildService::Request request;
    request.outputRoot = root.path();
    request.platforms = {Platforms::idString(low), Platforms::idString(high)};
    request.options.cleanRedundantExports = true;
    request.options.snapshot = ProjectBuildSnapshot::capture(project());
    ASSERT_TRUE(ProjectPackBuildService::run(request).allPlatformsSucceeded);
    ASSERT_TRUE(QFileInfo(root.filePath("Android_High")).isDir());

    ASSERT_TRUE(run("delete_project_platform", {{"platform_id", Platforms::idString(high)}}).success);
    request.platforms = {Platforms::idString(low)};
    request.options.snapshot = ProjectBuildSnapshot::capture(project());
    const auto cleaned = ProjectPackBuildService::run(request);
    ASSERT_TRUE(cleaned.allPlatformsSucceeded) << cleaned.preflightError.toStdString();
    ASSERT_TRUE(cleaned.finalizationResult.success) << cleaned.finalizationResult.error.toStdString();
    EXPECT_FALSE(QFileInfo::exists(root.filePath("Android_High")));
}

TEST_F(ProjectPlatformBuild, ChangesElsewhereLeaveAPackAsItIs)
{
    std::vector<std::pair<ProjectItem*, ProjectItem*>> others;
    for (const uint32_t id : {102, 103, 104}) {
        auto* tone = manager().createItem(layer, QStringLiteral("Tone%1").arg(id), ProjectItem::Type::Sound);
        HarkenTest::setSharedSoundSource(*tone, addAsset(id, 0.2f).sourceID);
        auto* play = manager().createItem(nullptr, QStringLiteral("Play%1").arg(id), ProjectItem::Type::Action);
        VActionStep step;
        step.targetGuid = tone->guid();
        play->comp<VAction>()->steps.push_back(step);
        others.emplace_back(tone, play);
    }
    // Losing the lowest id is what used to renumber everything else.
    std::sort(others.begin(), others.end(), [](const auto& a, const auto& b) { return a.first->runtimeId() < b.first->runtimeId(); });
    const auto failures = [&] {
        ProjectPackBuildService::Request request;
        request.outputRoot = directory.filePath("Delivery");
        request.platforms = {Platforms::idString(low)};
        request.options.snapshot = ProjectBuildSnapshot::capture(project());
        const auto built = ProjectPackBuildService::run(request).platforms.front();
        QStringList names;
        for (const auto& record : built.records)
            if (!record.success) names.append(record.packName);
        EXPECT_EQ(built.result.success, names.isEmpty()) << built.result.error.toStdString();
        return names;
    };
    const auto unrelated = [&] {
        return directoryContents(directory.filePath("Delivery"), {"PlayTone.*", others.back().second->name() + ".*"});
    };
    ASSERT_EQ(failures(), QStringList{});
    const auto before = unrelated();
    const auto [tone, play] = others.front();
    play->comp<VAction>()->steps.emplace_back();
    EXPECT_EQ(failures(), QStringList{play->name()});
    EXPECT_EQ(unrelated(), before);
    ASSERT_TRUE(manager().deleteItem(play));
    ASSERT_TRUE(manager().deleteItem(tone));
    EXPECT_EQ(failures(), QStringList{});
    EXPECT_EQ(unrelated(), before);
}

TEST_F(ProjectPlatformBuild, ExportingOneActionGivesTheSamePacksAsExportingAll)
{
    auto* tone = manager().createItem(layer, "Second", ProjectItem::Type::Sound);
    HarkenTest::setSharedSoundSource(*tone, addAsset(102, 0.2f).sourceID);
    auto* play = manager().createItem(nullptr, "PlaySecond", ProjectItem::Type::Action);
    VActionStep step;
    step.targetGuid = tone->guid();
    play->comp<VAction>()->steps.push_back(step);
    IPCServer server(nullptr);
    server.setProjectManager(&manager());
    server.setAppState(IPCServer::AppState::Ready);
    const auto exportPack = [&](const char* folder, const QString& actionName) {
        QJsonObject args{{"output_path", directory.filePath(folder)}, {"platform_id", Platforms::idString(low)}};
        if (!actionName.isEmpty()) args.insert("action_name", actionName);
        EXPECT_TRUE(server.dispatchCommand("export_pack", args).value("result").toObject().contains("run_id"));
        server.waitForPendingOperations();
        const auto status = server.dispatchCommand("get_pack_build_status", {}).value("result").toObject();
        EXPECT_EQ(status.value("state"), QStringLiteral("succeeded"))
            << QJsonDocument(status).toJson(QJsonDocument::Compact).toStdString();
        return directoryContents(directory.filePath(folder), {"*.bytes", "*.json"});
    };
    const auto all = exportPack("All", {});
    for (const auto* action : {action, play}) EXPECT_EQ(exportPack("All", action->name()), all);
    EXPECT_EQ(exportPack("Single", play->name()).size(), 4);
    EXPECT_EQ(exportPack("Single", {}), all);
}

TEST_F(ProjectPlatformBuild, CompetingOutputRequestsDoNotChangePublishedPairs)
{
    const QString root = directory.filePath("Delivery");
    std::vector<ProjectPackExporter::PackBuildRecord> records;
    ASSERT_TRUE(exportPlatform(low, QDir(root).filePath("Android_Low"), records).success);
    const auto id = Platforms::idString(low);
    QString error;
    const auto original = publicationBytes(QDir(root).filePath("Android_Low"), low);
    const auto lock = ProjectPackExporter::LockPackOutputRoot(root, &error);
    ASSERT_NE(lock, nullptr);
    IPCServer server(nullptr);
    server.setProjectManager(&manager());
    server.setAppState(IPCServer::AppState::Ready);
    const auto rejected = server.dispatchCommand("export_pack", {{"output_path", root}, {"platform_id", id}});
    EXPECT_EQ(rejected.value("status").toString(), QStringLiteral("error"));
    EXPECT_EQ(publicationBytes(QDir(root).filePath("Android_Low"), low), original);
}

}

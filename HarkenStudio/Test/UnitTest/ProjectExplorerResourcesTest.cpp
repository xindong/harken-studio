#include "ActionManager.h"
#include "AssetPipeline/AssetRegistry.h"
#include "AssetPipeline/AssetImporter.h"
#include "AssetPipeline/BuildSourceInputs.h"
#include "AssetPipeline/ImportAssetsCommand.h"
#include "AssetPipeline/ImportSoundSourcesCommand.h"
#include "AssetPipeline/MediaPool.h"
#include "AssetPipeline/PathUtils.h"
#include "AssetPipeline/SourceFileState.h"
#include "AssetPipeline/SourceFileSystem.h"
#include "AssetPipeline/WaveformCache.h"
#include "Core/FileWatcher.h"
#include "Components/VSound.h"
#include "ProjectManager.h"
#include "UndoCommands.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QScopeGuard>
#include <QSet>
#include <QTemporaryDir>

#include <vector>

#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>
#endif

using namespace harken::studio;

namespace {

void ensureApp()
{
    if (qApp) return;
    static int argc = 1;
    static char arg0[] = "harken_studio_tests";
    static char* argv[] = {arg0, nullptr};
    static QApplication app(argc, argv);
}

void appendU16(QByteArray& out, uint16_t value)
{
    out.append(static_cast<char>(value & 0xFFu));
    out.append(static_cast<char>((value >> 8) & 0xFFu));
}

void appendU32(QByteArray& out, uint32_t value)
{
    out.append(static_cast<char>(value & 0xFFu));
    out.append(static_cast<char>((value >> 8) & 0xFFu));
    out.append(static_cast<char>((value >> 16) & 0xFFu));
    out.append(static_cast<char>((value >> 24) & 0xFFu));
}

void writeWavF32(const QString& path, const std::vector<float>& samples)
{
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));

    constexpr uint32_t sampleRate = 48000;
    constexpr uint16_t channels = 1;
    const uint32_t frames = static_cast<uint32_t>(samples.size());
    const uint32_t dataBytes = frames * static_cast<uint32_t>(sizeof(float));
    const uint16_t blockAlign = channels * sizeof(float);
    const uint32_t fmtSize = 18;
    const uint32_t factSize = 4;
    const uint32_t riffSize = 4 + (8 + fmtSize) + (8 + factSize) + (8 + dataBytes);

    QByteArray bytes;
    bytes.append("RIFF", 4);
    appendU32(bytes, riffSize);
    bytes.append("WAVE", 4);
    bytes.append("fmt ", 4);
    appendU32(bytes, fmtSize);
    appendU16(bytes, 3);
    appendU16(bytes, channels);
    appendU32(bytes, sampleRate);
    appendU32(bytes, sampleRate * blockAlign);
    appendU16(bytes, blockAlign);
    appendU16(bytes, 32);
    appendU16(bytes, 0);
    bytes.append("fact", 4);
    appendU32(bytes, factSize);
    appendU32(bytes, frames);
    bytes.append("data", 4);
    appendU32(bytes, dataBytes);
    bytes.append(reinterpret_cast<const char*>(samples.data()),
                 static_cast<qsizetype>(dataBytes));
    ASSERT_EQ(file.write(bytes), bytes.size());
}

class ProjectExplorerResourcesTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ensureApp();
        ASSERT_TRUE(tempDir_.isValid());
        ProjectConfig config;
        config.name = QStringLiteral("ResourcesProject");
        config.location = tempDir_.path();
        ASSERT_TRUE(ProjectManager::instance().createProject(config));
    }

    void TearDown() override
    {
        auto& manager = ProjectManager::instance();
        QString closeError;
        const auto connection = QObject::connect(&manager, &ProjectManager::errorOccurred,
            [&closeError](const QString& error) { closeError = error; });
        if (manager.isProjectOpen())
            EXPECT_TRUE(manager.closeProject()) << closeError.toStdString();
        QObject::disconnect(connection);
        UndoRedoManager::instance().clear();
        AssetRegistry::instance().clear();
    }

    QTemporaryDir tempDir_;
};

}

#ifdef Q_OS_WIN
TEST_F(ProjectExplorerResourcesTest, ImportUndoRollsBackFileLocksAcrossDestinationsAndKeepsRedoCopies)
{
    auto& manager = ProjectManager::instance();
    auto& registry = AssetRegistry::instance();
    auto& undo = UndoRedoManager::instance();
    MediaPool::instance();
    for (const QString& mode : {QStringLiteral("Resources"), QStringLiteral("Root"),
                               QStringLiteral("Layer"), QStringLiteral("Sound")}) {
        SCOPED_TRACE(mode.toStdString());
        auto* layer = manager.createItem(nullptr, mode, ProjectItem::Type::Layer);
        auto* target = manager.createItem(layer, QStringLiteral("Target"), ProjectItem::Type::Sound);
        auto* binding = findFileBindingForItem(*manager.currentProject(), layer);
        QStringList paths;
        for (const auto& name : {QStringLiteral("A"), QStringLiteral("B")}) {
            const QString path = tempDir_.filePath(mode + name + QStringLiteral(".wav"));
            writeWavF32(path, {0.0f, 0.25f, -0.25f, 0.0f});
            paths.append(path);
        }
        QList<uint32_t> ids;
        if (mode == QLatin1String("Sound"))
            ids = ImportSoundSourcesCommand::pushImport(paths, binding, target)->importedIDs();
        else if (mode == QLatin1String("Resources"))
            ids = ImportAssetsCommand::pushImportResources(paths)->importedIDs();
        else if (mode == QLatin1String("Root"))
            ids = ImportAssetsCommand::pushImportAtRoot(paths)->importedIDs();
        else
            ids = ImportAssetsCommand::pushImport(paths, binding, layer)->importedIDs();
        ASSERT_EQ(ids.size(), 2);
        const AssetInfo first = *registry.getAsset(ids.front());
        const AssetInfo second = *registry.getAsset(ids.back());
        const int index = undo.undoStack()->index();
        const auto authored = target->comp<VSound>()->sources;
        {
            HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(first.absolutePath.utf16()),
                GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            ASSERT_NE(handle, INVALID_HANDLE_VALUE);
            const auto release = qScopeGuard([&] { CloseHandle(handle); });
            EXPECT_FALSE(undo.undo());
            EXPECT_EQ(undo.undoStack()->index(), index);
            EXPECT_EQ(target->comp<VSound>()->sources, authored);
            manager.fileWatcher()->refreshSources();
            for (const auto& asset : {first, second}) {
                ASSERT_NE(registry.findAssetByPath(asset.absolutePath), nullptr);
                EXPECT_EQ(registry.findAssetByPath(asset.absolutePath)->sourceID, asset.sourceID);
                EXPECT_EQ(AssetImporter::computeContentHash(asset.absolutePath), asset.contentHash);
            }
        }
        for (const QString& path : paths) ASSERT_TRUE(QFile::remove(path));
        ASSERT_TRUE(undo.undo());
        manager.fileWatcher()->refreshSources();
        for (uint32_t id : ids) EXPECT_FALSE(registry.contains(id));
        ASSERT_TRUE(undo.redo());
        for (const auto& asset : {first, second}) {
            EXPECT_TRUE(registry.sourceFileExists(asset.sourceID));
            EXPECT_EQ(AssetImporter::computeContentHash(asset.absolutePath), asset.contentHash);
        }
        EXPECT_EQ(target->comp<VSound>()->sources, authored);
    }
}
#endif

#ifdef Q_OS_WIN
TEST_F(ProjectExplorerResourcesTest, ReplacementReplayFailurePreservesContentReferencesAndHistory)
{
    auto& registry = AssetRegistry::instance();
    auto& manager = ProjectManager::instance();
    auto& undo = UndoRedoManager::instance();
    const QStringList names{QStringLiteral("A.wav"), QStringLiteral("B.wav")};
    QStringList files;
    QStringList oldHashes;
    QStringList newHashes;
    QList<uint32_t> ids;
    QMap<QString, QString> replacements;
    for (const QString& name : names) {
        const QString file = tempDir_.filePath(name);
        writeWavF32(file, {0.0f, 0.5f, -0.5f, 0.0f});
        auto* command = ImportAssetsCommand::pushImportResources({file});
        ASSERT_EQ(command->successCount(), 1);
        ids.append(command->importedIDs().first());
        files.append(file);
        oldHashes.append(AssetImporter::computeContentHash(file));
        replacements.insert(name, file);
        writeWavF32(file, {0.0f, 0.25f, -0.25f, 0.0f});
        newHashes.append(AssetImporter::computeContentHash(file));
    }
    ASSERT_TRUE(manager.saveProject());
    ASSERT_EQ(ImportAssetsCommand::pushImportResources(files, {}, replacements)->successCount(), 2);
    for (bool redo : {false, true}) {
        const int index = undo.undoStack()->index();
        const QString blocked = SourceFileSystem::absolutePath(redo ? names.last() : names.first());
        const HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(blocked.utf16()),
            GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_NE(handle, INVALID_HANDLE_VALUE);
        {
            const auto release = qScopeGuard([&]() { CloseHandle(handle); });
            EXPECT_FALSE(redo ? undo.redo() : undo.undo());
        }
        EXPECT_EQ(undo.undoStack()->index(), index);
        for (int i = 0; i < names.size(); ++i) {
            const QString hash = redo ? oldHashes[i] : newHashes[i];
            EXPECT_EQ(registry.getAssetByPath(names[i])->sourceID, ids[i]);
            EXPECT_EQ(registry.getAsset(ids[i])->contentHash, hash);
            EXPECT_EQ(AssetImporter::computeContentHash(SourceFileSystem::absolutePath(names[i])), hash);
        }
        ASSERT_TRUE(redo ? undo.redo() : undo.undo());
    }
}
#endif

TEST_F(ProjectExplorerResourcesTest, BatchReplayFailureRestoresFilesReferencesAndHistoryBeforeRetry)
{
    auto& manager = ProjectManager::instance();
    auto& registry = AssetRegistry::instance();
    auto& undo = UndoRedoManager::instance();
    ASSERT_TRUE(SourceFileSystem::createFolder({}, QStringLiteral("Target")));
    const QStringList names{QStringLiteral("A.wav"), QStringLiteral("B.wav")};
    QList<uint32_t> ids;
    QList<ProjectItem*> sounds;
    QList<QByteArray> contents;
    for (const QString& name : names) {
        const QString input = tempDir_.filePath(name);
        writeWavF32(input, {0.0f, 0.25f + ids.size() * 0.25f, -0.5f, 0.0f});
        auto* command = ImportAssetsCommand::pushImportResources({input});
        ASSERT_EQ(command->successCount(), 1);
        ids.append(command->importedIDs().first());
        sounds.append(manager.createRootAudioItem(name, name, ids.last()));
        ASSERT_NE(sounds.last(), nullptr);
        QFile file(input);
        ASSERT_TRUE(file.open(QIODevice::ReadOnly));
        contents.append(file.readAll());
    }
    ASSERT_TRUE(manager.saveProject());
    ASSERT_TRUE(SourceFileSystem::move(names, QStringLiteral("Target")));
    const auto expectPaths = [&](const QString& prefix) {
        for (int i = 0; i < names.size(); ++i) {
            const QString path = prefix + names[i];
            EXPECT_EQ(registry.getAsset(ids[i])->relativePath, path);
            ASSERT_NE(registry.getAssetByPath(path), nullptr);
            EXPECT_EQ(registry.getAssetByPath(path)->sourceID, ids[i]);
            EXPECT_EQ(sounds[i]->sourcePath, path);
            QFile file(SourceFileSystem::absolutePath(path));
            ASSERT_TRUE(file.open(QIODevice::ReadOnly));
            EXPECT_EQ(file.readAll(), contents[i]);
        }
    };
    for (bool redo : {false, true}) {
        if (redo)
            ASSERT_TRUE(undo.undo());
        const QString before = redo ? QString() : QStringLiteral("Target/");
        const QString after = redo ? QStringLiteral("Target/") : QString();
        const QString conflict = SourceFileSystem::absolutePath(after + (redo ? names.last() : names.first()));
        writeWavF32(conflict, {0.0f, 0.75f, -0.75f, 0.0f});
        const int index = undo.undoStack()->index();
        const int count = undo.undoStack()->count();
        const int cleanIndex = undo.undoStack()->cleanIndex();
        const bool clean = undo.isClean();
        EXPECT_FALSE(redo ? undo.redo() : undo.undo());
        EXPECT_EQ(undo.undoStack()->index(), index);
        EXPECT_EQ(undo.undoStack()->count(), count);
        EXPECT_EQ(undo.undoStack()->cleanIndex(), cleanIndex);
        EXPECT_EQ(undo.isClean(), clean);
        expectPaths(before);
        const QString restored = SourceFileSystem::absolutePath(after + (redo ? names.first() : names.last()));
        EXPECT_FALSE(QFile::exists(restored));
        EXPECT_TRUE(QFile::exists(conflict));
        ASSERT_TRUE(QFile::remove(conflict));
        ASSERT_TRUE(redo ? undo.redo() : undo.undo());
        expectPaths(after);
        if (!redo)
            ASSERT_TRUE(undo.redo());
    }
}

TEST_F(ProjectExplorerResourcesTest, BatchFolderUndoRestoresEarlierFoldersWhenALaterSourceIsMissing)
{
    auto& undo = UndoRedoManager::instance();
    auto& manager = ProjectManager::instance();
    for (const QString& name : {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("Target")})
        ASSERT_TRUE(SourceFileSystem::createFolder({}, name));
    ASSERT_TRUE(manager.saveProject());
    ASSERT_TRUE(SourceFileSystem::move({QStringLiteral("A"), QStringLiteral("B")}, QStringLiteral("Target")));
    const QString missing = SourceFileSystem::absolutePath(QStringLiteral("Target/A"));
    const QString renamed = SourceFileSystem::absolutePath(QStringLiteral("External"));
    ASSERT_TRUE(QDir().rename(missing, renamed));
    const int index = undo.undoStack()->index();
    EXPECT_FALSE(undo.undo());
    EXPECT_EQ(undo.undoStack()->index(), index);
    EXPECT_TRUE(QDir(SourceFileSystem::absolutePath(QStringLiteral("Target/B"))).exists());
    EXPECT_FALSE(QDir(SourceFileSystem::absolutePath(QStringLiteral("B"))).exists());
    ASSERT_TRUE(QDir().rename(renamed, missing));
    ASSERT_TRUE(undo.undo());
    EXPECT_TRUE(QDir(SourceFileSystem::absolutePath(QStringLiteral("A"))).exists());
    EXPECT_TRUE(QDir(SourceFileSystem::absolutePath(QStringLiteral("B"))).exists());
}

#ifdef Q_OS_WIN
TEST_F(ProjectExplorerResourcesTest, InitialBatchFileLockRollsBackWithoutPublishingOrRecordingChanges)
{
    auto& manager = ProjectManager::instance();
    auto& registry = AssetRegistry::instance();
    auto& undo = UndoRedoManager::instance();
    ASSERT_TRUE(SourceFileSystem::createFolder({}, QStringLiteral("Target")));
    QList<uint32_t> ids;
    const QStringList names{QStringLiteral("A.wav"), QStringLiteral("B.wav")};
    for (const QString& name : names) {
        const QString input = tempDir_.filePath(name);
        writeWavF32(input, {0.0f, 0.25f + ids.size() * 0.25f, -0.5f, 0.0f});
        auto* command = ImportAssetsCommand::pushImportResources({input});
        ASSERT_EQ(command->successCount(), 1);
        ids.append(command->importedIDs().first());
    }
    ASSERT_TRUE(manager.saveProject());
    const QString lockedPath = SourceFileSystem::absolutePath(names.last());
    HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(lockedPath.utf16()), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(handle, INVALID_HANDLE_VALUE);
    const auto closeHandle = qScopeGuard([&]() { CloseHandle(handle); });
    const int index = undo.undoStack()->index();
    const int count = undo.undoStack()->count();
    EXPECT_FALSE(SourceFileSystem::move(names, QStringLiteral("Target")));
    EXPECT_EQ(undo.undoStack()->index(), index);
    EXPECT_EQ(undo.undoStack()->count(), count);
    for (int i = 0; i < names.size(); ++i) {
        EXPECT_EQ(registry.getAsset(ids[i])->relativePath, names[i]);
        EXPECT_TRUE(QFile::exists(SourceFileSystem::absolutePath(names[i])));
        EXPECT_FALSE(QFile::exists(SourceFileSystem::absolutePath(QStringLiteral("Target/") + names[i])));
    }
}
#endif

#ifdef Q_OS_WIN
TEST_F(ProjectExplorerResourcesTest, FailedClosePreservesSavedSourceEditsAndTheirUndoCopies)
{
    auto& manager = ProjectManager::instance();
    auto& registry = AssetRegistry::instance();
    auto& undo = UndoRedoManager::instance();
    const QString input = tempDir_.filePath(QStringLiteral("Keep.wav"));
    writeWavF32(input, {0.0f, 0.25f, -0.25f, 0.0f});
    const QString savedHash = AssetImporter::computeContentHash(input);
    auto* imported = ImportAssetsCommand::pushImportResources({input});
    ASSERT_EQ(imported->successCount(), 1);
    const uint32_t id = imported->importedIDs().first();
    const QString savedPath = registry.getAsset(id)->absolutePath;
    ASSERT_TRUE(manager.saveProject());
    ASSERT_TRUE(SourceFileSystem::createFolder({}, QStringLiteral("Edited")));
    ASSERT_TRUE(SourceFileSystem::move({QStringLiteral("Keep.wav")}, QStringLiteral("Edited")));
    writeWavF32(input, {0.0f, 0.75f, -0.75f, 0.0f});
    const QString editedHash = AssetImporter::computeContentHash(input);
    ASSERT_EQ(ImportAssetsCommand::pushImportResources({input}, QStringLiteral("Edited"),
        {{QStringLiteral("Edited/Keep.wav"), input}})->successCount(), 1);
    ASSERT_TRUE(SourceFileSystem::createFolder({}, QStringLiteral("Scratch")));
    const QString editedPath = registry.getAsset(id)->absolutePath;
    const QString scratchPath = SourceFileSystem::absolutePath(QStringLiteral("Scratch"));
    const auto* project = manager.currentProject();
    const int index = undo.undoStack()->index();
    const int count = undo.undoStack()->count();
    ASSERT_TRUE(QFile::remove(input));
    {
        HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(editedPath.utf16()), GENERIC_READ,
            FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_NE(handle, INVALID_HANDLE_VALUE);
        const auto release = qScopeGuard([&] { CloseHandle(handle); });
        EXPECT_FALSE(manager.closeProject());
        EXPECT_EQ(manager.currentProject(), project);
        ASSERT_NE(registry.getAsset(id), nullptr);
        EXPECT_EQ(registry.getAsset(id)->relativePath, QStringLiteral("Edited/Keep.wav"));
        EXPECT_EQ(AssetImporter::computeContentHash(editedPath), editedHash);
        EXPECT_FALSE(QFile::exists(savedPath));
        EXPECT_TRUE(QDir(scratchPath).exists());
        EXPECT_EQ(undo.undoStack()->index(), index);
        EXPECT_EQ(undo.undoStack()->count(), count);
    }
    ASSERT_TRUE(undo.undo());
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(AssetImporter::computeContentHash(editedPath), savedHash);
    ASSERT_TRUE(undo.redo());
    ASSERT_TRUE(undo.redo());
    EXPECT_EQ(AssetImporter::computeContentHash(editedPath), editedHash);
}
#endif

#ifdef Q_OS_WIN
TEST_F(ProjectExplorerResourcesTest, FailedCloseRollsBackImportCleanupWhenSavedSourceRestoreIsLocked)
{
    auto& manager = ProjectManager::instance();
    auto& registry = AssetRegistry::instance();
    auto& undo = UndoRedoManager::instance();
    const QString input = tempDir_.filePath(QStringLiteral("Saved.wav"));
    writeWavF32(input, {0.0f, 0.25f, -0.25f, 0.0f});
    auto* savedImport = ImportAssetsCommand::pushImportResources({input});
    ASSERT_EQ(savedImport->successCount(), 1);
    const uint32_t savedId = savedImport->importedIDs().first();
    const QString savedPath = registry.getAsset(savedId)->absolutePath;
    ASSERT_TRUE(manager.saveProject());
    writeWavF32(input, {0.0f, 0.75f, -0.75f, 0.0f});
    const QString editedHash = AssetImporter::computeContentHash(input);
    ASSERT_EQ(ImportAssetsCommand::pushImportResources({input}, {},
        {{QStringLiteral("Saved.wav"), input}})->successCount(), 1);
    const QString extra = tempDir_.filePath(QStringLiteral("Unsaved.wav"));
    writeWavF32(extra, {0.0f, 0.5f, -0.5f, 0.0f});
    auto* pendingImport = ImportAssetsCommand::pushImportResources({extra});
    ASSERT_EQ(pendingImport->successCount(), 1);
    const AssetInfo pending = *registry.getAsset(pendingImport->importedIDs().first());
    const auto* project = manager.currentProject();
    const int index = undo.undoStack()->index();
    const int count = undo.undoStack()->count();
    ASSERT_TRUE(QFile::remove(input));
    ASSERT_TRUE(QFile::remove(extra));
    {
        HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(savedPath.utf16()), GENERIC_READ,
            FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_NE(handle, INVALID_HANDLE_VALUE);
        const auto release = qScopeGuard([&] { CloseHandle(handle); });
        EXPECT_FALSE(manager.closeProject());
        EXPECT_EQ(manager.currentProject(), project);
        ASSERT_NE(registry.getAsset(savedId), nullptr);
        EXPECT_EQ(AssetImporter::computeContentHash(savedPath), editedHash);
        ASSERT_NE(registry.getAssetByPath(pending.relativePath), nullptr);
        EXPECT_EQ(registry.getAssetByPath(pending.relativePath)->sourceID, pending.sourceID);
        EXPECT_EQ(AssetImporter::computeContentHash(pending.absolutePath), pending.contentHash);
        EXPECT_EQ(undo.undoStack()->index(), index);
        EXPECT_EQ(undo.undoStack()->count(), count);
    }
    ASSERT_TRUE(undo.undo());
    EXPECT_FALSE(QFile::exists(pending.absolutePath));
    ASSERT_TRUE(undo.redo());
    EXPECT_EQ(AssetImporter::computeContentHash(pending.absolutePath), pending.contentHash);
}
#endif

TEST_F(ProjectExplorerResourcesTest, RebuildableCacheUpdatesNeverDirtyProject)
{
    auto& manager = ProjectManager::instance();
    auto& registry = AssetRegistry::instance();
    MediaPool::instance();

    const QString input = tempDir_.filePath(QStringLiteral("Voice.wav"));
    writeWavF32(input, {0.0f, 0.25f, -0.25f, 0.0f});
    auto* imported = ImportAssetsCommand::pushImportAtRoot({input});
    ASSERT_EQ(imported->successCount(), 1);
    const uint32_t sourceID = imported->importedIDs().first();
    const QUuid soundGuid = imported->importedItemGuids().first();
    ASSERT_TRUE(manager.hasUnsavedChanges());
    ASSERT_TRUE(manager.saveProject());
    ASSERT_FALSE(manager.hasUnsavedChanges());

    const QString projectPath = manager.currentProject()->projectPath;
    const QString projectRoot = QFileInfo(projectPath).absolutePath();
    const QString sourcePath = registry.getAsset(sourceID)->absolutePath;
    const QString originalHash = registry.getAsset(sourceID)->contentHash;

    ASSERT_TRUE(WaveformCache::generate(sourcePath));
    EXPECT_FALSE(manager.hasUnsavedChanges());
    EXPECT_FALSE(registry.getAsset(sourceID)->waveformState.isEmpty());

    QHash<uint32_t, AssetInfo> allAssets;
    allAssets.insert(sourceID, *registry.getAsset(sourceID));
    QHash<uint32_t, AssetInfo> changedAssets = allAssets;
    changedAssets[sourceID].sourceState = QByteArray("build-source-state");
    ASSERT_TRUE(AssetRegistry::saveBuildSources(projectRoot, allAssets, changedAssets));
    EXPECT_FALSE(manager.hasUnsavedChanges());
    EXPECT_EQ(registry.getAsset(sourceID)->sourceState, QByteArray("build-source-state"));

    {
        QFile file(sourcePath);
        ASSERT_TRUE(file.open(QIODevice::ReadWrite));
        const QDateTime touched = QFileInfo(sourcePath).lastModified().addSecs(120);
        ASSERT_TRUE(file.setFileTime(touched, QFileDevice::FileModificationTime));
    }
    manager.fileWatcher()->refreshSources();
    EXPECT_FALSE(manager.hasUnsavedChanges());

    // External content modification to an already-registered source is neither written by save
    // nor rolled back by discard, so it does not mark the project dirty.
    writeWavF32(sourcePath, {0.0f, 0.5f, -0.5f, 0.0f});
    const QString externalHash = AssetImporter::computeContentHash(sourcePath);
    ASSERT_NE(externalHash, originalHash);
    ASSERT_TRUE(MediaPool::instance().refreshSourceFile(sourceID, sourcePath));
    EXPECT_EQ(registry.getAsset(sourceID)->contentHash, externalHash);
    EXPECT_FALSE(manager.hasUnsavedChanges());

    // Closing flushes the cache; deleting .cache completely and reopening keeps assets and object
    // references intact without marking the project dirty.
    ASSERT_TRUE(manager.closeProject());
    const QString cacheDir = PathUtils::getDotCacheDir(projectRoot);
    ASSERT_TRUE(QFileInfo::exists(PathUtils::assetRegistryFilePath(projectRoot)));
    ASSERT_TRUE(QDir(cacheDir).removeRecursively());
    ASSERT_TRUE(manager.loadProject(projectPath));
    EXPECT_FALSE(manager.hasUnsavedChanges());

    const auto* reloadedAsset = registry.getAsset(sourceID);
    ASSERT_NE(reloadedAsset, nullptr);
    EXPECT_EQ(reloadedAsset->relativePath, QStringLiteral("Voice.wav"));
    EXPECT_EQ(reloadedAsset->contentHash, externalHash);
    EXPECT_EQ(reloadedAsset->ownerObjectGuid, soundGuid.toString(QUuid::WithoutBraces));
    const auto* sound = manager.findItemByGuid(soundGuid);
    ASSERT_NE(sound, nullptr);
    ASSERT_NE(sound->comp<VSound>(), nullptr);
    ASSERT_EQ(sound->comp<VSound>()->sources.plain.entries.size(), 1u);
    EXPECT_EQ(sound->comp<VSound>()->sources.plain.entries.front().sourceId, sourceID);
}

TEST_F(ProjectExplorerResourcesTest, SourceFileOperationsDirtyStateMatchesNetSaveAndDiscardEffect)
{
    auto& manager = ProjectManager::instance();
    auto& registry = AssetRegistry::instance();
    auto& undo = UndoRedoManager::instance();
    MediaPool::instance();

    const QString originalFile = tempDir_.filePath(QStringLiteral("Clip.wav"));
    const QString replacementFile = tempDir_.filePath(QStringLiteral("ClipV2.wav"));
    writeWavF32(originalFile, {0.0f, 0.25f, -0.25f, 0.0f});
    writeWavF32(replacementFile, {0.0f, 0.75f, -0.75f, 0.0f});
    const QString originalHash = AssetImporter::computeContentHash(originalFile);
    const QString replacementHash = AssetImporter::computeContentHash(replacementFile);

    // Import -> dirty; undo -> clean; redo -> dirty; save -> clean.
    auto* imported = ImportAssetsCommand::pushImportAtRoot({originalFile});
    ASSERT_EQ(imported->successCount(), 1);
    const uint32_t sourceID = imported->importedIDs().first();
    const QUuid soundGuid = imported->importedItemGuids().first();
    EXPECT_TRUE(manager.hasUnsavedChanges());
    EXPECT_TRUE(SourceFileSystem::hasUncommittedChanges());
    ASSERT_TRUE(undo.undo());
    EXPECT_FALSE(manager.hasUnsavedChanges());
    EXPECT_FALSE(SourceFileSystem::hasUncommittedChanges());
    ASSERT_TRUE(undo.redo());
    EXPECT_TRUE(manager.hasUnsavedChanges());
    ASSERT_TRUE(manager.saveProject());
    EXPECT_FALSE(manager.hasUnsavedChanges());
    EXPECT_FALSE(SourceFileSystem::hasUncommittedChanges());

    // Replace -> dirty; undo -> clean.
    {
        QString error;
        auto replaceCmd = SourceFileSystem::replaceFiles({{QStringLiteral("Clip.wav"), replacementFile}}, &error);
        ASSERT_NE(replaceCmd, nullptr) << error.toStdString();
        undo.push(replaceCmd.release());
    }
    EXPECT_TRUE(SourceFileSystem::hasUncommittedChanges());
    EXPECT_TRUE(manager.hasUnsavedChanges());
    ASSERT_TRUE(undo.undo());
    EXPECT_FALSE(SourceFileSystem::hasUncommittedChanges());
    EXPECT_FALSE(manager.hasUnsavedChanges());

    // Rename -> dirty; rename back manually -> clean.
    ASSERT_TRUE(SourceFileSystem::rename(QStringLiteral("Clip.wav"), QStringLiteral("Renamed.wav")));
    EXPECT_TRUE(SourceFileSystem::hasUncommittedChanges());
    EXPECT_TRUE(manager.hasUnsavedChanges());
    ASSERT_TRUE(SourceFileSystem::rename(QStringLiteral("Renamed.wav"), QStringLiteral("Clip.wav")));
    EXPECT_FALSE(SourceFileSystem::hasUncommittedChanges());
    EXPECT_FALSE(manager.hasUnsavedChanges());

    // Compound sequence: create folder, move file in, replace, rename folder, undo replace,
    // move file back, remove renamed folder -> net change is zero -> clean.
    ASSERT_TRUE(SourceFileSystem::createFolder({}, QStringLiteral("GroupA")));
    EXPECT_TRUE(SourceFileSystem::hasUncommittedChanges());
    EXPECT_TRUE(manager.hasUnsavedChanges());
    ASSERT_TRUE(SourceFileSystem::move({QStringLiteral("Clip.wav")}, QStringLiteral("GroupA")));
    {
        QString error;
        auto replaceCmd = SourceFileSystem::replaceFiles(
            {{QStringLiteral("GroupA/Clip.wav"), replacementFile}}, &error);
        ASSERT_NE(replaceCmd, nullptr) << error.toStdString();
        undo.push(replaceCmd.release());
    }
    ASSERT_TRUE(SourceFileSystem::rename(QStringLiteral("GroupA"), QStringLiteral("GroupB")));
    EXPECT_TRUE(SourceFileSystem::hasUncommittedChanges());
    EXPECT_TRUE(manager.hasUnsavedChanges());
    {
        QString error;
        auto restoreCmd = SourceFileSystem::replaceFiles(
            {{QStringLiteral("GroupB/Clip.wav"), originalFile}}, &error);
        ASSERT_NE(restoreCmd, nullptr) << error.toStdString();
        undo.push(restoreCmd.release());
    }
    ASSERT_TRUE(SourceFileSystem::move({QStringLiteral("GroupB/Clip.wav")}, {}));
    ASSERT_TRUE(SourceFileSystem::removeEmptyFolder(QStringLiteral("GroupB")));
    EXPECT_FALSE(SourceFileSystem::hasUncommittedChanges());
    EXPECT_FALSE(manager.hasUnsavedChanges());

    // Undo past a save point (removing a saved resource file) then redo it back: net change returns to zero.
    {
        const QString savedThenUndoneInput = tempDir_.filePath(QStringLiteral("UndoRedoSaved.wav"));
        writeWavF32(savedThenUndoneInput, {0.0f, 0.35f, -0.35f, 0.0f});
        QString error;
        auto createCmd = SourceFileSystem::replaceFiles(
            {{QStringLiteral("UndoRedoSaved.wav"), savedThenUndoneInput}}, &error);
        ASSERT_NE(createCmd, nullptr) << error.toStdString();
        undo.push(createCmd.release());
        ASSERT_TRUE(SourceFileSystem::hasUncommittedChanges());
        ASSERT_TRUE(manager.saveProject());
        ASSERT_FALSE(SourceFileSystem::hasUncommittedChanges());
        ASSERT_FALSE(manager.hasUnsavedChanges());

        ASSERT_TRUE(undo.undo());
        EXPECT_TRUE(SourceFileSystem::hasUncommittedChanges());
        EXPECT_TRUE(manager.hasUnsavedChanges());

        ASSERT_TRUE(undo.redo());
        EXPECT_FALSE(SourceFileSystem::hasUncommittedChanges());
        EXPECT_FALSE(manager.hasUnsavedChanges());
    }

    // Delete a saved empty folder, implicitly recreate it via replaceFiles(), then undo:
    // the empty baseline folder is restored and net change returns to zero.
    {
        ASSERT_TRUE(SourceFileSystem::createFolder({}, QStringLiteral("EmptyDir")));
        ASSERT_TRUE(manager.saveProject());
        ASSERT_FALSE(SourceFileSystem::hasUncommittedChanges());
        ASSERT_FALSE(manager.hasUnsavedChanges());

        ASSERT_TRUE(SourceFileSystem::removeEmptyFolder(QStringLiteral("EmptyDir")));
        EXPECT_TRUE(SourceFileSystem::hasUncommittedChanges());
        QString error;
        auto createInDir = SourceFileSystem::replaceFiles(
            {{QStringLiteral("EmptyDir/Temp.wav"), replacementFile}}, &error);
        ASSERT_NE(createInDir, nullptr) << error.toStdString();
        undo.push(createInDir.release());
        EXPECT_TRUE(SourceFileSystem::hasUncommittedChanges());

        ASSERT_TRUE(undo.undo());
        EXPECT_FALSE(SourceFileSystem::hasUncommittedChanges());
        EXPECT_FALSE(manager.hasUnsavedChanges());
    }

    // Replace -> undo (net zero) -> external DAW edit -> close must NOT replay cancelled ops over external bytes.
    {
        const QString externalBytesFile = tempDir_.filePath(QStringLiteral("ExternalEdit.wav"));
        writeWavF32(externalBytesFile, {0.0f, 0.9f, -0.9f, 0.0f});
        const QString externalEditHash = AssetImporter::computeContentHash(externalBytesFile);
        const QString clipPath = registry.getAsset(sourceID)->absolutePath;
        const QString projPath = manager.currentProject()->projectPath;

        QString error;
        auto replaceCmd = SourceFileSystem::replaceFiles(
            {{QStringLiteral("Clip.wav"), replacementFile}}, &error);
        ASSERT_NE(replaceCmd, nullptr) << error.toStdString();
        undo.push(replaceCmd.release());
        ASSERT_TRUE(undo.undo());
        ASSERT_FALSE(SourceFileSystem::hasUncommittedChanges());
        ASSERT_FALSE(manager.hasUnsavedChanges());

        ASSERT_TRUE(QFile::remove(clipPath));
        ASSERT_TRUE(QFile::copy(externalBytesFile, clipPath));
        ASSERT_EQ(AssetImporter::computeContentHash(clipPath), externalEditHash);
        ASSERT_TRUE(manager.closeProject());
        EXPECT_EQ(AssetImporter::computeContentHash(clipPath), externalEditHash);

        // Restore original file so subsequent checks start from known state.
        ASSERT_TRUE(QFile::remove(clipPath));
        ASSERT_TRUE(QFile::copy(originalFile, clipPath));
        ASSERT_TRUE(manager.loadProject(projPath));
        ASSERT_FALSE(manager.hasUnsavedChanges());
    }

    // Replace uncommitted, then close without saving (discard) -> rolls back on disk, clean on reopen.
    const QString projectPath = manager.currentProject()->projectPath;
    const QString committedPath = registry.getAsset(sourceID)->absolutePath;
    {
        QString error;
        auto replaceCmd = SourceFileSystem::replaceFiles({{QStringLiteral("Clip.wav"), replacementFile}}, &error);
        ASSERT_NE(replaceCmd, nullptr) << error.toStdString();
        undo.push(replaceCmd.release());
    }
    EXPECT_EQ(AssetImporter::computeContentHash(committedPath), replacementHash);
    EXPECT_TRUE(manager.hasUnsavedChanges());
    ASSERT_TRUE(manager.closeProject());
    EXPECT_EQ(AssetImporter::computeContentHash(committedPath), originalHash);
    ASSERT_TRUE(manager.loadProject(projectPath));
    EXPECT_FALSE(manager.hasUnsavedChanges());
    ASSERT_NE(registry.getAsset(sourceID), nullptr);
    EXPECT_EQ(registry.getAsset(sourceID)->contentHash, originalHash);

    // Object rename and audio reference removal mark the project dirty.
    auto* sound = manager.findItemByGuid(soundGuid);
    ASSERT_NE(sound, nullptr);
    ASSERT_TRUE(manager.renameItem(sound, QStringLiteral("ClipRenamed")));
    EXPECT_TRUE(manager.hasUnsavedChanges());
    ASSERT_TRUE(manager.renameItem(sound, QStringLiteral("Clip")));
    EXPECT_FALSE(manager.hasUnsavedChanges());

    sound->comp<VSound>()->sources.plain.entries.clear();
    manager.notifyItemPropertyChanged(sound, QStringLiteral("sources"));
    EXPECT_TRUE(manager.hasUnsavedChanges());
}

TEST_F(ProjectExplorerResourcesTest, BatchReplaceMediaIsAtomicUndoableAndDiscardable)
{
    auto& manager = ProjectManager::instance();
    auto& registry = AssetRegistry::instance();
    auto& undo = UndoRedoManager::instance();
    auto& actions = ActionManager::instance();
    if (!actions.hasAction(QStringLiteral("batch_replace_media")))
        registerAssetActions(actions, nullptr, &manager);
    MediaPool::instance();

    const QString aOrig = tempDir_.filePath(QStringLiteral("A_orig.wav"));
    const QString bOrig = tempDir_.filePath(QStringLiteral("B_orig.wav"));
    const QString aNew = tempDir_.filePath(QStringLiteral("A_new.wav"));
    const QString bNew = tempDir_.filePath(QStringLiteral("B_new.wav"));
    const QString badWav = tempDir_.filePath(QStringLiteral("corrupt.wav"));
    writeWavF32(aOrig, {0.0f, 0.2f, -0.2f, 0.0f});
    writeWavF32(bOrig, {0.0f, 0.3f, -0.3f, 0.0f});
    writeWavF32(aNew, {0.0f, 0.8f, -0.8f, 0.0f});
    writeWavF32(bNew, {0.0f, 0.9f, -0.9f, 0.0f});
    {
        QFile f(badWav);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        ASSERT_EQ(f.write("not-a-wav"), 9);
    }

    const QString aOrigHash = AssetImporter::computeContentHash(aOrig);
    const QString bOrigHash = AssetImporter::computeContentHash(bOrig);
    const QString aNewHash = AssetImporter::computeContentHash(aNew);
    const QString bNewHash = AssetImporter::computeContentHash(bNew);

    auto* imported = ImportAssetsCommand::pushImportResources({aOrig, bOrig});
    ASSERT_EQ(imported->successCount(), 2);
    const uint32_t idA = imported->importedIDs().at(0);
    const uint32_t idB = imported->importedIDs().at(1);
    const QString pathA = registry.getAsset(idA)->absolutePath;
    const QString pathB = registry.getAsset(idB)->absolutePath;
    ASSERT_TRUE(manager.saveProject());
    ASSERT_FALSE(manager.hasUnsavedChanges());

    // Atomic failure when one replacement is corrupted: neither file changes, stays clean.
    const auto failRes = actions.execute(QStringLiteral("batch_replace_media"), QJsonObject{
        {QStringLiteral("replacements"), QJsonObject{
            {QString::number(idA), aNew},
            {QString::number(idB), badWav}
        }}
    });
    EXPECT_FALSE(failRes.success);
    EXPECT_EQ(failRes.errorCode, QStringLiteral("BATCH_REPLACE_FAILED"));
    EXPECT_EQ(AssetImporter::computeContentHash(pathA), aOrigHash);
    EXPECT_EQ(AssetImporter::computeContentHash(pathB), bOrigHash);
    EXPECT_FALSE(SourceFileSystem::hasUncommittedChanges());
    EXPECT_FALSE(manager.hasUnsavedChanges());

    // Atomic failure when one source ID is unknown: neither file changes, stays clean.
    const auto missingIdRes = actions.execute(QStringLiteral("batch_replace_media"), QJsonObject{
        {QStringLiteral("replacements"), QJsonObject{
            {QString::number(idA), aNew},
            {QStringLiteral("999999"), bNew}
        }}
    });
    EXPECT_FALSE(missingIdRes.success);
    EXPECT_EQ(AssetImporter::computeContentHash(pathA), aOrigHash);
    EXPECT_FALSE(manager.hasUnsavedChanges());

    // Atomic success: both files replaced, project becomes dirty, single undo restores both.
    const auto okRes = actions.execute(QStringLiteral("batch_replace_media"), QJsonObject{
        {QStringLiteral("replacements"), QJsonObject{
            {QString::number(idA), aNew},
            {QString::number(idB), bNew}
        }}
    });
    ASSERT_TRUE(okRes.success) << okRes.errorMessage.toStdString();
    EXPECT_EQ(okRes.data.value(QStringLiteral("succeeded")).toInt(), 2);
    EXPECT_EQ(okRes.data.value(QStringLiteral("failed")).toInt(), 0);
    EXPECT_EQ(AssetImporter::computeContentHash(pathA), aNewHash);
    EXPECT_EQ(AssetImporter::computeContentHash(pathB), bNewHash);
    EXPECT_TRUE(SourceFileSystem::hasUncommittedChanges());
    EXPECT_TRUE(manager.hasUnsavedChanges());

    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(AssetImporter::computeContentHash(pathA), aOrigHash);
    EXPECT_EQ(AssetImporter::computeContentHash(pathB), bOrigHash);
    EXPECT_FALSE(SourceFileSystem::hasUncommittedChanges());
    EXPECT_FALSE(manager.hasUnsavedChanges());

    // Redo then close without saving (discard): both files roll back on disk.
    ASSERT_TRUE(undo.redo());
    EXPECT_EQ(AssetImporter::computeContentHash(pathA), aNewHash);
    EXPECT_EQ(AssetImporter::computeContentHash(pathB), bNewHash);
    EXPECT_TRUE(manager.hasUnsavedChanges());

    const QString projectPath = manager.currentProject()->projectPath;
    ASSERT_TRUE(manager.closeProject());
    EXPECT_EQ(AssetImporter::computeContentHash(pathA), aOrigHash);
    EXPECT_EQ(AssetImporter::computeContentHash(pathB), bOrigHash);
    ASSERT_TRUE(manager.loadProject(projectPath));
    EXPECT_FALSE(manager.hasUnsavedChanges());
}

TEST_F(ProjectExplorerResourcesTest, ReopenScanPreservesUnchangedBuildSourceStateAndInvalidatesChanges)
{
    auto& manager = ProjectManager::instance();
    auto& registry = AssetRegistry::instance();
    auto& mediaPool = MediaPool::instance();

    const QString unchangedInput = tempDir_.filePath(QStringLiteral("Unchanged.wav"));
    const QString modifiedInput = tempDir_.filePath(QStringLiteral("Modified.wav"));
    writeWavF32(unchangedInput, {0.0f, 0.25f, -0.25f, 0.0f});
    writeWavF32(modifiedInput, {0.0f, 0.1f, -0.1f, 0.0f});

    auto* imported = ImportAssetsCommand::pushImportAtRoot({unchangedInput, modifiedInput});
    ASSERT_NE(imported, nullptr);
    ASSERT_EQ(imported->successCount(), 2);
    ASSERT_TRUE(manager.saveProject());
    ASSERT_FALSE(manager.hasUnsavedChanges());

    const QString projectPath = manager.currentProject()->projectPath;
    const QString projectRoot = QFileInfo(projectPath).absolutePath();
    const auto* unchangedAsset = registry.getAssetByPath(QStringLiteral("Unchanged.wav"));
    const auto* modifiedAsset = registry.getAssetByPath(QStringLiteral("Modified.wav"));
    ASSERT_NE(unchangedAsset, nullptr);
    ASSERT_NE(modifiedAsset, nullptr);
    const uint32_t unchangedID = unchangedAsset->sourceID;
    const uint32_t modifiedID = modifiedAsset->sourceID;
    const QString unchangedPath = unchangedAsset->absolutePath;
    const QString modifiedPath = modifiedAsset->absolutePath;

    // Simulate initial pack build recording sourceState for both assets.
    {
        const auto snapshot = registry.buildSnapshot(false);
        BuildSourceInputs inputs(projectRoot, snapshot.assets);
        const auto uInput = inputs.inspect(*registry.getAsset(unchangedID));
        const auto mInput = inputs.inspect(*registry.getAsset(modifiedID));
        ASSERT_TRUE(uInput);
        ASSERT_TRUE(mInput);
        ASSERT_TRUE(inputs.save());
    }

    bool reusable = false;
    QByteArray expectedUnchangedState;
    {
        QFile file(unchangedPath);
        ASSERT_TRUE(openSourceFile(file));
        expectedUnchangedState = sourceFileState(file, &reusable);
    }
    {
        bool queryReusable = false;
        const QByteArray queriedState = querySourceFileState(unchangedPath, &queryReusable);
        EXPECT_EQ(queryReusable, reusable);
        EXPECT_EQ(queriedState, expectedUnchangedState);
    }
#ifdef Q_OS_WIN
    if (reusable) {
        // Attributes-only query must not block or fail when an external writer holds a shared handle.
        const HANDLE writer = CreateFileW(
            reinterpret_cast<LPCWSTR>(unchangedPath.utf16()),
            GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_NE(writer, INVALID_HANDLE_VALUE);
        const auto closeWriter = qScopeGuard([&]() { CloseHandle(writer); });
        bool queryReusable = false;
        const QByteArray queriedState = querySourceFileState(unchangedPath, &queryReusable);
        EXPECT_TRUE(queryReusable);
        EXPECT_EQ(queriedState, expectedUnchangedState);
    }
#endif
    const QByteArray initialUnchangedState = registry.getAsset(unchangedID)->sourceState;
    EXPECT_EQ(initialUnchangedState, reusable ? expectedUnchangedState : QByteArray());

    // Modify one source on disk before reopening; leave the other untouched.
    ASSERT_TRUE(manager.closeProject());
    writeWavF32(modifiedPath, {0.0f, 0.75f, -0.75f, 0.0f});
    const QString modifiedNewHash = AssetImporter::computeContentHash(modifiedPath);

    QSet<uint32_t> scannedIds;
    const QMetaObject::Connection conn = QObject::connect(
        &mediaPool, &MediaPool::mediaHotSwapped,
        [&scannedIds](uint32_t sourceID, const QString&) { scannedIds.insert(sourceID); });
    const auto disconnectConn = qScopeGuard([&]() { QObject::disconnect(conn); });

    ASSERT_TRUE(manager.loadProject(projectPath));
    QElapsedTimer timer;
    timer.start();
    while ((!scannedIds.contains(unchangedID) || !scannedIds.contains(modifiedID))
           && timer.elapsed() < 10000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    ASSERT_TRUE(scannedIds.contains(unchangedID));
    ASSERT_TRUE(scannedIds.contains(modifiedID));
    EXPECT_FALSE(manager.hasUnsavedChanges());

    // Unchanged file keeps sourceState across reopen scan; modified file's sourceState is cleared.
    EXPECT_EQ(registry.getAsset(unchangedID)->sourceState, initialUnchangedState);
    EXPECT_TRUE(registry.getAsset(modifiedID)->sourceState.isEmpty());
    EXPECT_EQ(registry.getAsset(modifiedID)->contentHash, modifiedNewHash);

    // Next pack build reuses the unchanged file without copying/re-reading and re-reads the modified file.
    {
        const auto snapshot = registry.buildSnapshot(false);
        BuildSourceInputs inputs(projectRoot, snapshot.assets);
        const auto uInput = inputs.inspect(*registry.getAsset(unchangedID));
        const auto mInput = inputs.inspect(*registry.getAsset(modifiedID));
        ASSERT_TRUE(uInput);
        ASSERT_TRUE(mInput);
        EXPECT_EQ(uInput->inputPath == unchangedPath, reusable);
        EXPECT_NE(mInput->inputPath, modifiedPath);
        EXPECT_EQ(mInput->contentHash, modifiedNewHash);
        ASSERT_TRUE(inputs.save());
    }

    // Touching only the file's modification time (content unchanged, file state changed) invalidates sourceState.
    if (reusable) {
        ASSERT_FALSE(registry.getAsset(unchangedID)->sourceState.isEmpty());
        {
            QFile file(unchangedPath);
            ASSERT_TRUE(file.open(QIODevice::ReadWrite));
            const QDateTime touched = QFileInfo(unchangedPath).lastModified().addSecs(120);
            ASSERT_TRUE(file.setFileTime(touched, QFileDevice::FileModificationTime));
        }
        ASSERT_TRUE(mediaPool.refreshSourceFile(unchangedID, unchangedPath));
        EXPECT_TRUE(registry.getAsset(unchangedID)->sourceState.isEmpty());
        EXPECT_FALSE(manager.hasUnsavedChanges());

        const auto snapshot = registry.buildSnapshot(false);
        BuildSourceInputs inputs(projectRoot, snapshot.assets);
        const auto uInput = inputs.inspect(*registry.getAsset(unchangedID));
        ASSERT_TRUE(uInput);
        EXPECT_NE(uInput->inputPath, unchangedPath);
    }
}

TEST_F(ProjectExplorerResourcesTest, DiscardAfterFlushedShorterReplacementPreservesSavedFadesOnReopen)
{
    auto& manager = ProjectManager::instance();
    auto& registry = AssetRegistry::instance();
    auto& undo = UndoRedoManager::instance();
    MediaPool::instance();

    const QString longInput = tempDir_.filePath(QStringLiteral("Long.wav"));
    const QString shortInput = tempDir_.filePath(QStringLiteral("Short.wav"));
    writeWavF32(longInput, std::vector<float>(48000, 0.25f));
    writeWavF32(shortInput, std::vector<float>(64, -0.25f));

    auto* imported = ImportAssetsCommand::pushImportAtRoot({longInput});
    ASSERT_NE(imported, nullptr);
    ASSERT_EQ(imported->successCount(), 1);
    const uint32_t sourceID = imported->importedIDs().first();
    const QUuid soundGuid = imported->importedItemGuids().first();

    auto* sound = manager.findItemByGuid(soundGuid);
    ASSERT_NE(sound, nullptr);
    ASSERT_NE(sound->comp<VSound>(), nullptr);
    ASSERT_EQ(sound->comp<VSound>()->sources.plain.entries.size(), 1u);
    sound->comp<VSound>()->sources.plain.entries.front().fadeIn.durationFrames = 24000;
    manager.notifyItemPropertyChanged(sound, QStringLiteral("sources"));
    ASSERT_TRUE(manager.saveProject());
    ASSERT_FALSE(manager.hasUnsavedChanges());

    const QString projectPath = manager.currentProject()->projectPath;
    const QString projectRoot = QFileInfo(projectPath).absolutePath();
    const QString relativePath = registry.getAsset(sourceID)->relativePath;

    // Replace with a much shorter audio file and wait for the 250ms coalesced cache flush to hit disk.
    {
        QString error;
        auto replaceCmd = SourceFileSystem::replaceFiles({{relativePath, shortInput}}, &error);
        ASSERT_NE(replaceCmd, nullptr) << error.toStdString();
        undo.push(replaceCmd.release());
    }
    EXPECT_TRUE(manager.hasUnsavedChanges());
    EXPECT_EQ(registry.getAsset(sourceID)->metadata.totalSamples, 64u);

    QElapsedTimer flushTimer;
    flushTimer.start();
    bool flushedShortMetadata = false;
    while (flushTimer.elapsed() < 3000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QList<AssetInfo> onDisk;
        if (AssetRegistry::loadSnapshotFromFile(projectRoot, onDisk)) {
            for (const auto& info : onDisk) {
                if (info.sourceID == sourceID && info.metadata.totalSamples == 64u) {
                    flushedShortMetadata = true;
                    break;
                }
            }
        }
        if (flushedShortMetadata)
            break;
    }
    ASSERT_TRUE(flushedShortMetadata);

    // Discard changes on close and reopen: disk cache must not retain stale 64-sample metadata
    // that would clamp the saved 24000-frame fadeIn during project open.
    ASSERT_TRUE(manager.closeProject());
    ASSERT_TRUE(manager.loadProject(projectPath));
    EXPECT_FALSE(manager.hasUnsavedChanges());
    ASSERT_NE(registry.getAsset(sourceID), nullptr);
    EXPECT_EQ(registry.getAsset(sourceID)->metadata.totalSamples, 48000u);

    const auto* reopenedSound = manager.findItemByGuid(soundGuid);
    ASSERT_NE(reopenedSound, nullptr);
    ASSERT_NE(reopenedSound->comp<VSound>(), nullptr);
    ASSERT_EQ(reopenedSound->comp<VSound>()->sources.plain.entries.size(), 1u);
    EXPECT_EQ(reopenedSound->comp<VSound>()->sources.plain.entries.front().fadeIn.durationFrames, 24000u);

    // Even if a stale assets.json survives on disk (e.g., deletion failed due to a lock or crash),
    // reconcileSnapshot validates cached metadata against the live file before clamping fades.
    ASSERT_TRUE(manager.closeProject());
    {
        AssetInfo stale;
        stale.sourceID = sourceID;
        stale.relativePath = relativePath;
        stale.absolutePath = QDir(PathUtils::getAudioSourcesDir(projectRoot)).filePath(relativePath);
        stale.ownerObjectGuid = soundGuid.toString(QUuid::WithoutBraces);
        stale.metadata = AssetImporter().analyzeFile(shortInput);
        stale.contentHash = AssetImporter::computeContentHash(shortInput);
        stale.lastModified = 1;
        ASSERT_TRUE(AssetRegistry::saveSnapshotToFile(projectRoot, {stale}));
    }
    ASSERT_TRUE(manager.loadProject(projectPath));
    EXPECT_FALSE(manager.hasUnsavedChanges());
    ASSERT_NE(registry.getAsset(sourceID), nullptr);
    EXPECT_EQ(registry.getAsset(sourceID)->metadata.totalSamples, 48000u);
    reopenedSound = manager.findItemByGuid(soundGuid);
    ASSERT_NE(reopenedSound, nullptr);
    EXPECT_EQ(reopenedSound->comp<VSound>()->sources.plain.entries.front().fadeIn.durationFrames, 24000u);

    // Replacing with a shorter file, flushing cache, and then Save As to a new project B rolls back A
    // and invalidates A's stale cache so reopening A still preserves its saved fade.
    {
        QString error;
        auto replaceCmd = SourceFileSystem::replaceFiles({{relativePath, shortInput}}, &error);
        ASSERT_NE(replaceCmd, nullptr) << error.toStdString();
        undo.push(replaceCmd.release());
    }
    registry.flushCache(true);
    const QString projectBDir = tempDir_.filePath(QStringLiteral("ProjectB"));
    ASSERT_TRUE(QDir().mkpath(projectBDir));
    const QString projectBPath = QDir(projectBDir).filePath(QStringLiteral("ProjectB.hsp"));
    QString saveAsError;
    ASSERT_TRUE(manager.saveProjectAs(projectBPath, &saveAsError)) << saveAsError.toStdString();
    ASSERT_TRUE(manager.closeProject());

    ASSERT_TRUE(manager.loadProject(projectPath));
    EXPECT_FALSE(manager.hasUnsavedChanges());
    ASSERT_NE(registry.getAsset(sourceID), nullptr);
    EXPECT_EQ(registry.getAsset(sourceID)->metadata.totalSamples, 48000u);
    reopenedSound = manager.findItemByGuid(soundGuid);
    ASSERT_NE(reopenedSound, nullptr);
    EXPECT_EQ(reopenedSound->comp<VSound>()->sources.plain.entries.front().fadeIn.durationFrames, 24000u);
}

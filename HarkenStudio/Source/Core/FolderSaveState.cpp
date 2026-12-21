#include "FolderSaveState.h"

#include "BucketFolderStore.h"
#include "ItemTypeCatalog.h"
#include "ObjectRegistry.h"
#include "ProjectDataPolicy.h"
#include "ProjectTypes.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QTemporaryDir>
#include <map>
#include <utility>

namespace harken::studio {
namespace {

const QStringList& managedBuckets()
{
    static const QStringList buckets{QStringLiteral("Actions"), QStringLiteral("Layers"),
        QStringLiteral("Attenuations"), QStringLiteral("Variables"), QStringLiteral("Busses"),
        QStringLiteral("Effects"), QStringLiteral("Conversions")};
    return buckets;
}

bool copyFiles(const QString& source, const QString& destination,
               const QSet<QString>& excluded, QString* error)
{
    if (!QDir().mkpath(destination)) {
        if (error) *error = QStringLiteral("Cannot create folder save directory: %1").arg(destination);
        return false;
    }
    for (const auto& entry : QDir(source).entryInfoList(
             QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
        if (excluded.contains(BucketFolderStore::pathComparisonKey(entry.absoluteFilePath())))
            continue;
        if (entry.isSymLink() || !QFile::copy(entry.absoluteFilePath(),
                                             QDir(destination).filePath(entry.fileName()))) {
            if (error) *error = QStringLiteral("Cannot preserve folder file: %1").arg(entry.absoluteFilePath());
            return false;
        }
    }
    return true;
}

bool copyTree(const QString& source, const QString& destination,
              const QSet<QString>& excluded, QString* error)
{
    if (!copyFiles(source, destination, excluded, error)) return false;
    for (const auto& entry : QDir(source).entryInfoList(
             QDir::Dirs | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
        if (entry.isSymLink() || !copyTree(entry.absoluteFilePath(),
            QDir(destination).filePath(entry.fileName()), excluded, error))
            return false;
    }
    return true;
}

QString itemBucketName(const ProjectItem* item)
{
    if (!item) return {};
    const ProjectItem* root = item;
    while (root->parent())
        root = root->parent();
    return ItemTypeCatalog::folderNameOf(ItemTypeCatalog::bucketOf(root->type));
}

QString itemDirectoryPath(const ProjectData& project, const ProjectItem* item,
                          const QHash<const PhysicalFolder*, QString>* folderPaths = nullptr)
{
    if (!item) return {};
    const QString bucket = itemBucketName(item);
    const PhysicalFolder* folder = project.objectFolder(item);
    if (!folder) return bucket;
    if (folderPaths) {
        const auto it = folderPaths->constFind(folder);
        if (it != folderPaths->cend())
            return it.value();
    }
    const QString rel = project.folderRelPath(folder);
    return rel.isEmpty() ? bucket : bucket + QLatin1Char('/') + rel;
}

void collectSubtreeGuids(const ProjectItem& item, QSet<QUuid>& out)
{
    out.insert(item.guid());
    for (const auto& child : item.children())
        collectSubtreeGuids(*child, out);
}

}

struct FolderSaveState::Data
{
    struct FolderContent {
        std::weak_ptr<PhysicalFolder> folder;
        QString path;
    };

    struct SavedFolder {
        std::weak_ptr<PhysicalFolder> folder;
        QString path;
    };

    QTemporaryDir contents;
    std::map<const PhysicalFolder*, FolderContent> folders;
    std::map<const PhysicalFolder*, SavedFolder> savedFolders;
    QHash<QUuid, QString> savedObjectDirectories;

    mutable QHash<QUuid, QPair<QString, QString>> dirtyObjectBuckets;
    mutable QSet<QString> removedFolderBuckets;
    mutable QSet<QString> cachedPendingBuckets;
    mutable bool hasDirtyFolders = false;
    mutable bool cachedUnsaved = false;
    mutable quint64 syncedRevision = 0;
    mutable bool synced = false;

    void rebuildPendingBuckets() const
    {
        cachedPendingBuckets = removedFolderBuckets;
        for (auto it = dirtyObjectBuckets.cbegin(); it != dirtyObjectBuckets.cend(); ++it) {
            cachedPendingBuckets.insert(it->first);
            if (!it->second.isEmpty())
                cachedPendingBuckets.insert(it->second);
        }
        cachedUnsaved = !cachedPendingBuckets.isEmpty() || hasDirtyFolders;
    }

    void refreshFolders(const ProjectData& project,
                        QHash<const PhysicalFolder*, QString>* currentFolderPaths = nullptr) const
    {
        QSet<const PhysicalFolder*> liveFolders;
        bool dirtyFolder = false;
        const auto visitFolder = [&](auto&& self, const PhysicalFolder* folder,
                                     const QString& path) -> void {
            liveFolders.insert(folder);
            if (currentFolderPaths)
                currentFolderPaths->insert(folder, path);
            if (!dirtyFolder) {
                const auto saved = savedFolders.find(folder);
                if (saved == savedFolders.end() || saved->second.folder.lock().get() != folder
                    || saved->second.path != path)
                    dirtyFolder = true;
            }
            for (const auto& child : folder->children)
                self(self, child.get(), path + QLatin1Char('/') + child->name);
        };
        for (const auto& binding : project.folders)
            visitFolder(visitFolder, binding.rootFolder.get(),
                        binding.parentFolder + QLatin1Char('/') + binding.rootFolder->name);

        removedFolderBuckets.clear();
        for (const auto& [folder, saved] : savedFolders)
            if (saved.folder.expired() || !liveFolders.contains(folder))
                removedFolderBuckets.insert(saved.path.section(QLatin1Char('/'), 0, 0));
        hasDirtyFolders = dirtyFolder;
    }

    void recomputeAll(const ProjectData& project, const FolderSaveState& owner) const
    {
        QHash<const PhysicalFolder*, QString> currentFolderPaths;
        refreshFolders(project, &currentFolderPaths);
        (void)owner;

        dirtyObjectBuckets.clear();
        const auto& registry = project.registry();
        for (auto it = savedObjectDirectories.cbegin(); it != savedObjectDirectories.cend(); ++it) {
            const ProjectItem* item = registry.item(it.key());
            if (!item) {
                dirtyObjectBuckets.insert(it.key(), {it.value().section(QLatin1Char('/'), 0, 0), {}});
                continue;
            }
            const QString currentDir = itemDirectoryPath(project, item, &currentFolderPaths);
            if (currentDir != it.value()) {
                dirtyObjectBuckets.insert(it.key(), {
                    it.value().section(QLatin1Char('/'), 0, 0),
                    currentDir.section(QLatin1Char('/'), 0, 0)
                });
            }
        }
        rebuildPendingBuckets();
        syncedRevision = registry.revision();
        synced = true;
    }

    void sync(const ProjectData& project, const FolderSaveState& owner) const
    {
        if (!synced) {
            recomputeAll(project, owner);
            return;
        }
        const auto& registry = project.registry();
        const quint64 revision = registry.revision();
        if (revision == syncedRevision)
            return;
        const ObjectChanges changes = registry.changesSince(syncedRevision);
        if (!changes.complete) {
            recomputeAll(project, owner);
            return;
        }
        if (changes.folders)
            refreshFolders(project);
        const bool objectTopologyChanged = !changes.removed.isEmpty()
            || !changes.created.isEmpty() || !changes.moved.isEmpty();
        if (!changes.folders && !objectTopologyChanged) {
            syncedRevision = changes.toRevision;
            return;
        }
        if (objectTopologyChanged) {
            QSet<QUuid> affected = changes.removed | changes.created | changes.moved;
            for (const auto& guid : changes.moved) {
                if (const ProjectItem* item = registry.item(guid))
                    collectSubtreeGuids(*item, affected);
            }
            for (const auto& guid : affected) {
                const auto saved = savedObjectDirectories.constFind(guid);
                if (saved == savedObjectDirectories.cend())
                    continue;
                const ProjectItem* item = registry.item(guid);
                if (!item) {
                    dirtyObjectBuckets.insert(guid, {saved.value().section(QLatin1Char('/'), 0, 0), {}});
                    continue;
                }
                const QString currentDir = itemDirectoryPath(project, item);
                if (currentDir != saved.value()) {
                    dirtyObjectBuckets.insert(guid, {
                        saved.value().section(QLatin1Char('/'), 0, 0),
                        currentDir.section(QLatin1Char('/'), 0, 0)
                    });
                } else {
                    dirtyObjectBuckets.remove(guid);
                }
            }
        }
        rebuildPendingBuckets();
        syncedRevision = changes.toRevision;
    }
};

FolderSaveState::FolderSaveState(std::unique_ptr<Data> data)
    : data_(std::move(data))
{
}

FolderSaveState::~FolderSaveState() = default;

std::unique_ptr<FolderSaveState> FolderSaveState::capture(const ProjectData& project,
                                                        QString* error)
{
    auto data = std::make_unique<Data>();
    if (!data->contents.isValid()) {
        if (error) *error = QStringLiteral("Cannot prepare folder file storage.");
        return {};
    }
    QSet<QString> documents;
    for (const auto* binding : project.allDocumentBindings())
        if (!binding->filePath.isEmpty())
            documents.insert(BucketFolderStore::pathComparisonKey(binding->filePath));

    const QDir projectRoot(QFileInfo(project.projectPath).absolutePath());
    for (const auto& bucket : managedBuckets()) {
        const auto copy = bucket == QStringLiteral("Busses") ? copyTree : copyFiles;
        if (!copy(projectRoot.filePath(bucket),
                  QDir(data->contents.path()).filePath(bucket), documents, error))
            return {};
    }
    const auto captureFolder = [&](auto&& self, const std::shared_ptr<PhysicalFolder>& folder,
                                   const QString& bucket) -> bool {
        const QString storagePath = QDir(data->contents.path()).filePath(
            QString::number(data->folders.size()));
        const QString sourcePath = projectRoot.filePath(bucket + QLatin1Char('/')
            + project.folderRelPath(folder.get()));
        if (!copyFiles(sourcePath, storagePath, documents, error)) return false;
        data->folders.emplace(folder.get(), Data::FolderContent{folder, storagePath});
        for (const auto& child : folder->children)
            if (!self(self, child, bucket)) return false;
        return true;
    };
    for (const auto& binding : project.folders)
        if (!captureFolder(captureFolder, binding.rootFolder, binding.parentFolder)) return {};
    auto state = std::unique_ptr<FolderSaveState>(new FolderSaveState(std::move(data)));
    state->markSaved(project);
    return state;
}

void FolderSaveState::markSaved(const ProjectData& project)
{
    data_->savedFolders.clear();
    const auto remember = [&](auto&& self, const std::shared_ptr<PhysicalFolder>& folder,
                              const QString& path) -> void {
        data_->savedFolders.emplace(folder.get(), Data::SavedFolder{folder, path});
        for (const auto& child : folder->children)
            self(self, child, path + QLatin1Char('/') + child->name);
    };
    for (const auto& binding : project.folders)
        remember(remember, binding.rootFolder,
                 binding.parentFolder + QLatin1Char('/') + binding.rootFolder->name);
    data_->savedObjectDirectories.clear();
    const auto rememberObjects = [&](auto&& self, const ProjectItem* item,
                                     const QString& bucket) -> void {
        const QString folderPath = project.folderRelPath(project.objectFolder(item));
        data_->savedObjectDirectories.insert(item->guid(),
            folderPath.isEmpty() ? bucket : bucket + QLatin1Char('/') + folderPath);
        for (const auto& child : item->children()) self(self, child.get(), bucket);
    };
    for (const auto* binding : project.allFileBindings())
        rememberObjects(rememberObjects, binding->rootItem.get(), binding->parentFolder);
    data_->dirtyObjectBuckets.clear();
    data_->removedFolderBuckets.clear();
    data_->cachedPendingBuckets.clear();
    data_->hasDirtyFolders = false;
    data_->cachedUnsaved = false;
    data_->syncedRevision = project.registry().revision();
    data_->synced = true;
}

bool FolderSaveState::isFolderDirty(const ProjectData& project, const PhysicalFolder* folder) const
{
    const auto saved = data_->savedFolders.find(folder);
    return saved == data_->savedFolders.end() || saved->second.folder.lock().get() != folder
        || saved->second.path != project.folderBucket(folder) + QLatin1Char('/') + project.folderRelPath(folder);
}

bool FolderSaveState::hasUnsavedChanges(const ProjectData& project) const
{
    data_->sync(project, *this);
    return data_->cachedUnsaved;
}

QSet<QString> FolderSaveState::bucketsWithPendingFileChanges(const ProjectData& project) const
{
    data_->sync(project, *this);
    return data_->cachedPendingBuckets;
}

bool FolderSaveState::stage(const ProjectData& project, const QString& directory, QString* error)
{
    for (auto entry = data_->folders.begin(); entry != data_->folders.end();) {
        if (entry->second.folder.expired()) {
            QDir(entry->second.path).removeRecursively();
            entry = data_->folders.erase(entry);
        } else {
            ++entry;
        }
    }
    for (const auto& bucket : managedBuckets())
        if (!copyTree(QDir(data_->contents.path()).filePath(bucket),
                      QDir(directory).filePath(bucket), {}, error)) return false;

    const auto stageFolder = [&](auto&& self, const std::shared_ptr<PhysicalFolder>& folder,
                                 const QString& bucket) -> bool {
        const QString relativePath = bucket + QLatin1Char('/') + project.folderRelPath(folder.get());
        if (!ProjectDataPolicy::isSafeRelativePath(relativePath)) {
            if (error) *error = QStringLiteral("Invalid project folder location.");
            return false;
        }
        const QString destination = QDir(directory).filePath(relativePath);
        const auto entry = data_->folders.find(folder.get());
        if (entry != data_->folders.end() && entry->second.folder.lock() == folder) {
            if (!copyFiles(entry->second.path, destination, {}, error)) return false;
        } else if (!QDir().mkpath(destination)) {
            if (error) *error = QStringLiteral("Cannot create project folder: %1").arg(relativePath);
            return false;
        }
        for (const auto& child : folder->children)
            if (!self(self, child, bucket)) return false;
        return true;
    };
    for (const auto& binding : project.folders)
        if (!stageFolder(stageFolder, binding.rootFolder, binding.parentFolder)) return false;

    return true;
}

}

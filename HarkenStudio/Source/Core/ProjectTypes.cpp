#include "ProjectTypes.h"

#include "AssetPipeline/AssetRegistry.h"
#include "BucketFolderStore.h"
#include "ItemTypeCatalog.h"
#include "NameValidator.h"
#include "ObjectRegistry.h"
#include "SoundSourceSemantics.h"

#include "Components/VMixNode.h"
#include "Components/VTrack.h"
#include "Components/VSegment.h"

#include <QByteArray>
#include <QDir>
#include <QUuid>

#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <set>

namespace harken::studio {

namespace {

const PhysicalFolder* findFolderChild(const PhysicalFolder* parent, const QString& name)
{
    if (!parent) return nullptr;
    for (const auto& child : parent->children) {
        if (child && child->name.compare(name, Qt::CaseInsensitive) == 0)
            return child.get();
    }
    return nullptr;
}

std::vector<MediaFileRef> mediaFilesForItem(const ProjectItem& item)
{
    std::vector<MediaFileRef> result;
    if (item.type != ProjectItem::Type::Sound) return result;
    const auto* sound = item.comp<VSound>();
    if (!sound) return result;
    const auto append = [&](const SoundSourceSet& set, const QString& language) {
        for (const auto& source : set.entries) {
            MediaFileRef ref;
            ref.sourceID = source.sourceId;
            ref.language = language;
            if (const AssetInfo* asset = AssetRegistry::instance().getAsset(source.sourceId)) {
                ref.relativePath = asset->relativePath;
                ref.lastModified = static_cast<uint64_t>(asset->lastModified);
            }
            result.push_back(std::move(ref));
        }
    };
    append(sound->sources.plain, {});
    for (auto it = sound->sources.localized.cbegin(); it != sound->sources.localized.cend(); ++it)
        append(it.value(), it.key());
    return result;
}

}

ProjectData::RegistryHolder::RegistryHolder()
    : value(std::make_unique<ObjectRegistry>())
{
}

ProjectData::RegistryHolder::~RegistryHolder() = default;

ProjectData::RegistryHolder::RegistryHolder(RegistryHolder&& other) noexcept = default;
ProjectData::RegistryHolder& ProjectData::RegistryHolder::operator=(RegistryHolder&& other) noexcept = default;

ProjectData::ProjectData()
{
    registry_.value->bindProject(this);
}

ProjectData::~ProjectData() = default;

ProjectData::ProjectData(ProjectData&& other) noexcept
    : projectId(std::move(other.projectId))
    , documentHeader(std::move(other.documentHeader))
    , name(std::move(other.name))
    , projectPath(std::move(other.projectPath))
    , sourceAssets(std::move(other.sourceAssets))
    , folders(std::move(other.folders))
    , documentBindings(std::move(other.documentBindings))
    , projectLanguages(std::move(other.projectLanguages))
    , defaultLanguage(std::move(other.defaultLanguage))
    , platforms(std::move(other.platforms))
    , sampleRate(other.sampleRate)
    , channelConfig(other.channelConfig)
    , defaultConversionRefs(std::move(other.defaultConversionRefs))
    , packBuildOutputDir(std::move(other.packBuildOutputDir))
    , buildAutoCleanRedundantExports(other.buildAutoCleanRedundantExports)
    , buildExportProjectData(other.buildExportProjectData)
    , buildExportPackMetadata(other.buildExportPackMetadata)
    , buildExportWaveforms(other.buildExportWaveforms)
    , buildWaveformOutputDir(std::move(other.buildWaveformOutputDir))
    , audioSources(std::move(other.audioSources))
    , actionNames(std::move(other.actionNames))
    , audioFiles(std::move(other.audioFiles))
    , root(std::move(other.root))
    , nextObjectID(other.nextObjectID)
    , layers_(std::move(other.layers_))
    , actions_(std::move(other.actions_))
    , attenuationItems_(std::move(other.attenuationItems_))
    , effectItems_(std::move(other.effectItems_))
    , conversionItems_(std::move(other.conversionItems_))
    , busses_(std::move(other.busses_))
    , variables_(std::move(other.variables_))
    , registry_(std::move(other.registry_))
{
    if (!registry_.value) registry_.value = std::make_unique<ObjectRegistry>();
    registry_.value->bindProject(this);
}

ProjectData& ProjectData::operator=(ProjectData&& other) noexcept
{
    if (this == &other) return *this;
    if (registry_.value) registry_.value->clear();
    projectId = std::move(other.projectId);
    documentHeader = std::move(other.documentHeader);
    name = std::move(other.name);
    projectPath = std::move(other.projectPath);
    sourceAssets = std::move(other.sourceAssets);
    folders = std::move(other.folders);
    documentBindings = std::move(other.documentBindings);
    projectLanguages = std::move(other.projectLanguages);
    defaultLanguage = std::move(other.defaultLanguage);
    platforms = std::move(other.platforms);
    sampleRate = other.sampleRate;
    channelConfig = other.channelConfig;
    defaultConversionRefs = std::move(other.defaultConversionRefs);
    packBuildOutputDir = std::move(other.packBuildOutputDir);
    buildAutoCleanRedundantExports = other.buildAutoCleanRedundantExports;
    buildExportProjectData = other.buildExportProjectData;
    buildExportPackMetadata = other.buildExportPackMetadata;
    buildExportWaveforms = other.buildExportWaveforms;
    buildWaveformOutputDir = std::move(other.buildWaveformOutputDir);
    audioSources = std::move(other.audioSources);
    actionNames = std::move(other.actionNames);
    audioFiles = std::move(other.audioFiles);
    root = std::move(other.root);
    nextObjectID = other.nextObjectID;
    layers_ = std::move(other.layers_);
    actions_ = std::move(other.actions_);
    attenuationItems_ = std::move(other.attenuationItems_);
    effectItems_ = std::move(other.effectItems_);
    conversionItems_ = std::move(other.conversionItems_);
    busses_ = std::move(other.busses_);
    variables_ = std::move(other.variables_);
    registry_ = std::move(other.registry_);
    if (!registry_.value) registry_.value = std::make_unique<ObjectRegistry>();
    registry_.value->bindProject(this);
    return *this;
}

ObjectRegistry& ProjectData::registry()
{
    return *registry_.value;
}

const ObjectRegistry& ProjectData::registry() const
{
    return *registry_.value;
}

const ProjectFileBinding* findFileBindingByRootGuid(ProjectData& project, const QString& guid)
{
    if (guid.isEmpty()) return nullptr;
    const QUuid parsed = QUuid::fromString(guid);
    if (parsed.isNull()) return nullptr;
    ProjectItem* root = project.registry().item(parsed);
    if (!root || root->parent() != nullptr) return nullptr;
    const auto* bucket = project.getBucketForType(root->type);
    if (!bucket) return nullptr;
    if (const auto idx = project.registry().rootBindingIndex(parsed)) {
        if (*idx < bucket->size() && (*bucket)[*idx].rootItem.get() == root)
            return &(*bucket)[*idx];
    }
    for (size_t i = 0; i < bucket->size(); ++i) {
        if ((*bucket)[i].rootItem.get() == root) {
            return &(*bucket)[i];
        }
    }
    return nullptr;
}

QString ProjectData::itemPath(const ProjectItem* item) const
{
    if (!item) return {};
    QStringList segments;
    const ProjectItem* rootItem = item;
    for (const ProjectItem* current = item; current; current = current->parent()) {
        segments.prepend(current->name());
        rootItem = current;
    }
    for (const auto* binding : allFileBindings()) {
        if (binding && binding->rootItem.get() == rootItem) {
            const QString folderPath = folderRelPath(objectFolder(rootItem));
            if (!folderPath.isEmpty()) segments.prepend(folderPath);
            segments.prepend(binding->parentFolder);
            break;
        }
    }
    return segments.join(QLatin1Char('/'));
}

std::vector<ProjectItem*> ProjectData::findItemsBySelector(
    const QString& selector, std::optional<ProjectItem::Type> type) const
{
    std::vector<ProjectItem*> matches;
    if (selector.isEmpty()) return matches;
    QString key = selector.normalized(QString::NormalizationForm_C);
    if (key.startsWith(QStringLiteral("Pack://"))) key.remove(0, 7);
    const bool explicitGuid = key.startsWith(QStringLiteral("guid:"));
    const QUuid guid = QUuid::fromString(explicitGuid ? key.mid(5) : key);
    if (explicitGuid && guid.isNull()) return matches;
    const bool isPath = key.contains(QLatin1Char('/')) || key.contains(QLatin1Char('\\'));
    const QStringList segments = isPath
        ? QDir::fromNativeSeparators(key).split(QLatin1Char('/'), Qt::SkipEmptyParts) : QStringList{};
    const auto visit = [&](auto&& self, ProjectItem* item, qsizetype depth, bool parentMatches) -> void {
        if (!item) return;
        const auto sensitivity = (item->type == ProjectItem::Type::Attenuation
            || item->type == ProjectItem::Type::Effect
            || item->type == ProjectItem::Type::Conversion) ? Qt::CaseInsensitive : Qt::CaseSensitive;
        const QString name = item->name().normalized(QString::NormalizationForm_C);
        const bool pathMatches = parentMatches && depth < segments.size()
            && name.compare(segments[depth], sensitivity) == 0;
        if ((!type || item->type == *type)
            && (!guid.isNull() ? item->guid() == guid
                : (isPath ? pathMatches && depth + 1 == segments.size()
                          : name.compare(key, sensitivity) == 0)))
            matches.push_back(item);
        for (const auto& child : item->children()) self(self, child.get(), depth + 1, pathMatches);
    };
    const auto visitRoot = [&](ProjectItem* root, const QString& parentPath) {
        const auto folders = parentPath.normalized(QString::NormalizationForm_C)
            .split(QLatin1Char('/'), Qt::SkipEmptyParts);
        bool parentMatches = folders.size() < segments.size();
        for (qsizetype i = 0; parentMatches && i < folders.size(); ++i)
            parentMatches = folders[i].compare(segments[i], Qt::CaseInsensitive) == 0;
        visit(visit, root, folders.size(), parentMatches);
    };
    for (const auto* binding : allFileBindings()) {
        if (!binding || !binding->rootItem) continue;
        QString parentPath = binding->parentFolder;
        const QString folderPath = folderRelPath(objectFolder(binding->rootItem.get()));
        if (!folderPath.isEmpty())
            parentPath += QLatin1Char('/') + folderPath;
        visitRoot(binding->rootItem.get(), parentPath);
    }
    return matches;
}

ProjectItem* ProjectData::findItemBySelector(
    const QString& selector, std::optional<ProjectItem::Type> type) const
{
    const auto matches = findItemsBySelector(selector, type);
    return matches.size() == 1 ? matches.front() : nullptr;
}

std::vector<const PhysicalFolder*> ProjectData::folderRootsForBucket(
    const QString& parentFolder) const
{
    std::vector<const PhysicalFolder*> result;
    for (const ProjectFolderBinding& binding : folders) {
        if (binding.parentFolder == parentFolder && binding.rootFolder) {
            result.push_back(binding.rootFolder.get());
        }
    }
    return result;
}

std::vector<PhysicalFolder*> ProjectData::folderRootsForBucket(const QString& parentFolder)
{
    std::vector<PhysicalFolder*> result;
    for (const PhysicalFolder* root :
         static_cast<const ProjectData&>(*this).folderRootsForBucket(parentFolder)) {
        result.push_back(const_cast<PhysicalFolder*>(root));
    }
    return result;
}

const PhysicalFolder* ProjectData::findFolderByPath(const QString& parentFolder,
                                                 const QString& relativePath) const
{
    const QString normalized = QDir::fromNativeSeparators(relativePath);
    const QStringList segments = normalized.split(QChar('/'), Qt::KeepEmptyParts);
    if (segments.isEmpty() || segments.contains(QString()))
        return nullptr;

    const PhysicalFolder* current = nullptr;
    for (const PhysicalFolder* root : folderRootsForBucket(parentFolder)) {
        if (root->name.compare(segments.front(), Qt::CaseInsensitive) == 0) {
            current = root;
            break;
        }
    }
    for (qsizetype i = 1; current && i < segments.size(); ++i)
        current = findFolderChild(current, segments[i]);
    return current;
}

PhysicalFolder* ProjectData::findFolderByPath(const QString& parentFolder,
                                           const QString& relativePath)
{
    return const_cast<PhysicalFolder*>(
        static_cast<const ProjectData&>(*this).findFolderByPath(parentFolder,
                                                                relativePath));
}

PhysicalFolder* ProjectData::ensureFolderPath(const QString& parentFolder,
                                           const QString& relativePath)
{
    const QString normalized = QDir::fromNativeSeparators(relativePath);
    if (parentFolder.isEmpty() || normalized.isEmpty()
        || QDir::isAbsolutePath(normalized)) {
        return nullptr;
    }

    const QStringList segments = normalized.split(QChar('/'), Qt::KeepEmptyParts);
    for (const QString& segment : segments) {
        NameValidator::Result result;
        if (segment == QStringLiteral(".") || segment == QStringLiteral("..")
            || segment.trimmed() != segment || segment.endsWith(QChar('.'))
            || !NameValidator::validateFileName(segment, &result)) {
            return nullptr;
        }
    }

    PhysicalFolder* parent = nullptr;
    QString currentPath;
    for (const QString& segment : segments) {
        currentPath = currentPath.isEmpty()
            ? segment
            : currentPath + QChar('/') + segment;
        PhysicalFolder* folder = findFolderByPath(parentFolder, currentPath);
        if (!folder) {
            auto recovered = std::make_shared<PhysicalFolder>();
            recovered->name = segment;
            recovered->parent = parent;
            folder = recovered.get();
            if (parent) {
                parent->children.push_back(std::move(recovered));
            } else {
                ProjectFolderBinding binding;
                binding.parentFolder = parentFolder;
                binding.rootFolder = std::move(recovered);
                folders.push_back(std::move(binding));
            }
        }
        parent = folder;
    }
    return parent;
}

QString ProjectData::folderRelPath(const PhysicalFolder* folder) const
{
    return folderBucket(folder).isEmpty() ? QString() : BucketFolderStore::folderRelPath(folder);
}

QString ProjectData::folderBucket(const PhysicalFolder* folder) const
{
    if (!folder) return {};
    const auto contains = [&](auto&& self, const PhysicalFolder* current) -> bool {
        if (!current) return false;
        if (current == folder) return true;
        for (const auto& child : current->children)
            if (self(self, child.get())) return true;
        return false;
    };
    for (const ProjectFolderBinding& binding : folders)
        if (contains(contains, binding.rootFolder.get())) return binding.parentFolder;
    return {};
}

const PhysicalFolder* ProjectData::folderForItem(const ProjectItem* item) const
{
    return objectFolder(item);
}

QString ProjectData::objectFilePath(const ProjectItem* item) const
{
    if (!item) return {};
    const auto it = documentBindings.constFind(item->guid());
    return it == documentBindings.cend() ? QString() : it->filePath;
}

PhysicalFolder* ProjectData::objectFolder(const ProjectItem* item) const
{
    if (!item) return nullptr;
    const auto it = documentBindings.constFind(item->guid());
    return it == documentBindings.cend() ? nullptr : it->folder;
}

void ProjectData::setObjectFileLocation(const ProjectItem* item, PhysicalFolder* folder,
                                      const QString& filePath)
{
    if (!item || item->guid().isNull()) return;
    ProjectDocumentBinding binding;
    binding.guid = item->guid();
    binding.parentFolder = ItemTypeCatalog::folderNameOf(ItemTypeCatalog::bucketOf(item->type));
    binding.folder = folder;
    binding.filePath = filePath.isEmpty() ? QString() : QDir::cleanPath(filePath);
    documentBindings.insert(item->guid(), std::move(binding));
}

std::vector<ProjectDocumentBinding*> ProjectData::allDocumentBindings()
{
    std::vector<ProjectDocumentBinding*> result;
    result.reserve(documentBindings.size());
    for (auto it = documentBindings.begin(); it != documentBindings.end(); ++it)
        result.push_back(&it.value());
    return result;
}

std::vector<const ProjectDocumentBinding*> ProjectData::allDocumentBindings() const
{
    std::vector<const ProjectDocumentBinding*> result;
    result.reserve(documentBindings.size());
    for (auto it = documentBindings.cbegin(); it != documentBindings.cend(); ++it)
        result.push_back(&it.value());
    return result;
}

std::vector<const ProjectDocumentBinding*> ProjectData::documentBindingsUnderFolder(
    const PhysicalFolder* folder) const
{
    std::vector<const ProjectDocumentBinding*> result;
    const QString bucket = folderBucket(folder);
    if (bucket.isEmpty()) return result;
    for (const ProjectDocumentBinding* binding : allDocumentBindings()) {
        if (binding->parentFolder != bucket || folderBucket(binding->folder) != bucket) continue;
        for (const PhysicalFolder* owner = binding->folder; owner; owner = owner->parent) {
            if (owner == folder) {
                result.push_back(binding);
                break;
            }
        }
    }
    return result;
}

std::vector<ProjectDocumentBinding*> ProjectData::documentBindingsUnderFolder(
    const PhysicalFolder* folder)
{
    std::vector<ProjectDocumentBinding*> result;
    for (const ProjectDocumentBinding* binding :
         static_cast<const ProjectData&>(*this).documentBindingsUnderFolder(folder))
        result.push_back(const_cast<ProjectDocumentBinding*>(binding));
    return result;
}

QString ProjectData::itemFolderPath(const ProjectItem* item) const
{
    return folderRelPath(folderForItem(item));
}

std::vector<const ProjectFileBinding*> ProjectData::fileBindingsUnderFolder(
    const PhysicalFolder* folder) const
{
    std::vector<const ProjectFileBinding*> result;
    const QString bucket = folderBucket(folder);
    if (bucket.isEmpty()) return result;
    for (const ProjectFileBinding* binding : allFileBindings()) {
        if (!binding || !binding->rootItem || binding->parentFolder != bucket
            || folderBucket(objectFolder(binding->rootItem.get())) != bucket) continue;
        for (const PhysicalFolder* owner = objectFolder(binding->rootItem.get());
             owner; owner = owner->parent) {
            if (owner == folder) {
                result.push_back(binding);
                break;
            }
        }
    }
    return result;
}

std::vector<MediaFileRef> collectMediaFiles(const ProjectItem* root)
{
    std::vector<MediaFileRef> result;
    if (!root) return result;
    std::function<void(const ProjectItem*)> collect = [&](const ProjectItem* item) {
        if (item->type == ProjectItem::Type::Sound) {
            auto refs = mediaFilesForItem(*item);
            result.insert(result.end(), refs.begin(), refs.end());
        }
        for (const auto& child : item->children())
            collect(child.get());
    };
    collect(root);
    return result;
}

std::vector<uint32_t> getOwnedMedia(const ProjectItem* root)
{
    std::vector<uint32_t> result;
    for (const MediaFileRef& ref : collectMediaFiles(root))
        if (ref.sourceID != 0) result.push_back(ref.sourceID);
    return result;
}

bool ownsMedia(const ProjectItem* root, uint32_t sourceID)
{
    if (sourceID == 0) return false;
    const auto ids = getOwnedMedia(root);
    return std::find(ids.begin(), ids.end(), sourceID) != ids.end();
}

const MediaFileRef* getMediaRef(const ProjectItem* root, uint32_t sourceID)
{
    static thread_local std::vector<MediaFileRef> cachedMediaFiles;
    if (!root) return nullptr;
    cachedMediaFiles = collectMediaFiles(root);
    for (const MediaFileRef& ref : cachedMediaFiles)
        if (ref.sourceID == sourceID) return &ref;
    return nullptr;
}

QString ProjectItem::objectPath() const
{
    QStringList names;
    for (const auto* item = this; item; item = item->parent_)
        names.prepend(item->name_);
    return QLatin1Char('\\') + names.join(QLatin1Char('\\'));
}

ProjectItem* findItemByObjectID(ProjectItem* root, uint32_t objectID)
{
    if (!root) return nullptr;
    if (root->objectID == objectID) return root;

    for (const auto& child : root->children())
    {
        if (ProjectItem* found = findItemByObjectID(child.get(), objectID))
        {
            return found;
        }
    }
    return nullptr;
}

ProjectItem* findItemByAuthoringHandle(ProjectItem* root, uint32_t authoringHandle)
{
    return findItemByObjectID(root, authoringHandle);
}

ProjectItem* findItemByAuthoringHandleInProject(ProjectData* project, uint32_t authoringHandle)
{
    if (!project || authoringHandle == 0) return nullptr;

    for (const auto* binding : project->allFileBindings())
    {
        if (!binding || !binding->rootItem) continue;
        if (ProjectItem* found = findItemByAuthoringHandle(binding->rootItem.get(), authoringHandle))
        {
            return found;
        }
    }
    return nullptr;
}


}

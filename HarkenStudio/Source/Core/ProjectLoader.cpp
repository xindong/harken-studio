#include "ProjectLoader.h"
#include "ProjectLoaderPrivate.h"

#include "Core/AssetPipeline/AssetRegistry.h"
#include "Core/BucketFolderStore.h"
#include "Core/Components/VBus.h"
#include "Core/Components/VSound.h"
#include "Core/Components/VVariable.h"
#include "Core/FieldGroupDerivedView.h"
#include "Core/FieldGroupEditing.h"
#include "Core/FieldGroupProjectAdapter.h"
#include "Core/FolderSaveState.h"
#include "Core/DetachedItemBuilder.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/ObjectRegistry.h"
#include "Core/PlaybackReferenceValidation.h"
#include "Core/ProjectContract.h"
#include "Core/ProjectDocument.h"
#include "Core/ProjectIssue.h"
#include "Core/ProjectPlatform.h"
#include "Core/ProjectUpgradeManager.h"
#include "Core/VariableSemantics.h"

#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QHash>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <iterator>
#include <limits>
#include <unordered_map>
#include <utility>

namespace harken::studio {

struct ProjectLoaderAccess
{
    static bool appendLoadedRoot(ObjectRegistry& registry, std::shared_ptr<ProjectItem> item,
                                 ItemTypeCatalog::Bucket bucket)
    {
        return registry.appendLoadedRoot(std::move(item), bucket);
    }

    static void clearBucket(ObjectRegistry& registry, ItemTypeCatalog::Bucket bucket)
    {
        registry.clearBucket(bucket);
    }
};

namespace ProjectLoaderInternal {

bool takeDocument(ProjectSerializer& serializer, const QString& path,
                  QByteArray* bytes, QJsonObject* object)
{
    return serializer.takeCachedDocument(path, bytes, object);
}

constexpr const char* kActionsFolder = ItemTypeCatalog::kActionsFolderName;

QString actionsRootDir(const QString& projectRoot)
{
    return QDir(projectRoot).filePath(kActionsFolder);
}

std::shared_ptr<ProjectItem> loadOneActionFile(const QFileInfo& fileInfo,
                                              ProjectSerializer& serializer)
{
    QByteArray data;
    QJsonObject documentObject;
    if (!takeDocument(serializer, fileInfo.absoluteFilePath(), &data, &documentObject)) {
        qWarning() << "[ActionLoader] Failed to open" << fileInfo.absoluteFilePath();
        return nullptr;
    }
    ProjectDocumentData document;
    QString documentError;
    if (!ProjectDocument::parse(documentObject, QStringLiteral("project.action"),
                                &document, &documentError)) {
        qWarning() << "[ActionLoader]" << documentError << "in"
                   << fileInfo.absoluteFilePath();
        return nullptr;
    }
    const QJsonObject obj = document.content;

    auto ev = std::make_shared<ProjectItem>(QString(), ProjectItem::Type::Action);
    if (!serializer.actionPackFromJson(obj, *ev)) {
        qWarning() << "[ActionLoader] actionPackFromJson rejected payload in"
                   << fileInfo.absoluteFilePath();
        return nullptr;
    }

    ev->documentHeader = document.header;
    serializer.recordLoadedDocument(fileInfo.absoluteFilePath(), data);

    return ev;
}

bool loadActions(const QString& projectRoot, ProjectData& project,
                 ProjectSerializer& serializer, QString* errOut)
{
    const QString rootDir = actionsRootDir(projectRoot);
    if (!QDir(rootDir).exists()) {
        return true;
    }

    auto folders = BucketFolderStore::scanFolderTree(
        rootDir, QString::fromLatin1(kActionsFolder));
    project.folders.insert(project.folders.end(),
                           std::make_move_iterator(folders.begin()),
                           std::make_move_iterator(folders.end()));

    QDirIterator it(rootDir,
                    QStringList() << QStringLiteral("*.vp"),
                    QDir::Files,
                    QDirIterator::Subdirectories);
    int loaded = 0;
    int failed = 0;
    while (it.hasNext()) {
        it.next();
        const QFileInfo fi = it.fileInfo();
        auto ev = loadOneActionFile(fi, serializer);
        if (!ev) {
            ++failed;
            continue;
        }
        ev->parentRef = ParentRef{};
        PhysicalFolder* folder = project.findFolderByPath(
            QString::fromLatin1(kActionsFolder), QDir(rootDir).relativeFilePath(fi.absolutePath()));
        project.setObjectFileLocation(ev.get(), folder, fi.absoluteFilePath());
        if (!ProjectLoaderAccess::appendLoadedRoot(project.registry(), std::move(ev), ItemTypeCatalog::Bucket::Actions))
            ++failed;
        else
            ++loaded;
    }

    qDebug() << "[ActionLoader] Loaded" << loaded << "actions as bindings under" << rootDir;
    if (failed > 0) {
        if (errOut)
            *errOut = QStringLiteral("Actions contains %1 unreadable or invalid Pack file(s)")
                          .arg(failed);
        return false;
    }
    return true;
}

const std::vector<SingleObjHierarchySpec>& s3Specs()
{
    static const std::vector<SingleObjHierarchySpec> specs = {
        { QStringLiteral("Attenuations"),    ProjectItem::Type::Attenuation },
        { QStringLiteral("Conversions"),     ProjectItem::Type::Conversion },
        { QLatin1String(ItemTypeCatalog::kEffectsFolderName), ProjectItem::Type::Effect },
        { QLatin1String(ItemTypeCatalog::kVariablesFolderName),
                                             ProjectItem::Type::Variable },
    };
    return specs;
}

QString s3RootDir(const QString& projectRoot, const SingleObjHierarchySpec& spec)
{
    return QDir(projectRoot).filePath(spec.folderName);
}

QString s3DocumentType(const SingleObjHierarchySpec& spec)
{
    switch (spec.topType) {
    case ProjectItem::Type::Attenuation: return QStringLiteral("project.attenuation");
    case ProjectItem::Type::Conversion: return QStringLiteral("project.conversion");
    case ProjectItem::Type::Effect: return QStringLiteral("project.effect");
    case ProjectItem::Type::Variable: return QStringLiteral("project.variable");
    default: return {};
    }
}

void rebindOwner(ProjectItem& node, ProjectItem* parent)
{
    const bool ok = DetachedItemBuilder::rebindTree(node, parent);
    Q_ASSERT(ok);
}

bool loadS3PayloadByType(const SingleObjHierarchySpec& spec,
                         const QJsonObject& obj,
                         ProjectItem& item,
                         ProjectSerializer& serializer)
{
    switch (spec.topType) {
    case ProjectItem::Type::Attenuation:
        return serializer.attenuationPackFromJson(obj, item);
    case ProjectItem::Type::Conversion:
        return serializer.conversionPackFromJson(obj, item);
    case ProjectItem::Type::Effect:
        return serializer.effectPackFromJson(obj, item);
    case ProjectItem::Type::Variable:
        return serializer.variablePackFromJson(obj, item);
    default:
        qWarning() << "[S3Loader] Unhandled topType in dispatch:"
                   << static_cast<int>(spec.topType);
        return false;
    }
}

std::shared_ptr<ProjectItem> loadOneS3File(const SingleObjHierarchySpec& spec,
                                           const QFileInfo& fileInfo,
                                           ProjectSerializer& serializer)
{
    QByteArray data;
    QJsonObject documentObject;
    if (!takeDocument(serializer, fileInfo.absoluteFilePath(), &data, &documentObject)) {
        qWarning() << "[S3Loader]" << spec.folderName << "open failed:" << fileInfo.absoluteFilePath();
        return nullptr;
    }
    ProjectDocumentData document;
    QString documentError;
    if (!ProjectDocument::parse(documentObject, s3DocumentType(spec),
                                &document, &documentError)) {
        qWarning() << "[S3Loader]" << documentError << "in"
                   << fileInfo.absoluteFilePath();
        return nullptr;
    }
    const QJsonObject obj = document.content;

    const QString storedType = obj.value("type").toString();
    if (storedType != ItemTypeCatalog::canonicalName(spec.topType)) {
        qWarning() << "[S3Loader] Skipping wrong-typed vp under" << spec.folderName << ":"
                   << fileInfo.absoluteFilePath() << "type=" << storedType;
        return nullptr;
    }

    auto item = std::make_shared<ProjectItem>(QString(), spec.topType);
    if (!loadS3PayloadByType(spec, obj, *item, serializer)) {
        qWarning() << "[S3Loader] serializer rejected payload:" << fileInfo.absoluteFilePath();
        return nullptr;
    }

    item->documentHeader = document.header;

    serializer.recordLoadedDocument(fileInfo.absoluteFilePath(), data);
    return item;
}

bool loadS3Hierarchy(const QString& projectRoot,
                     const SingleObjHierarchySpec& spec,
                     ProjectData& project,
                     ProjectSerializer& serializer,
                     QString* errOut)
{
    const QString rootDir = s3RootDir(projectRoot, spec);
    if (!QDir(rootDir).exists()) {
        return true;
    }

    auto folders = BucketFolderStore::scanFolderTree(rootDir, spec.folderName);
    project.folders.insert(project.folders.end(),
                           std::make_move_iterator(folders.begin()),
                           std::make_move_iterator(folders.end()));

    const auto* bucket = project.getBucketForFolder(spec.folderName);
    if (!bucket) {
        qCritical() << "[S3Loader] No bucket for folder" << spec.folderName
                    << "-- bindings would be dropped on the floor.";
        return false;
    }
    const ItemTypeCatalog::Bucket targetBucket = ItemTypeCatalog::bucketOf(spec.topType);

    QDirIterator it(rootDir,
                    QStringList() << QStringLiteral("*.vp"),
                    QDir::Files,
                    QDirIterator::Subdirectories);
    int loaded = 0;
    int failed = 0;
    while (it.hasNext()) {
        it.next();
        const QFileInfo fi = it.fileInfo();
        auto top = loadOneS3File(spec, fi, serializer);
        if (!top) {
            ++failed;
            continue;
        }
        rebindOwner(*top, nullptr);
        top->parentRef = ParentRef{};
        PhysicalFolder* folder = project.findFolderByPath(
            spec.folderName, QDir(rootDir).relativeFilePath(fi.absolutePath()));
        project.setObjectFileLocation(top.get(), folder, fi.absoluteFilePath());
        if (!ProjectLoaderAccess::appendLoadedRoot(project.registry(), std::move(top), targetBucket))
            ++failed;
        else
            ++loaded;
    }
    qDebug() << "[S3Loader]" << spec.folderName << "loaded" << loaded << "top-level objects";
    if (failed > 0) {
        if (errOut)
            *errOut = QStringLiteral("%1 contains %2 unreadable or invalid Pack file(s)")
                          .arg(spec.folderName).arg(failed);
        return false;
    }
    return true;
}

constexpr const char* kBusFolder = ItemTypeCatalog::kBussesFolderName;

QString busFolderAbs(const QString& projectRoot)
{
    return QDir(projectRoot).filePath(kBusFolder);
}

enum class LoadOneBusPackResult { Ok, Skip, Fail };

LoadOneBusPackResult loadOneBusPack(const QFileInfo& fileInfo,
                   ProjectItem& scratchRoot,
                   ProjectData& project,
                   ProjectSerializer& serializer,
                   QHash<QUuid, QUuid>& outParentEdges)
{
    QByteArray bytes;
    QJsonObject documentObject;
    if (!takeDocument(serializer, fileInfo.absoluteFilePath(), &bytes, &documentObject)) {
        qWarning() << "[BussesPack] open failed:" << fileInfo.absoluteFilePath();
        return LoadOneBusPackResult::Fail;
    }
    ProjectDocumentData document;
    QString documentError;
    if (!ProjectDocument::parse(documentObject, QStringLiteral("project.bus"),
                                &document, &documentError)) {
        qWarning() << "[BussesPack]" << documentError << "in"
                   << fileInfo.absoluteFilePath();
        return LoadOneBusPackResult::Fail;
    }
    const QJsonObject root = document.content;
    if (root.value(QStringLiteral("type")).toString() != QStringLiteral("Bus"))
        return LoadOneBusPackResult::Skip;

    ProjectItem* item = serializer.busPackFromJson(
        root, scratchRoot, outParentEdges);
    if (!item) {
        qWarning() << "[BussesPack] Serializer rejected payload:"
                   << fileInfo.absoluteFilePath();
        return LoadOneBusPackResult::Fail;
    }
    item->documentHeader = document.header;
    project.setObjectFileLocation(item, nullptr, fileInfo.absoluteFilePath());
    serializer.recordLoadedDocument(fileInfo.absoluteFilePath(), bytes);
    return LoadOneBusPackResult::Ok;
}

bool loadBussesPacksImpl(const QString& projectRoot,
                              ProjectData& project,
                              ProjectSerializer& serializer,
                              QString* errOut)
{
    ProjectLoaderAccess::clearBucket(project.registry(), ItemTypeCatalog::Bucket::Busses);

    QDir dir(busFolderAbs(projectRoot));
    if (!dir.exists()) {
        return true;
    }

    const QFileInfoList files =
        dir.entryInfoList(QStringList() << QStringLiteral("*.vp"), QDir::Files);

    auto scratchRoot = std::make_shared<ProjectItem>(
        QStringLiteral("__bus_scratch__"), ProjectItem::Type::None);

    QHash<QUuid, QUuid> parentEdges;

    int loaded = 0;
    int failed = 0;
    for (const QFileInfo& fi : files) {
        const LoadOneBusPackResult result =
            loadOneBusPack(fi, *scratchRoot, project, serializer, parentEdges);
        if (result == LoadOneBusPackResult::Fail) {
            if (errOut) {
                *errOut = QStringLiteral("Rejected bus Pack file: %1")
                              .arg(fi.absoluteFilePath());
            }
            return false;
        }
        if (result == LoadOneBusPackResult::Ok)
            ++loaded;
        else
            ++failed;
    }

    auto isEdgeRoot = [&parentEdges](const ProjectItem* p) -> bool {
        return p && !parentEdges.contains(p->guid());
    };

    QHash<QUuid, std::shared_ptr<ProjectItem>> byGuid;
    std::shared_ptr<ProjectItem> masterPtr;
    int rootCount = 0;
    for (const auto& child : scratchRoot->children()) {
        if (!child) continue;
        if (!child->comp<harken::studio::VBus>()) continue;
        const QUuid guid = child->guid();
        if (guid.isNull() || byGuid.contains(guid)) {
            ++failed;
            if (errOut)
                *errOut = QStringLiteral("Busses contains a missing or duplicate guid");
            continue;
        }
        byGuid.insert(guid, child);
        if (isEdgeRoot(child.get())) {
            ++rootCount;
            if (!masterPtr) masterPtr = child;
        }
    }

    qDebug() << "[BussesPack] loadBussesPacks scanned" << files.size()
              << "files, loaded" << loaded << "Bus Packs;"
              << "rootCount=" << rootCount;

    if (loaded != files.size() || failed > 0) {
        if (errOut)
            *errOut = QStringLiteral("Busses contains %1 unreadable or invalid Pack file(s)")
                          .arg(files.size() - loaded + failed);
        return false;
    }

    if (rootCount != 1) {
        if (errOut)
            *errOut = QStringLiteral(
                "Busses has %1 root Bus Packs; exactly 1 expected.")
                .arg(rootCount);
        return false;
    }

    if (masterPtr) {
        std::vector<std::shared_ptr<ProjectItem>> packs(
            scratchRoot->children().begin(), scratchRoot->children().end());
        if (!DetachedItemBuilder::clearChildren(*scratchRoot))
            return false;
        for (auto& pack : packs) {
            if (pack.get() == masterPtr.get()) continue;
            const QUuid parentGuid = parentEdges.value(pack->guid());
            const auto pit = byGuid.constFind(parentGuid);
            const bool resolved =
                (pit != byGuid.cend() && pit.value().get() != pack.get());
            if (!resolved) {
                qWarning() << "[BussesPack] Bus" << pack->name()
                           << "has unresolved parent guid" << parentGuid;
                if (errOut)
                    *errOut = QStringLiteral("Busses contains an unresolved parent reference");
                return false;
            }
            ProjectItem* parentItem = pit.value().get();
            if (!DetachedItemBuilder::attachChild(*parentItem, pack))
                return false;
        }
        if (!ProjectLoaderAccess::appendLoadedRoot(project.registry(), masterPtr, ItemTypeCatalog::Bucket::Busses))
            return false;
    }

    return true;
}

QString layersFolderAbs(const QString& projectRoot)
{
    return QDir(projectRoot).filePath(ItemTypeCatalog::kLayersFolderName);
}

bool isLayersBucketRootType(ProjectItem::Type t)
{
    return ItemTypeCatalog::bucketOf(t) == ItemTypeCatalog::Bucket::Layers;
}

bool loadOneLayerPack(const QFileInfo& fileInfo,
                          ObjectRegistry& registry,
                          ProjectSerializer& serializer,
                          std::shared_ptr<ProjectItem>& outLayer,
                          QUuid& outParentGuid,
                          bool& outIsRoot,
                          int& outOrder)
{
    outLayer.reset();
    outParentGuid = QUuid{};
    outIsRoot = false;
    outOrder = std::numeric_limits<int>::max();

    QByteArray bytes;
    QJsonObject documentObject;
    if (!takeDocument(serializer, fileInfo.absoluteFilePath(), &bytes, &documentObject)) {
        qWarning() << "[LayersPack] open failed:" << fileInfo.absoluteFilePath();
        return false;
    }
    ProjectDocumentData document;
    QString documentError;
    if (!ProjectDocument::parse(documentObject, QStringLiteral("project.layer"),
                                &document, &documentError)) {
        qWarning() << "[LayersPack]" << documentError << "in"
                   << fileInfo.absoluteFilePath();
        return false;
    }
    const QJsonObject root = document.content;

    const auto headerType = ItemTypeCatalog::parseTypeName(
        root.value(QStringLiteral("type")).toString(), Qt::CaseSensitive, false);
    if (!headerType || !isLayersBucketRootType(*headerType)) {
        qWarning() << "[LayersPack] Skipping non-Layers-bucket Pack (type="
                   << root.value(QStringLiteral("type")).toString() << "):"
                   << fileInfo.absoluteFilePath();
        return false;
    }

    const QJsonObject dataObj = root;
    if (dataObj.isEmpty()) {
        qWarning() << "[LayersPack] Missing or empty `data` payload in"
                   << fileInfo.absoluteFilePath();
        return false;
    }

    auto layer = std::make_shared<ProjectItem>(QString{}, *headerType);
    if (!serializer.audioPackItemFromJson(dataObj, *layer)) {
        qWarning() << "[LayersPack] audioItemFromJson failed for"
                   << fileInfo.absoluteFilePath();
        return false;
    }

    layer->documentHeader = document.header;
    const auto payloadType = ItemTypeCatalog::parseTypeName(
        dataObj.value(QStringLiteral("type")).toString(),
        Qt::CaseSensitive, false);
    if (!payloadType || !isLayersBucketRootType(*payloadType)) {
        qWarning() << "[LayersPack] Bucket root payload type"
                   << dataObj.value(QStringLiteral("type")).toString()
                   << "is not a Layers bucket root in"
                   << fileInfo.absoluteFilePath() << "-- rejecting.";
        return false;
    }
    if (!root.value(QStringLiteral("guid")).isString()) {
        qWarning() << "[LayersPack] Missing Layer guid in"
                   << fileInfo.absoluteFilePath();
        return false;
    }
    const QUuid parsedGuid = QUuid::fromString(root.value(QStringLiteral("guid")).toString());
    if (!DetachedItemBuilder::setIdentity(*layer, parsedGuid, layer->name()))
        return false;
    if (layer->guid().isNull()) {
        qWarning() << "[LayersPack] Invalid Layer guid in"
                   << fileInfo.absoluteFilePath();
        return false;
    }
    outOrder = root.value(QStringLiteral("order"))
                   .toInt(std::numeric_limits<int>::max());

    const auto ref = ParentRef::fromJson(root.value(QStringLiteral("parentRef")).toObject());
    if (!ref) {
        qWarning() << "[LayersPack] Unknown parentRef.kind in"
                   << fileInfo.absoluteFilePath() << "-- rejecting.";
        return false;
    }
    if (ref->isRoot()) {
        outIsRoot = true;
    } else if (ref->kind == ParentRef::Kind::Item) {
        outParentGuid = ref->guid;
        if (outParentGuid.isNull()) {
            qWarning() << "[LayersPack] item parentRef missing/invalid id in"
                       << fileInfo.absoluteFilePath();
            return false;
        }
    } else {
        qWarning() << "[LayersPack] Unexpected parentRef.kind in"
                   << fileInfo.absoluteFilePath();
        return false;
    }

    if (outIsRoot) {
        layer->parentRef = ParentRef{};
        layer->parentRef.kind = ParentRef::Kind::Root;
    } else {
        layer->parentRef.kind = ParentRef::Kind::Item;
        layer->parentRef.guid = outParentGuid;
    }

    serializer.recordLoadedDocument(fileInfo.absoluteFilePath(), bytes);
    outLayer = layer;
    return true;
}

bool loadLayersPacksImpl(const QString& projectRoot,
                                ProjectData& project,
                                ProjectSerializer& serializer,
                                QString* errOut,
                                int* failedOut)
{
    const QString rootDir = layersFolderAbs(projectRoot);
    if (!QDir(rootDir).exists()) {
        return true;
    }

    auto folders = BucketFolderStore::scanFolderTree(
        rootDir, QString::fromLatin1(ItemTypeCatalog::kLayersFolderName));
    project.folders.insert(project.folders.end(),
                           std::make_move_iterator(folders.begin()),
                           std::make_move_iterator(folders.end()));

    struct LoadedLayer
    {
        std::shared_ptr<ProjectItem> layer;
        QUuid parentGuid;
        bool isRoot = false;
        int order = std::numeric_limits<int>::max();
    };

    QFileInfoList files;
    QDirIterator iterator(rootDir, QStringList() << QStringLiteral("*.vp"),
                          QDir::Files, QDirIterator::Subdirectories);
    while (iterator.hasNext()) {
        iterator.next();
        files.push_back(iterator.fileInfo());
    }

    std::vector<LoadedLayer> loaded;
    loaded.reserve(static_cast<size_t>(files.size()));
    QHash<QString, ProjectItem*> guidToItem;
    guidToItem.reserve(files.size() * 2);

    int failed = 0;
    for (const QFileInfo& fi : files) {
        LoadedLayer ll;
        if (!loadOneLayerPack(fi, project.registry(), serializer, ll.layer, ll.parentGuid, ll.isRoot,
                              ll.order)) {
            ++failed;
            continue;
        }
        if (!ll.layer) {
            ++failed;
            continue;
        }
        const QString key = ll.layer->guid().toString(QUuid::WithoutBraces);
        if (guidToItem.contains(key)) {
            qWarning() << "[LayersPack] Duplicate Layer GUID" << key
                       << "in" << fi.absoluteFilePath();
            ++failed;
            continue;
        }
        project.setObjectFileLocation(ll.layer.get(), project.findFolderByPath(
            QString::fromLatin1(ItemTypeCatalog::kLayersFolderName),
            QDir(rootDir).relativeFilePath(fi.absolutePath())), fi.absoluteFilePath());
        guidToItem.insert(key, ll.layer.get());
        loaded.push_back(std::move(ll));
    }

    int rootCount = 0;
    int childCount = 0;
    int orphanCount = 0;
    for (auto& ll : loaded) {
        if (ll.isRoot) {
            if (!DetachedItemBuilder::setParent(*ll.layer, nullptr)) {
                ++failed;
                continue;
            }
            ++rootCount;
            continue;
        }
        const QString key = ll.parentGuid.toString(QUuid::WithoutBraces);
        auto it = guidToItem.find(key);
        if (it != guidToItem.end()) {
            ProjectItem* parent = it.value();
            if (!DetachedItemBuilder::attachChild(*parent, ll.layer)) {
                ++failed;
                continue;
            }
            ++childCount;
        } else {
            qWarning() << "[LayersPack] Orphan Layer" << ll.layer->name()
                       << "guid=" << ll.layer->guid().toString(QUuid::WithoutBraces)
                       << "missing parent_guid=" << key;
            ++orphanCount;
        }
    }

    QHash<const ProjectItem*, int> orderOf;
    orderOf.reserve(static_cast<int>(loaded.size()));
    for (const auto& ll : loaded)
        orderOf.insert(ll.layer.get(), ll.order);
    const auto byOrder = [&orderOf](const std::shared_ptr<ProjectItem>& a,
                                    const std::shared_ptr<ProjectItem>& b) {
        return orderOf.value(a.get(), std::numeric_limits<int>::max())
             < orderOf.value(b.get(), std::numeric_limits<int>::max());
    };
    for (auto& ll : loaded) {
        const bool sorted = DetachedItemBuilder::sortChildren(*ll.layer, byOrder);
        Q_ASSERT(sorted);
    }

    for (auto& ll : loaded) {
        rebindOwner(*ll.layer, ll.layer->parent());
    }

    std::vector<LoadedLayer*> rootPacks;
    rootPacks.reserve(loaded.size());
    for (auto& ll : loaded)
        if (ll.isRoot) rootPacks.push_back(&ll);
    std::stable_sort(rootPacks.begin(), rootPacks.end(),
                     [](const LoadedLayer* a, const LoadedLayer* b) {
                         return a->order < b->order;
                     });

    for (LoadedLayer* ll : rootPacks) {
        if (!ProjectLoaderAccess::appendLoadedRoot(project.registry(), std::move(ll->layer), ItemTypeCatalog::Bucket::Layers))
            ++failed;
    }

    qDebug() << "[LayersPack] loadLayersPacks scanned" << files.size()
             << "files, loaded" << loaded.size() << "Layers"
             << "(roots=" << rootCount << ", children=" << childCount
             << ", orphans=" << orphanCount << ")";

    if (failedOut)
        *failedOut = failed + orphanCount;
    if (failed > 0) {
        if (errOut)
            *errOut = QStringLiteral("Layers contains %1 unreadable or invalid Pack file(s)")
                          .arg(failed);
        return false;
    }
    if (orphanCount > 0) {
        if (errOut)
            *errOut = QStringLiteral("Layers has %1 orphan Layer(s) -- parent_guid not found.")
                          .arg(orphanCount);
        return false;
    }
    return true;
}

}

bool reviewRegisteredProject(ProjectData& project, QString* error, QStringList* diagnostics)
{
    if (!ProjectPlatformSemantics::validatePlatforms(project.platforms, error)) return false;
    for (auto it = project.defaultConversionRefs.cbegin(); it != project.defaultConversionRefs.cend(); ++it) {
        if (!ProjectPlatformSemantics::find(project.platforms, it.key())) {
            if (error) *error = QStringLiteral("Default Conversion references an unknown platform");
            return false;
        }
    }

    QHash<QUuid, VVariable*> variables;
    std::vector<ProjectItem*> variableItems;
    for (ProjectItem* item : project.registry().itemsOfType(ProjectItem::Type::Variable)) {
        if (!item || !item->comp<VVariable>()) continue;
        variables.insert(item->guid(), item->comp<VVariable>());
        variableItems.push_back(item);
    }
    std::sort(variableItems.begin(), variableItems.end(), [](const ProjectItem* left, const ProjectItem* right) {
        return left->name().localeAwareCompare(right->name()) < 0;
    });

    QHash<QUuid, const ProjectItem*> targets;
    std::vector<const ProjectItem*> owners;
    QMap<QString, QJsonObject> platformDocuments;
    QStringList labelDiagnostics;
    QSet<const ProjectItem*> visited;
    const auto visit = [&](auto&& self, ProjectItem* item) -> bool {
        if (!item || visited.contains(item)) {
            if (error) {
                *error = QStringLiteral("Invalid candidate object tree at '%1' (%2)")
                             .arg(item ? item->name() : QStringLiteral("<null>"),
                                  item ? item->guid().toString(QUuid::WithoutBraces) : QString());
            }
            return false;
        }
        visited.insert(item);
        if (!item->guid().isNull() && !targets.contains(item->guid()))
            targets.insert(item->guid(), item);
        owners.push_back(item);
        VariableSemantics::restoreItemLabelReferences(*item, variables, labelDiagnostics);
        ProjectPlatformSemantics::collectPlatformReferenceDocument(*item, platformDocuments);
        for (const auto& child : item->children()) {
            if (!child) continue;
            if (!self(self, child.get())) return false;
        }
        return true;
    };
    if (project.root && !visit(visit, project.root.get())) return false;
    for (const auto* binding : project.allFileBindings()) {
        if (binding && binding->rootItem && !visited.contains(binding->rootItem.get())
            && !visit(visit, binding->rootItem.get()))
            return false;
    }
    VariableSemantics::appendVariableLabelDiagnostics(variableItems, labelDiagnostics);
    if (diagnostics) diagnostics->append(labelDiagnostics);
    if (!validatePlaybackIndex(owners, targets, error, nullptr)) {
        if (error) {
            *error = projectIssueCode(ProjectIssue::InvalidPlaybackReference)
                + QStringLiteral(": ") + *error;
        }
        return false;
    }
    if (error) error->clear();
    const QJsonObject root{{QStringLiteral("deployPlatforms"),
                            ProjectPlatformSemantics::platformsToJson(project.platforms)}};
    const QStringList platformErrors = ProjectPlatformSemantics::validateDocuments(root, platformDocuments);
    if (!platformErrors.isEmpty()) {
        if (error) *error = platformErrors.first();
        return false;
    }
    return true;
}

PreparedProject::PreparedProject() = default;

PreparedProject::PreparedProject(PreparedProject&& other) noexcept
    : instance(std::move(other.instance)),
      project(std::move(other.project)),
      folderSaveState(std::move(other.folderSaveState)),
      integrityScanner(std::move(other.integrityScanner)),
      integrityReport(std::move(other.integrityReport)),
      assets(std::move(other.assets)),
      loadedDocuments(std::move(other.loadedDocuments)),
      validationContext(std::move(other.validationContext)),
      diagnostics(std::move(other.diagnostics)),
      error(std::move(other.error)),
      rebuildAssetRegistry(other.rebuildAssetRegistry),
      audioLoadFailures(other.audioLoadFailures),
      upgrade(std::move(other.upgrade)),
      upgradePending(other.upgradePending)
{
    other.upgradePending = false;
}

PreparedProject& PreparedProject::operator=(PreparedProject&& other) noexcept
{
    if (this == &other)
        return *this;
    rollbackUpgrade();
    project = std::move(other.project);
    folderSaveState = std::move(other.folderSaveState);
    integrityScanner = std::move(other.integrityScanner);
    integrityReport = std::move(other.integrityReport);
    assets = std::move(other.assets);
    loadedDocuments = std::move(other.loadedDocuments);
    validationContext = std::move(other.validationContext);
    diagnostics = std::move(other.diagnostics);
    error = std::move(other.error);
    rebuildAssetRegistry = other.rebuildAssetRegistry;
    audioLoadFailures = other.audioLoadFailures;
    upgrade = std::move(other.upgrade);
    upgradePending = other.upgradePending;
    other.upgradePending = false;
    instance = std::move(other.instance);
    return *this;
}

PreparedProject::~PreparedProject()
{
    rollbackUpgrade();
}

void PreparedProject::rollbackUpgrade()
{
    if (!upgradePending)
        return;
    QString rollbackError;
    if (!ProjectUpgradeManager().rollback(upgrade, &rollbackError))
        qCritical() << "[ProjectManager] Failed to roll back uncommitted project upgrade:"
                    << rollbackError;
    upgradePending = false;
}

PreparedProject ProjectLoader::prepareProject(const QString& filePath,
                                               bool allowUpgrade,
                                               ProjectUpgradeProgressCallback upgradeProgress,
                                               ProjectUpgradeApprovalCallback upgradeApproval,
                                               std::function<bool()> cancelled,
                                               ProjectContractReadContext* context,
                                               ProjectSerializer::LoadMode mode)
{
    if (cancelled && cancelled())
        return {};
    PreparedProject prepared;
    if (!context && mode == ProjectSerializer::LoadMode::RecoverTransactions)
        context = &prepared.validationContext;
    prepared.project = std::make_unique<ProjectData>();
    ProjectSerializer serializer;
    if (!serializer.loadProject(filePath, *prepared.project, allowUpgrade,
                                std::move(upgradeProgress),
                                std::move(upgradeApproval), context, mode)) {
        prepared.error = serializer.lastError();
        prepared.project.reset();
        return prepared;
    }
    prepared.upgrade = serializer.upgradeResult();
    prepared.upgradePending = prepared.upgrade.ok && prepared.upgrade.changed;
    if (cancelled && cancelled())
        return {};

    const QString projectRoot = QFileInfo(prepared.project->projectPath).absolutePath();
    const bool registryLoaded = (!prepared.upgradePending || prepared.upgrade.migratedAssetRegistry) &&
        AssetRegistry::loadSnapshotFromFile(projectRoot, prepared.assets);
    prepared.rebuildAssetRegistry = AssetRegistry::reconcileSnapshot(
        projectRoot, prepared.project->sourceAssets, prepared.assets,
        mode == ProjectSerializer::LoadMode::RecoverTransactions) || !registryLoaded;
    if (cancelled && cancelled())
        return {};

    QString busError;
    if (!ProjectLoaderInternal::loadBussesPacksImpl(projectRoot, *prepared.project, serializer, &busError)) {
        prepared.error = busError.isEmpty()
                             ? QStringLiteral("Failed to load Busses")
                             : busError;
        prepared.project.reset();
        return prepared;
    }
    if (cancelled && cancelled())
        return {};
    QString actionError;
    if (!ProjectLoaderInternal::loadActions(projectRoot, *prepared.project, serializer, &actionError)) {
        prepared.error = actionError.isEmpty()
                             ? QStringLiteral("Failed to load Actions")
                             : actionError;
        prepared.project.reset();
        return prepared;
    }
    for (const auto& spec : ProjectLoaderInternal::s3Specs()) {
        if (cancelled && cancelled())
            return {};
        QString hierarchyError;
        if (!ProjectLoaderInternal::loadS3Hierarchy(projectRoot, spec, *prepared.project, serializer,
                             &hierarchyError)) {
            prepared.error = hierarchyError.isEmpty()
                                 ? QStringLiteral("Failed to load %1").arg(spec.folderName)
                                 : hierarchyError;
            prepared.project.reset();
            return prepared;
        }
    }
    if (cancelled && cancelled())
        return {};

    QString audioError;
    ProjectLoaderInternal::loadLayersPacksImpl(projectRoot, *prepared.project, serializer,
                        &audioError, &prepared.audioLoadFailures);
    if (cancelled && cancelled())
        return {};
    prepared.diagnostics.append(serializer.warnings());
    if (!serializer.lastError().isEmpty() || !audioError.isEmpty()) {
        prepared.error = !serializer.lastError().isEmpty()
            ? serializer.lastError() : audioError;
        prepared.project.reset();
        return prepared;
    }

    QString identityError;
    QStringList labelDiagnostics;
    if (!prepared.project->registry().loadFromProject(*prepared.project, &identityError, true)
        || !reviewRegisteredProject(*prepared.project, &identityError, &labelDiagnostics)) {
        prepared.error = identityError;
        prepared.project.reset();
        return prepared;
    }
    prepared.diagnostics.append(labelDiagnostics);
    const auto groupValidation = validateFieldGroupProject(*prepared.project);
    if (!groupValidation.ok()) {
        prepared.error = groupValidation.diagnostics.front().message;
        prepared.project.reset();
        return prepared;
    }
    if (cancelled && cancelled())
        return {};
    if (mode == ProjectSerializer::LoadMode::ReadOnly) {
        refreshFieldGroupDerivedViews(*prepared.project);
        return prepared;
    }
    prepared.loadedDocuments = serializer.loadedDocuments();
    if (context != &prepared.validationContext) prepared.validationContext = *context;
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
        QHash<uint32_t, AssetInfo*> assets;
        for (auto& asset : prepared.assets) assets.insert(asset.sourceID, &asset);
        const ObjectRegistry& registry = prepared.project->registry();
        QSet<uint32_t> referenced;
        for (const ProjectItem* sound : registry.itemsOfType(ProjectItem::Type::Sound)) {
            if (!sound) continue;
            const ProjectItem* root = sound;
            while (root->parent()) root = root->parent();
            const QString ownerGuid = root->guid().toString(QUuid::WithoutBraces);
            for (const uint32_t sourceId : registry.mediaReferencesFrom(sound->guid())) {
                if (sourceId == 0) continue;
                referenced.insert(sourceId);
                auto* asset = assets.value(sourceId);
                if (asset && asset->ownerObjectGuid.isEmpty())
                    asset->ownerObjectGuid = ownerGuid;
            }
        }
        QList<uint32_t> sourceIds = referenced.values();
        std::sort(sourceIds.begin(), sourceIds.end());
        for (const uint32_t sourceId : sourceIds) {
            if (!assets.contains(sourceId))
                prepared.diagnostics.append(QStringLiteral(
                    "No persisted file reference for audio source %1. "
                    "Its reference and audio files were preserved.").arg(sourceId));
        }
    }

    if (cancelled && cancelled())
        return {};
    prepared.integrityScanner = std::make_unique<IntegrityScanner>();
    IntegrityScanner::Report cached;
    const bool hasCached = !prepared.upgradePending && mode == ProjectSerializer::LoadMode::RecoverTransactions
        && prepared.integrityScanner->loadFromCache(projectRoot, cached);
    const QByteArray indexHash = ProjectSerializer::hashLoadedDocuments(prepared.loadedDocuments);
    if (!prepared.rebuildAssetRegistry && hasCached
        && !indexHash.isEmpty() && cached.indexHash == indexHash) {
        prepared.integrityReport = std::move(cached);
    } else {
        prepared.integrityReport =
            prepared.integrityScanner->scan(*prepared.project, prepared.assets);
        prepared.integrityReport.indexHash = indexHash;
    }
    if (cancelled && cancelled())
        return {};

    return prepared;
}

}

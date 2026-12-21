#pragma once

#include "ItemTypeCatalog.h"
#include "ProjectTypes.h"

#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QSet>
#include <QString>
#include <QStringView>
#include <QUuid>
#include <QVector>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace harken::studio {

enum class ObjectKind : uint8_t
{
    Item,
    Clip,
    Marker,
    Binding,
    Effect
};

enum class RefRole : uint8_t
{
    Parent,
    OutputBus,
    Send,
    Sidechain,
    Effect,
    Attenuation,
    Conversion,
    ActionTarget,
    ActionVariable,
    QuantizeReference,
    BindingVariable,
    SelectionMember,
    MixingMember,
    ClipTarget,
    Label
};

const char* refRoleName(RefRole role);
std::optional<RefRole> parseRefRole(QStringView name);

struct ObjectReference
{
    QUuid source;
    QUuid sourceObject;
    RefRole role = RefRole::Parent;
    QUuid target;

    bool operator==(const ObjectReference&) const = default;
};

enum class RefJsonScope : uint8_t
{
    ParentRef,
    Component,
    ActionSteps,
    PlayableProperties,
    FieldGroups
};

struct RefJsonCodec
{
    std::function<QJsonObject(harken::studio::types::ObjectId, ProjectItem::Type)> persistentRuntimeReference;
    std::function<QJsonObject(const QUuid&, std::optional<ProjectItem::Type>)> persistentGuidReference;
    std::function<bool(const QJsonValue&, std::optional<ProjectItem::Type>, QUuid*)>
        transientGuidReference;
    std::function<bool(const QJsonValue&, ProjectItem::Type, harken::studio::types::ObjectId*)>
        transientRuntimeReference;
    std::function<std::optional<ProjectItem::Type>(const QUuid&)> targetTypeForGuid;
    std::function<void(const QString&)> setError;
};

struct RefDeleteContext
{
    const QSet<QUuid>& deletedGuids;
    const QHash<QUuid, const ProjectItem*>& deletedItemsByGuid;
    const std::set<harken::studio::project_schema::AuthoringGuid>& deletedFieldGroupGuids;
    harken::studio::project_schema::AuthoringGuid fallbackBusGuid;
    QUuid fallbackBusItemGuid;
    std::function<void(ProjectItem*, const QUuid&)> setOutputBus;
    std::function<void(ProjectItem*, const QString&)> notifyPropertyChanged;
    std::function<void(ProjectItem*, const QString&)> cancelPropertyEdit;
    std::function<void(ProjectItem*)> notifyBusSendChanged;
};

struct RefRestoreContext
{
    std::function<ProjectItem*(const QUuid&)> findByGuid;
    std::function<void(ProjectItem*, const QUuid&)> setOutputBus;
    std::function<void(ProjectItem*, const QString&)> notifyPropertyChanged;
    std::function<void(ProjectItem*, const QString&)> cancelPropertyEdit;
    std::function<void(ProjectItem*)> notifyBusSendRestored;
    std::function<void(const QUuid&)> touch;
};

struct RefFieldSpec
{
    RefRole role = RefRole::Parent;
    const char* name = "";
    ProjectItem::Type targetType = ProjectItem::Type::None;
    void (*extract)(const ProjectItem&,
                    const std::function<void(const ObjectReference&)>&) = nullptr;
    bool (*rewriteJson)(RefJsonScope, QJsonValue&, bool, const RefJsonCodec&) = nullptr;
    void (*scrubFieldGroup)(DefinitionFieldGroups&, bool, const RefDeleteContext&) = nullptr;
    bool (*scrubItem)(ProjectItem&, const RefDeleteContext&, DeletedSubtreeRefLog&) = nullptr;
    void (*restoreLog)(const DeletedSubtreeRefLog&, const RefRestoreContext&) = nullptr;
};

std::span<const RefFieldSpec> refFieldSpecs();

struct ResolveResult
{
    QUuid guid;
    QString errorCode;
};

struct ObjectChanges
{
    quint64 fromRevision = 0;
    quint64 toRevision = 0;
    QSet<QUuid> created;
    QSet<QUuid> removed;
    QSet<QUuid> moved;
    QSet<QUuid> renamed;
    QSet<QUuid> touched;
    bool project = false;
    bool folders = false;
    bool projection = false;
    bool complete = true;

    bool empty() const;
    bool structural() const;
};

struct ObjectEntry
{
    QUuid guid;
    ObjectKind kind = ObjectKind::Item;
    ProjectItem* item = nullptr;
    QUuid owner;
};

class ObjectRegistry
{
public:
    explicit ObjectRegistry(ProjectData* project = nullptr);
    ~ObjectRegistry();
    ObjectRegistry(const ObjectRegistry&) = delete;
    ObjectRegistry& operator=(const ObjectRegistry&) = delete;
    ObjectRegistry(ObjectRegistry&& other) noexcept;
    ObjectRegistry& operator=(ObjectRegistry&& other) noexcept;

    void bindProject(ProjectData* project);

    ProjectItem* item(const QUuid& guid) const;
    const ObjectEntry* entry(const QUuid& guid) const;
    bool subobjectIdsAvailable(const QList<QUuid>& guids, const QUuid& owner, ObjectKind kind) const;
    const std::vector<ProjectItem*>& itemsOfType(ProjectItem::Type type) const;
    ProjectItem* callable(ProjectItem::Type type, const QString& name) const;
    const std::vector<ObjectReference>& referencesFrom(const QUuid& guid) const;
    const std::vector<ObjectReference>& referencesTo(const QUuid& guid) const;
    const std::vector<uint32_t>& mediaReferencesFrom(const QUuid& guid) const;
    const std::vector<QUuid>& mediaOwners(uint32_t sourceId) const;
    bool isMediaReferenced(uint32_t sourceId) const;
    QList<uint32_t> referencedMedia() const { return mediaOwners_.keys(); }
    quint64 mediaRevision() const { return mediaRevision_; }
    QString displayName(const QUuid& guid) const;
    QString path(const QUuid& guid) const;
    ResolveResult resolve(QStringView reference) const;

    bool empty() const { return entries_.isEmpty(); }
    size_t size() const { return static_cast<size_t>(entries_.size()); }
    QList<QUuid> guids() const { return entries_.keys(); }

    [[nodiscard]] std::shared_ptr<ProjectItem> create(ProjectItem::Type type, const QString& name,
                                                      const QUuid& guid = {});
    [[nodiscard]] bool attach(std::shared_ptr<ProjectItem> item, const QUuid& parent, int index = -1);
    [[nodiscard]] bool attachRoot(std::shared_ptr<ProjectItem> item, ItemTypeCatalog::Bucket bucket,
                                  PhysicalFolder* folder = nullptr, int index = -1);
    [[nodiscard]] bool move(const QUuid& guid, const QUuid& newParent, int index = -1);
    [[nodiscard]] bool rename(const QUuid& guid, const QString& name);
    [[nodiscard]] std::shared_ptr<ProjectItem> detach(const QUuid& guid);
    [[nodiscard]] bool reorderChildren(const QUuid& parentGuid,
                                       const std::vector<std::shared_ptr<ProjectItem>>& orderedChildren);
    void touch(const QUuid& guid);
    void touch(const QSet<QUuid>& guids);
    void touchProject();
    void touchProjection();
    void touchFolders(const QSet<QUuid>& movedRoots);
    void touchAll();
    quint64 revision() const { return revision_; }
    quint64 instanceId() const { return instanceId_; }
    ObjectChanges changesSince(quint64 revision) const;

    class ChangeCapture
    {
    public:
        ChangeCapture(ObjectRegistry& registry, ObjectChanges& target);
        ~ChangeCapture();
        ChangeCapture(const ChangeCapture&) = delete;
        ChangeCapture& operator=(const ChangeCapture&) = delete;

    private:
        ObjectRegistry* registry_ = nullptr;
        ObjectChanges* previous_ = nullptr;
    };

    bool loadFromProject(const ProjectData& project, QString* error = nullptr,
                         bool strictValidation = false, bool buildReferences = true);
    static bool validateProject(const ProjectData& project, QString* error = nullptr,
                                bool strictValidation = false);
    static void forEachItemReference(
        const ProjectItem& item,
        const std::function<void(const ObjectReference&)>& visitor);

    void clear();
    void refreshSubobjects(ProjectItem* item);
    std::optional<size_t> rootBindingIndex(const QUuid& guid) const;
    std::vector<size_t> treeOrderKey(const ProjectItem& item) const;

    template <typename Item>
    void sortInTreeOrder(std::vector<Item*>& items) const
    {
        std::vector<std::pair<std::vector<size_t>, Item*>> keyed;
        keyed.reserve(items.size());
        for (Item* item : items)
            keyed.emplace_back(treeOrderKey(*item), item);
        std::sort(keyed.begin(), keyed.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        for (size_t i = 0; i < items.size(); ++i)
            items[i] = keyed[i].second;
    }

private:
    friend struct ProjectLoaderAccess;

    [[nodiscard]] bool appendLoadedRoot(std::shared_ptr<ProjectItem> item, ItemTypeCatalog::Bucket bucket);
    void clearBucket(ItemTypeCatalog::Bucket bucket);
    void setRootBindingIndex(const QUuid& guid, size_t index);
    void removeRootBindingIndex(const QUuid& guid);

    static constexpr size_t kTypeCount = 12;
    static constexpr size_t kJournalCapacity = 65536;

    enum class ChangeKind : uint8_t
    {
        Created,
        Removed,
        Moved,
        Renamed,
        Touched,
        Project,
        Folders,
        Projection
    };

    struct JournalEntry
    {
        quint64 revision = 0;
        ChangeKind kind = ChangeKind::Touched;
        QUuid guid;
    };

    static size_t typeIndex(ProjectItem::Type type);
    static bool isCallableType(ProjectItem::Type type);
    static QString callableKey(ProjectItem::Type type, const QString& name);

    struct ForwardRefBucket
    {
        std::vector<ObjectReference> refs;
        std::vector<size_t> reverseIndices;
    };

    struct ReverseRefBucket
    {
        std::vector<ObjectReference> refs;
        std::vector<size_t> forwardIndices;
    };

    std::vector<ProjectFileBinding>* mutableBucket(ItemTypeCatalog::Bucket bucket) const;
    bool isRegisteredItem(const ProjectItem* node) const;
    bool canRegisterSubtree(const ProjectItem* root) const;
    void addTypeEntry(ProjectItem* item);
    void removeTypeEntry(const ProjectItem* item);
    void registerItemUnchecked(ProjectItem* item, bool extractRefs);
    void unregisterItemUnchecked(const ProjectItem* item);
    void registerSubtree(ProjectItem* root);
    void unregisterSubtree(const ProjectItem* root);
    void registerSubobjectsUnchecked(ProjectItem* item);
    void unregisterSubobjects(const QUuid& ownerGuid);
    void refreshReferencesUnchecked(const ProjectItem* item);
    void removeForwardReferences(const QUuid& sourceGuid);
    void setMediaReferences(const QUuid& guid, const std::vector<uint32_t>& sourceIds);
    void updateBucketIndices(const std::vector<ProjectFileBinding>& bucket, size_t fromIndex);
    void indexRootName(const ProjectItem* root);
    void unindexRootName(const ProjectItem* root);
    void collectPathMatches(const ProjectItem* node, const QStringList& segments, qsizetype index,
                            QVector<QUuid>& matches) const;
    static void applyRecord(ObjectChanges& changes, ChangeKind kind, const QUuid& guid);
    void beginChange();
    void record(ChangeKind kind, const QUuid& guid);
    void recordSubtree(ChangeKind kind, const ProjectItem* root);
    void restartJournal(quint64 floor);
    bool touchUnchecked(const QUuid& guid);

    ProjectData* project_ = nullptr;
    QHash<QUuid, ObjectEntry> entries_;
    std::array<std::vector<ProjectItem*>, kTypeCount> itemsByType_;
    QHash<QUuid, size_t> typePositions_;
    QHash<QString, QUuid> callableNames_;
    QHash<QUuid, QVector<QUuid>> ownedSubobjects_;
    QHash<QUuid, size_t> rootBindingIndices_;
    QHash<QString, QVector<QUuid>> rootsByName_;
    QHash<QUuid, ForwardRefBucket> forwardRefs_;
    QHash<QUuid, ReverseRefBucket> reverseRefs_;
    QHash<QUuid, std::vector<uint32_t>> mediaFrom_;
    QHash<uint32_t, std::vector<QUuid>> mediaOwners_;
    quint64 mediaRevision_ = 0;
    quint64 instanceId_ = 0;
    quint64 revision_ = 0;
    quint64 horizon_ = 0;
    std::deque<JournalEntry> journal_;
    ObjectChanges* changeCapture_ = nullptr;
};

}

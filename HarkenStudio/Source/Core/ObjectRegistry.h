#pragma once

#include "ItemTypeCatalog.h"
#include "ProjectTypes.h"

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringView>
#include <QUuid>
#include <QVector>

#include <array>
#include <cstddef>
#include <cstdint>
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

struct RefFieldDescriptor
{
    RefRole role = RefRole::Parent;
    const char* name = "";
    const char* component = "";
    const char* field = "";
    ProjectItem::Type targetType = ProjectItem::Type::None;
};

std::span<const RefFieldDescriptor> refFieldDescriptors();

struct ObjectReference
{
    QUuid source;
    QUuid sourceObject;
    RefRole role = RefRole::Parent;
    QUuid target;

    bool operator==(const ObjectReference&) const = default;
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
    void bindProject(ProjectData* project);

    ProjectItem* item(const QUuid& guid) const;
    const ObjectEntry* entry(const QUuid& guid) const;
    const std::vector<ProjectItem*>& itemsOfType(ProjectItem::Type type) const;
    ProjectItem* callable(ProjectItem::Type type, const QString& name) const;
    const std::vector<ObjectReference>& referencesFrom(const QUuid& guid) const;
    const std::vector<ObjectReference>& referencesTo(const QUuid& guid) const;
    QUuid guidForObjectId(uint32_t objectId) const;
    QString displayName(const QUuid& guid) const;

    bool empty() const { return entries_.isEmpty(); }
    size_t size() const { return static_cast<size_t>(entries_.size()); }

    std::shared_ptr<ProjectItem> create(ProjectItem::Type type, const QString& name,
                                        const QUuid& guid = {});
    bool attach(std::shared_ptr<ProjectItem> item, const QUuid& parent, int index = -1);
    bool attachRoot(std::shared_ptr<ProjectItem> item, ItemTypeCatalog::Bucket bucket,
                    PhysicalFolder* folder = nullptr, int index = -1);
    bool move(const QUuid& guid, const QUuid& newParent, int index = -1);
    bool rename(const QUuid& guid, const QString& name);
    std::shared_ptr<ProjectItem> detach(const QUuid& guid);
    bool reorderChildren(const QUuid& parentGuid,
                         const std::vector<std::shared_ptr<ProjectItem>>& orderedChildren);
    void touch(const QUuid& guid);
    void touch(const QSet<QUuid>& guids);

    bool loadFromProject(const ProjectData& project, QString* error = nullptr,
                         bool strictObjectIds = false, bool buildReferences = true);
    static bool validateProject(const ProjectData& project, QString* error = nullptr,
                                bool strictObjectIds = false);
    static void forEachItemReference(
        const ProjectItem& item,
        const std::function<QUuid(uint32_t)>& resolveObjectId,
        const std::function<void(const ObjectReference&)>& visitor);

    bool attachDetachedChild(ProjectItem& parent, std::shared_ptr<ProjectItem> child,
                             int index = -1);
    bool clearDetachedChildren(ProjectItem& parent);
    bool sortDetachedChildren(
        ProjectItem& parent,
        const std::function<bool(const std::shared_ptr<ProjectItem>&,
                                 const std::shared_ptr<ProjectItem>&)>& less);
    bool setDetachedIdentity(ProjectItem& item, const QUuid& guid, const QString& name);
    bool setDetachedName(ProjectItem& item, const QString& name);
    bool setDetachedParent(ProjectItem& item, ProjectItem* parent);
    bool rebindDetachedTree(ProjectItem& root, ProjectItem* parent = nullptr);
    bool remintDetachedSubtree(ProjectItem& root,
                               QHash<QUuid, QUuid>* guidMap = nullptr,
                               QHash<uint32_t, uint32_t>* objectIdMap = nullptr,
                               QHash<harken::studio::types::ObjectId,
                                     harken::studio::types::ObjectId>* stableIdMap = nullptr);
    bool appendLoadedRoot(std::shared_ptr<ProjectItem> item, ItemTypeCatalog::Bucket bucket);
    void clearBucket(ItemTypeCatalog::Bucket bucket);

    void clear();
    void refreshSubobjects(ProjectItem* item);
    void setRootBindingIndex(const QUuid& guid, size_t index);
    void removeRootBindingIndex(const QUuid& guid);
    std::optional<size_t> rootBindingIndex(const QUuid& guid) const;

private:
    static constexpr size_t kTypeCount = 12;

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
    void updateBucketIndices(const std::vector<ProjectFileBinding>& bucket, size_t fromIndex);

    ProjectData* project_ = nullptr;
    QHash<QUuid, ObjectEntry> entries_;
    std::array<std::vector<ProjectItem*>, kTypeCount> itemsByType_;
    QHash<QUuid, size_t> typePositions_;
    QHash<QString, QUuid> callableNames_;
    QHash<QUuid, QVector<QUuid>> ownedSubobjects_;
    QHash<QUuid, size_t> rootBindingIndices_;
    QHash<uint32_t, QUuid> objectIdToGuid_;
    QHash<QUuid, ForwardRefBucket> forwardRefs_;
    QHash<QUuid, ReverseRefBucket> reverseRefs_;
};

}

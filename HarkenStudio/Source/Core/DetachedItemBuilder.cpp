#include "DetachedItemBuilder.h"

#include <algorithm>

namespace harken::studio {

namespace {

bool isSubtreeDetached(const ProjectItem& node)
{
    if (!DetachedItemBuilder::isDetached(node))
        return false;
    for (const auto& child : node.children()) {
        if (child && !isSubtreeDetached(*child))
            return false;
    }
    return true;
}

}

bool DetachedItemBuilder::isDetached(const ProjectItem& item)
{
    return item.ownerRegistry_ == nullptr;
}

std::shared_ptr<ProjectItem> DetachedItemBuilder::create(
    ProjectItem::Type type, const QString& name, const QUuid& guid)
{
    auto item = std::make_shared<ProjectItem>(name, type);
    item->guid_ = guid.isNull() ? QUuid::createUuid() : guid;
    item->parent_ = nullptr;
    item->attachDefaultComponents();
    return item;
}

bool DetachedItemBuilder::attachChild(ProjectItem& parent, std::shared_ptr<ProjectItem> child,
                                      int index)
{
    if (!child || child->parent_ != nullptr) return false;
    if (!isDetached(parent) || !isSubtreeDetached(*child)) return false;
    const int count = static_cast<int>(parent.children_.size());
    const int insertAt = (index >= 0 && index <= count) ? index : count;
    child->parent_ = &parent;
    parent.children_.insert(parent.children_.begin() + insertAt, std::move(child));
    return true;
}

bool DetachedItemBuilder::clearChildren(ProjectItem& parent)
{
    if (!isDetached(parent)) return false;
    for (const auto& child : parent.children_) {
        if (child) child->parent_ = nullptr;
    }
    parent.children_.clear();
    return true;
}

bool DetachedItemBuilder::sortChildren(
    ProjectItem& parent,
    const std::function<bool(const std::shared_ptr<ProjectItem>&,
                             const std::shared_ptr<ProjectItem>&)>& less)
{
    if (!isDetached(parent) || !less) return false;
    std::stable_sort(parent.children_.begin(), parent.children_.end(), less);
    return true;
}

bool DetachedItemBuilder::setIdentity(ProjectItem& target, const QUuid& guid, const QString& name)
{
    if (!isDetached(target)) return false;
    target.guid_ = guid;
    target.name_ = name;
    return true;
}

bool DetachedItemBuilder::setName(ProjectItem& target, const QString& name)
{
    if (!isDetached(target)) return false;
    target.name_ = name;
    return true;
}

bool DetachedItemBuilder::setParent(ProjectItem& target, ProjectItem* parent)
{
    if (!isDetached(target)) return false;
    if (parent != nullptr && !isDetached(*parent)) return false;
    target.parent_ = parent;
    return true;
}

bool DetachedItemBuilder::rebindTree(ProjectItem& root, ProjectItem* parent)
{
    if (!isSubtreeDetached(root)) return false;
    if (parent != nullptr && !isDetached(*parent)) return false;
    std::function<void(ProjectItem&, ProjectItem*)> rebind =
        [&](ProjectItem& node, ProjectItem* expectedParent) {
            node.parent_ = expectedParent;
            for (const auto& child : node.children_) {
                if (child) rebind(*child, &node);
            }
        };
    rebind(root, parent);
    return true;
}

bool DetachedItemBuilder::remintSubtree(
    ProjectItem& root,
    const std::function<uint32_t()>& nextObjectId,
    QHash<QUuid, QUuid>* guidMap,
    QHash<uint32_t, uint32_t>* objectIdMap,
    QHash<harken::studio::types::ObjectId, harken::studio::types::ObjectId>* stableIdMap)
{
    if (root.parent_ != nullptr || !isSubtreeDetached(root)) return false;
    std::function<void(ProjectItem*, ProjectItem*)> walk =
        [&](ProjectItem* node, ProjectItem* expectedParent) {
            if (!node) return;
            const QUuid oldGuid = node->guid_;
            const uint32_t oldObjectId = node->objectID;
            const auto oldStableId = node->runtimeId();
            node->guid_ = QUuid::createUuid();
            node->name_ = node->name_.normalized(QString::NormalizationForm_C);
            node->parent_ = expectedParent;
            if (nextObjectId) node->objectID = nextObjectId();
            if (guidMap && !oldGuid.isNull()) guidMap->insert(oldGuid, node->guid_);
            if (objectIdMap && oldObjectId != 0) objectIdMap->insert(oldObjectId, node->objectID);
            if (stableIdMap && !harken::studio::types::IsNull(oldStableId))
                stableIdMap->insert(oldStableId, node->runtimeId());
            for (const auto& child : node->children_)
                walk(child.get(), node);
        };
    walk(&root, nullptr);
    return true;
}

}

#pragma once

#include "ProjectTypes.h"

#include <QHash>
#include <QString>
#include <QUuid>

#include <cstdint>
#include <functional>
#include <memory>

namespace harken::studio {

class DetachedItemBuilder
{
public:
    static bool isDetached(const ProjectItem& item);
    [[nodiscard]] static std::shared_ptr<ProjectItem> create(
        ProjectItem::Type type, const QString& name, const QUuid& guid = {});
    [[nodiscard]] static bool attachChild(ProjectItem& parent, std::shared_ptr<ProjectItem> child,
                                          int index = -1);
    [[nodiscard]] static bool clearChildren(ProjectItem& parent);
    [[nodiscard]] static bool sortChildren(
        ProjectItem& parent,
        const std::function<bool(const std::shared_ptr<ProjectItem>&,
                                 const std::shared_ptr<ProjectItem>&)>& less);
    [[nodiscard]] static bool setIdentity(ProjectItem& item, const QUuid& guid, const QString& name);
    [[nodiscard]] static bool setName(ProjectItem& item, const QString& name);
    [[nodiscard]] static bool setParent(ProjectItem& item, ProjectItem* parent);
    [[nodiscard]] static bool rebindTree(ProjectItem& root, ProjectItem* parent = nullptr);
    [[nodiscard]] static bool remintSubtree(
        ProjectItem& root,
        const std::function<uint32_t()>& nextObjectId = {},
        QHash<QUuid, QUuid>* guidMap = nullptr,
        QHash<uint32_t, uint32_t>* objectIdMap = nullptr,
        QHash<harken::studio::types::ObjectId, harken::studio::types::ObjectId>* stableIdMap = nullptr);
};

}

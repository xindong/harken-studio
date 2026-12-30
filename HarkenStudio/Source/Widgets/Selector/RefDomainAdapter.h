
#pragma once

#include "Core/ProjectTypes.h"
#include "Widgets/Shared/RefDomain.h"

#include <QColor>
#include <QIcon>
#include <QString>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QObject;
class QTreeWidget;

namespace harken::studio {

struct SelectorRequest;

struct RefFilter
{
    ProjectItem::Type single = ProjectItem::Type::Bus;
    std::vector<ProjectItem::Type> multi;
    QUuid directChildParentGuid = {};
};

class IRefDomainAdapter
{
public:
    virtual ~IRefDomainAdapter() = default;

    virtual bool exists(const RefId& id) const = 0;
    virtual bool isAvailable(const RefId& id) const { return exists(id); }
    virtual QString displayName(const RefId& id) const = 0;
    virtual QString tooltip(const RefId& id) const = 0;
    virtual QString typeName(const RefFilter& filter) const = 0;
    virtual QIcon icon(const RefId& id, const QColor& tint) const = 0;
    virtual bool matchesFilter(const RefId& id, const RefFilter& filter) const = 0;
    virtual std::unique_ptr<QObject> connectChanged(
        QObject* ctx, std::function<void()> onChanged,
        std::optional<RefId> target = std::nullopt) const = 0;
    virtual void populate(QTreeWidget* tree, const SelectorRequest& request) const = 0;
};

const IRefDomainAdapter& refDomainAdapter(RefDomain domain);

}

#pragma once

#include <QList>
#include <QStringList>
#include <QUuid>

#include <functional>
#include <vector>

namespace harken::studio {

struct ProjectItem;

struct PartArrival
{
    std::vector<const ProjectItem*> wrapped;
    bool entersPart = false;
    bool leavesPart = false;

    static PartArrival plan(const ProjectItem& item, const ProjectItem* destination);
    bool changesLayer() const { return entersPart || leavesPart; }
};

class StructureSettlement
{
public:
    void arrived(const ProjectItem* item);
    void contentChanged(const ProjectItem* parent);
    void clear();
    void settle();

private:
    bool wrapParts(const std::vector<ProjectItem*>& roots);
    bool wrap(ProjectItem& item);
    void convert(const std::vector<ProjectItem*>& roots, const std::vector<ProjectItem*>& parents);

    QList<QUuid> arrived_;
    QList<QUuid> changed_;
    QStringList wrapped_;
    QStringList detached_;
};

}

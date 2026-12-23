#pragma once

#include <QList>
#include <QStringList>
#include <QUuid>

#include <cstdint>
#include <functional>
#include <vector>

namespace harken::studio {

struct Clip;
struct ProjectItem;

struct PartArrival
{
    std::vector<const ProjectItem*> wrapped;
    bool entersPart = false;
    bool leavesPart = false;

    static PartArrival plan(const ProjectItem& item, const ProjectItem* destination);
};

class StructureSettlement
{
public:
    void arrived(const ProjectItem* item);
    void contentChanged(const ProjectItem* parent);
    void clipDrafted(const ProjectItem& track, const Clip& clip);
    void clear();
    void settle();
    void replayed();
    void hold() { ++held_; }
    void release();

private:
    struct DraftedClip
    {
        QUuid track;
        QUuid clip;
        int64_t duration;
    };

    bool wrapParts(const std::vector<ProjectItem*>& roots);
    bool wrap(ProjectItem& item);
    void convert(const std::vector<ProjectItem*>& roots, const std::vector<ProjectItem*>& parents);

    QList<QUuid> arrived_;
    QList<QUuid> changed_;
    std::vector<DraftedClip> drafted_;
    QStringList wrapped_;
    QStringList detached_;
    int held_ = 0;
};

}

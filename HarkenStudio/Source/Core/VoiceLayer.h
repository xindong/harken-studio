#pragma once

#include "ProjectTypes.h"

#include <QString>
#include <QStringList>
#include <QUuid>

#include <cstdint>
#include <vector>

namespace harken::studio {

namespace VoiceLayer {

inline const ProjectItem* owningSegmentUnder(const ProjectItem* parent)
{
    while (parent && parent->type == ProjectItem::Type::Container)
        parent = parent->parent;
    return parent && parent->type == ProjectItem::Type::Segment ? parent : nullptr;
}

inline const ProjectItem* owningSegment(const ProjectItem& item)
{
    return item.type == ProjectItem::Type::Container || item.type == ProjectItem::Type::Track
        ? owningSegmentUnder(item.parent) : nullptr;
}

template<typename Visitor>
void visitVoiceTracks(const ProjectItem& parent, const Visitor& visit)
{
    for (const auto& child : parent.children) {
        if (!child) continue;
        if (child->type == ProjectItem::Type::Track) visit(*child);
        else if (child->type == ProjectItem::Type::Container) visitVoiceTracks(*child, visit);
    }
}

struct Condition
{
    QString text;
    bool unused = false;
};

Condition conditionOf(const ProjectItem& voice);
QString silentCondition(const ProjectItem& container);

struct EntryPlan
{
    std::vector<const ProjectItem*> wrapped;
    bool wrapsItself = false;
    bool entersVoiceLayer = false;
    bool leavesVoiceLayer = false;

    bool changesLayer() const { return entersVoiceLayer || leavesVoiceLayer; }
    QStringList summary() const;
};

EntryPlan planMove(const ProjectItem& item, const ProjectItem* destination);
int64_t initialClipLength(const ProjectItem& track, const ProjectItem& child);

struct SegmentBefore
{
    QUuid guid;
    bool hadTracks = false;
};

SegmentBefore describeSegment(const ProjectItem* segment);
bool convertMoved(ProjectItem* item, const EntryPlan& plan,
                  const SegmentBefore& source, const SegmentBefore& destination);

}

}

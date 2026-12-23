#pragma once

#include "ProjectTypes.h"

namespace harken::studio::PartLayer {

inline const ProjectItem* owningSegmentUnder(const ProjectItem* parent)
{
    while (parent && parent->type == ProjectItem::Type::Container)
        parent = parent->parent();
    return parent && parent->type == ProjectItem::Type::Segment ? parent : nullptr;
}

inline ProjectItem* owningSegmentUnder(ProjectItem* parent)
{
    return const_cast<ProjectItem*>(owningSegmentUnder(static_cast<const ProjectItem*>(parent)));
}

inline const ProjectItem* owningSegment(const ProjectItem& item)
{
    return item.type == ProjectItem::Type::Container || item.type == ProjectItem::Type::Track
        ? owningSegmentUnder(item.parent()) : nullptr;
}

inline ProjectItem* owningSegment(ProjectItem& item)
{
    return const_cast<ProjectItem*>(owningSegment(static_cast<const ProjectItem&>(item)));
}

inline bool isPart(const ProjectItem& item)
{
    return owningSegment(item) != nullptr;
}

template <typename Item, typename Visitor>
void visitPartTracks(Item& parent, const Visitor& visit)
{
    for (const auto& child : parent.children()) {
        if (!child) continue;
        Item& item = *child;
        if (item.type == ProjectItem::Type::Track) visit(item);
        else if (item.type == ProjectItem::Type::Container) visitPartTracks(item, visit);
    }
}

}

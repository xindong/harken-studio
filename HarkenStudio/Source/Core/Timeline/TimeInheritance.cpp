#include "TimeInheritance.h"

#include "../Components/VSegment.h"
#include "../Components/VTime.h"
#include "../PartLayer.h"

namespace harken::studio::TimeInheritance {

bool carriesTime(const ProjectItem& item)
{
    return item.type == ProjectItem::Type::Segment
        || (item.type == ProjectItem::Type::Container && !PartLayer::isPart(item));
}

const ProjectItem* source(const ProjectItem& item)
{
    return carriesTime(item) && item.parent() && item.parent()->type == ProjectItem::Type::Container
        && carriesTime(*item.parent()) ? item.parent() : nullptr;
}

TimeSettings settingsFor(const ProjectItem* parent)
{
    return parent && parent->type == ProjectItem::Type::Container && carriesTime(*parent)
        ? parent->comp<VTime>()->effective : TimeSettings{};
}

void refresh(ProjectItem& root, const std::function<void(ProjectItem&)>& changed)
{
    if (carriesTime(root)) {
        auto& time = *root.comp<VTime>();
        const ProjectItem* from = time.inherit ? source(root) : nullptr;
        const TimeSettings effective = from ? from->comp<VTime>()->effective
                                            : time.local.value_or(time.effective);
        const bool differs = effective != time.effective;
        time.effective = effective;
        if (auto* segment = root.comp<VSegment>()) segment->segmentTime = effective.clock();
        if (differs && changed) changed(root);
    }
    for (const auto& child : root.children())
        if (child) refresh(*child, changed);
}

}

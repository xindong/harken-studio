#include "VoiceLimitResolution.h"

#include "Components/VMixNode.h"
#include "ProjectTypes.h"
#include "VoiceLimitAuthoring.h"

namespace harken::studio::VoiceLimitResolution {

std::vector<VoiceLimitPool> pools(const ProjectItem& item, PlatformScope platform)
{
    std::vector<VoiceLimitPool> result;
    for (const auto* current = &item; current && VoiceLimitAuthoring::isSupported(*current);
         current = current->parent()) {
        const auto limit = VoiceLimitAuthoring::effectiveLimit(*current, platform);
        if (limit.enabled) result.push_back({current->guid(), limit});
        if (!current->comp<VMixNode>()->shareParentVoiceLimit) break;
    }
    return result;
}

std::vector<VoiceLimitPool> parentPools(const ProjectItem& item, PlatformScope platform)
{
    return VoiceLimitAuthoring::canShareParent(item) && item.comp<VMixNode>()->shareParentVoiceLimit
        ? pools(*item.parent(), platform) : std::vector<VoiceLimitPool>{};
}

}

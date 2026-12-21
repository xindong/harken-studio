#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"

namespace harken_api {

template<class AttachmentRange>
bool PreviewBusEffectAttachmentConflict(const harken::Engine& engine, const AttachmentRange& attachments) {
    for (const auto& attachment : attachments) {
        if (attachment.scopeKind != VN_TARGET_SCOPE_BUS_EFFECT_PARAM) continue;
        const auto ref = engine.buses.FindRef(attachment.objectId);
        if (engine.buses.PreviewEffectOwned(ref)) return true;
    }
    return false;
}

} // namespace harken_api

#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"

namespace harken_api {
using harken::detail::PinnedGenerationCount;

// Books one replace verb's outcome — the counters and the log-ring record
// (asset class + id) every replace writes, success or refusal — and passes
// the result through so call sites stay one line.
template <typename AssetId>
VnResult NoteHotReload(harken::Engine& engine, VnResult result,
                       std::uint64_t assetClass,
                       AssetId assetId) noexcept {
    harken::LogRecord rec{};
    rec.arg0 = assetClass;
    if constexpr (std::is_same_v<AssetId, VnObjectId>) {
        rec.objectId = assetId;
        rec.projectId = engine.CurrentProjectId();
    } else {
        rec.arg1 = assetId;
    }
    if (result == VN_OK) {
        ++engine.hotReloadCount;
        rec.level = VN_LOG_INFO;
        rec.code = harken::kLogCodeHotReloadApplied;
        // A successful replace is the only moment the pinned total can
        // rise, so this is the single census point for its high water.
        try {
            const std::uint64_t pinned = PinnedGenerationCount(engine);
            if (pinned > engine.pinnedGenerationHighWater) {
                engine.pinnedGenerationHighWater = pinned;
            }
        } catch (...) {
            // High-water diagnostics are best-effort; a completed asset
            // replacement remains successful if the census lock fails.
        }
    } else {
        ++engine.hotReloadRefusedCount;
        rec.level = VN_LOG_WARN;
        rec.code = harken::kLogCodeHotReloadRefused;
    }
    engine.logicLogRing.Push(rec);
    return result;
}

} // namespace harken_api

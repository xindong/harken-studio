#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"

namespace harken_api {

// Books a structurally unreachable apply refusal: staging proved every
// cause absent, so a nonzero result here is a bookkeeping defect. The
// record surfaces it; the caller propagates the code honestly.
template <typename EntryId>
void NotePackApplyDefect(harken::Engine& engine, EntryId entryId,
                         VnResult result) {
    harken::LogRecord record{};
    record.level = VN_LOG_ERROR;
    record.code = harken::kLogCodePackApplyDefect;
    if constexpr (std::is_same_v<EntryId, VnObjectId>) {
        record.objectId = entryId;
    } else {
        record.arg0 = entryId;
    }
    record.arg1 = static_cast<std::uint64_t>(
        static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)));
    engine.logicLogRing.Push(record);
}

} // namespace harken_api

#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"

namespace harken_api {

// Everything one staged v2 load carries into its prospective transaction.
// Staging performs validation and allocation only; the transaction guard owns
// every later reservation until the media commit transfers ownership.
struct PackStaging {
    harken::PackLogicImage image;
    harken::PackTable::AlignedBuffer bytes;
    std::vector<VnPackHandle> providers;
    // Pack buses in a parent-first creation order (indices into
// image.buses), computed during staging so apply's CreateBus calls
    // always find their parents.
    std::vector<std::uint32_t> busApplyOrder;
    // Binding curves unpacked once during staging, reused at apply.
    std::vector<harken::UnpackedBindingCurve> bindingCurves;
    // Ledger content, fully built during staging so the apply only moves
    // it (no bookkeeping allocation after the first mutation).
    harken::PackLogicRecord stagedRecord;
    // Pack-table media entry records, prebuilt during staging for the
    // same reason: the apply's media step only stamps cookies and moves.
    std::vector<harken::PackEntry> mediaEntries;
    harken::PackTable::PreparedLoadToken loadToken;
    harken::PackLogicStore::PreparedClaimToken claimToken;
    harken::PackPendingRevision transaction;
};

} // namespace harken_api

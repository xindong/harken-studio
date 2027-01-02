#pragma once

#include "harken/core/CompletionProgress.h"

namespace harken::detail {

struct CompletionProgressTestAccess {
    static void SeedSeqlock(CompletionProgressRow& row,
                            std::uint64_t sequence) {
        row.seqlock_.store(sequence, std::memory_order_relaxed);
    }

    static std::uint64_t Seqlock(const CompletionProgressRow& row) {
        return row.seqlock_.load(std::memory_order_relaxed);
    }
};

} // namespace harken::detail

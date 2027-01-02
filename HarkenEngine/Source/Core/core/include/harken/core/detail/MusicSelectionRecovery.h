#pragma once

#include "harken/core/MusicPlan.h"

namespace harken::music::detail {

struct PublishedStart {
    TreePlan* plan;
    const Event* event;
    bool claimed;
};

// A published gate may still win after control samples it. Its exact row
// remains settleable until cancellation or an actual instance Start.
VnResult WithdrawSelection(const Event&, SelectionHistory&, RowsView<PublishedStart>) noexcept;

} // namespace harken::music::detail

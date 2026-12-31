#ifndef HARKEN_MUSIC_SELECTION_H
#define HARKEN_MUSIC_SELECTION_H

#include "harken/core/MusicPlan.h"
#include "harken/core/VariableControlGrid.h"

#include <optional>

namespace harken::music::detail {

// Control-only adapters. Program storage is never rewritten by a draw.
VnResult ReadGrid(const ReadContext&, const ResolvedNode&, std::vector<ContinuousGridWeight>&);
SelectionState Project(const Identity&, const ResolvedNode&, const SelectionHistory&, const SelectionTicket&,
                       const TreePlan* plan = nullptr);
VnResult PickRandom(const Identity&, const ResolvedNode&, RowsView<MusicPathStep>,
                    RowsView<U32> sortedExcluded, SelectionState&, U32& row);
void Record(const Container&, U32 row, SelectionState&, bool heard = true);
struct Place {
    U32 depth = 0;
    InstanceId within = 0;
};
U32 Depth(const TreePlan&, InstanceId) noexcept;
// Where something starts that begins with this instance or inside of it.
Place PlaceIn(const TreePlan&, InstanceId, U64 first) noexcept;
SelectionTicket Ticket(const Identity&, U64 start, InstanceId instance, Place = {}) noexcept;
bool Earlier(const SelectionTicket&, const SelectionTicket&) noexcept;
bool SameSelectionInterval(const SelectionHistory&, const SelectionTicket&, const SelectionTicket&) noexcept;
U64 SelectionWindowStart(const TreePlan&, const SelectionHistory&, const SelectionKey&, U64 onset) noexcept;
U64 RevisionFor(const SelectionHistory&, const SelectionKey&) noexcept;
const SelectionHistory& ActiveHistory(const TreePlan&, const SelectionHistory&, std::optional<SelectionHistory>&);
const SelectionState* PriorSelection(const SelectionHistory&, const SelectionKey&,
                                     const SelectionTicket&, const TreePlan*) noexcept;
bool PendingSelectionChanged(const TreePlan&, const SelectionHistory&) noexcept;
bool StaleChoice(const TreePlan&, const SelectionHistory&, const SelectionTicket&) noexcept;

} // namespace harken::music::detail
#endif

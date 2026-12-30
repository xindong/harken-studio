#pragma once

#include "SignalPathGraph.h"

#include <functional>
#include <vector>

class QMenu;

namespace harken::studio::Blueprint {

using ItemCallback = std::function<void(ProjectItem* item)>;

void populateObjectMenu(QMenu& menu, ProjectItem& object, const ItemCallback& created,
                        const std::function<void()>& rename);

// What the empty canvas offers: objects on the first level and Buses below the Master Bus.
void populateCreationMenu(QMenu& menu, const ItemCallback& created);

// `edges` are the lines to delete.
void populateLineMenu(QMenu& menu, const SignalPathGraph& graph, const std::vector<size_t>& edges,
                      const std::function<void()>& deleted);

}

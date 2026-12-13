#pragma once

#include "model.hpp"

#include <vector>

// Lay out the history graph: one row per commit (newest first, parents after their children,
// as git log --topo-order lists them). A branch line keeps its lane and colour from the commit
// that starts it down to the commit it ends at; a merge's other parents get lanes of their own,
// and lines heading for the same commit join at its dot. Parents missing from the list (older
// than the log goes) leave their lines running off the bottom. lane_count is the most lanes
// any row uses.
void graph_build(const std::vector<CommitInfo>& commits, std::vector<GraphRow>& rows,
    int& lane_count);

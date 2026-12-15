#pragma once

#include "reply_search.hpp"

namespace virus_war::pilot::search_detail {
namespace exact_capture_detail {

inline bool can_reach_capture(const Game& position, int side) {
    const auto enemy = position.live_cells(3 - side);
    if (!enemy) return false;
    auto targets = position.legal_targets();
    if (targets & enemy) return true;
    const auto walls = position.captured_cells(side);
    const auto available = position.empty_cells() | enemy;
    auto reached = position.reached_cells();
    // Start with legal targets so the first corner placement costs an action.
    // Growing from all possible placements only loosens the reach bound.
    for (int step = position.steps() + 1; step < 3 && targets; ++step) {
        reached = tuning::detail_eval::active(reached | targets, walls);
        targets = detail::vicinity(reached) & available & ~reached;
        if (targets & enemy) return true;
    }
    return false;
}

} // namespace exact_capture_detail

// Enumerate complete capture-bearing turns by afterstate. A cutoff invalidates
// the whole list, including when it occurs while scoring or sorting results.
inline std::vector<Plan> exact_capture_replies(Search& search, const Game& position) {
    if (search.expired() || position.outcome()) return {};
    const int side = position.turn();
    std::vector<Plan> result;
    std::unordered_set<Key, KeyHash> seen;

    const auto visit = [&](auto&& next, Plan plan, bool taken) -> bool {
        const auto& state = plan.position;
        const bool finished = complete(state, side);
        if (!taken && (finished || !exact_capture_detail::can_reach_capture(state, side))) return true;

        // Whether this prefix captured is determined by the captured cells in
        // its board. Alternate action orders can therefore share a state key.
        const auto identity = key(state);
        if (!seen.insert(identity).second) return true;
        if (finished) {
            search.score(plan, side, identity);
            result.push_back(std::move(plan));
            return true;
        }

        const bool captures_only = !taken && state.steps() == 2;
        const int count = captures_only ? state.capture_count() : state.legal_count();
        for (int rank = 0; rank < count; ++rank) {
            if (!search.visit()) return false;
            const int action = captures_only ? state.capture_at(rank) : state.action_at(rank);
            if (!next(next, extend(plan, action), taken || state.cell_at(action) == 3 - side)) return false;
        }
        return true;
    };

    if (!visit(visit, Plan{position}, false) || search.expired()) return {};
    std::ranges::sort(result, better);
    if (search.expired()) return {};
    return result;
}

} // namespace virus_war::pilot::search_detail

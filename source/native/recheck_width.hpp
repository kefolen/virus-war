#pragma once

#include "hybrid_search.hpp"

namespace virus_war::pilot {

inline Decision choose_rechecked_width(const Game& position, search_detail::Clock::time_point deadline,
                                       unsigned seed, bool* used_wider = nullptr) {
    using search_detail::Clock;
    using namespace hybrid_detail;
    if (used_wider) *used_wider = false;

    const auto start = Clock::now();
    auto first = choose_hybrid(position, deadline, seed, phased_depth, true,
                               phased_widths, false, cached_reach_options);
    if (first.depth != phased_depth) return first;

    const auto now = Clock::now();
    const auto empty = detail::count(position.empty_cells());
    const auto time_left = deadline - now;
    // Wider opening branches need a larger reserve. Near the end, the
    // standard beam already tends to retain most of the available responses.
    const auto estimate = (now - start) * (empty >= 72 ? 3 : 2);
    if (empty < 26 || time_left < std::max(estimate, Clock::duration(std::chrono::milliseconds(35)))) {
        return first;
    }

    auto options = cached_reach_options;
    options.finalists = 12;
    options.inner_width = 8;
    const auto wider = choose_hybrid(position, deadline, seed, phased_depth, true,
                                     {176, 56, 56, 16}, false, options);

    bool accepted = wider.depth == phased_depth;
    if (!accepted) {
        auto replay = position;
        for (int index = 0; index < wider.size; ++index) {
            if (!replay.play(wider.actions[index])) break;
        }
        accepted = replay.outcome() == position.turn();
    }
    if (used_wider) *used_wider = accepted;
    auto result = accepted ? wider : first;
    result.nodes = first.nodes + wider.nodes;
    result.cutoff = first.cutoff || wider.cutoff;
    result.tactical_replies = first.tactical_replies + wider.tactical_replies;
    result.diverse_replies = first.diverse_replies + wider.diverse_replies;
    return result;
}

} // namespace virus_war::pilot

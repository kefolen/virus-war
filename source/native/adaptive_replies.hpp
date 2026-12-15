#pragma once

#include "chain_cut_reply.hpp"

namespace virus_war::pilot::hybrid_detail {

using namespace search_detail;

inline bool expand_reply_pool(const Game& position) {
    return position.capture_count() || bool(position.captured_cells(3 - position.turn()));
}

inline bool append_reply(std::vector<Plan>& replies, const Plan& candidate) {
    const auto identity = key(candidate.position);
    if (std::ranges::any_of(replies, [&](const Plan& plan) { return key(plan.position) == identity; })) {
        return false;
    }
    replies.push_back(candidate);
    return true;
}

inline bool has_protected_mark(const Game& position, int side) {
    return tuning::detail_eval::protected_mark(position.live_cells(side), position.live_cells(3 - side),
                                              position.captured_cells(side));
}

inline detail::Bits reply_area(const Plan& plan) {
    detail::Bits played;
    for (int index = 0; index < plan.size; ++index) {
        if (plan.actions[index] != pass) played |= detail::square(plan.actions[index]);
    }
    return detail::vicinity(played) & detail::full;
}

inline const Plan* distant_reply(const std::vector<Plan>& pool, std::size_t start, const std::vector<Plan>& selected) {
    std::vector<detail::Bits> areas;
    areas.reserve(selected.size());
    for (const auto& reply : selected) areas.push_back(reply_area(reply));

    // Require a difference from each retained reply, measured on the board
    // and insensitive to the order of actions within the turn.
    int largest_distance = 3;
    const Plan* best = nullptr;
    for (std::size_t index = start; index < pool.size(); ++index) {
        const auto& candidate = pool[index];
        if (candidate.actions[0] == pass || candidate.position.outcome()) continue;
        const auto area = reply_area(candidate);
        int distance = cell_count;
        for (const auto other : areas) {
            distance = std::min(distance, detail::count((area & ~other) | (other & ~area)));
        }
        if (distance > largest_distance) {
            largest_distance = distance;
            best = &candidate;
        }
    }
    return best;
}

inline std::vector<Plan> adapt_replies(Search& search, const Game& position,
                                       std::vector<Plan> pool, unsigned limit) {
    const int side = position.turn();
    if (pool.empty() || pool.front().position.outcome() == side) return pool;
    const auto standard_count = std::min<std::size_t>(limit, pool.size());
    std::vector<Plan> replies(pool.begin(), pool.begin() + standard_count);
    replies.reserve(standard_count + 3);

    Plan cut;
    if (find_chain_cut_reply(search, position, 96, cut)) {
        search.score(cut, side, key(cut.position));
        search.tactical_replies += append_reply(replies, cut);
    }

    const auto closes_space = [side](const Plan& plan) {
        return !plan.position.outcome() && has_protected_mark(plan.position, side);
    };
    // Save one plan that gains a permanently protected mark if the ordinary
    // shortlist has no such plan. Only search among legal, finished replies.
    if (pool.size() > standard_count && !has_protected_mark(position, side) &&
        std::ranges::none_of(replies, closes_space)) {
        const auto enclosed = std::find_if(pool.begin() + standard_count, pool.end(), closes_space);
        if (enclosed != pool.end()) search.tactical_replies += append_reply(replies, *enclosed);
    }

    if (search.diversify_replies) {
        if (const auto* varied = distant_reply(pool, standard_count, replies)) {
            search.diverse_replies += append_reply(replies, *varied);
        }
    }
    std::ranges::sort(replies, better);
    return replies;
}

} // namespace virus_war::pilot::hybrid_detail

#pragma once

#include <optional>

#include "reply_search.hpp"

namespace virus_war::pilot::hybrid_detail {
namespace chain_safety_detail {

using namespace search_detail;
using tuning::detail_eval::active;
using tuning::detail_eval::can_cut_together;
using tuning::detail_eval::reachable_in_turn;

struct Budget {
    Clock::time_point deadline;
    unsigned actions = 0;

    bool available() const { return actions < 10'000 && Clock::now() < deadline; }

    bool visit() {
        if (!available()) return false;
        ++actions;
        return true;
    }
};

inline bool survives_reply(const Game& position, int owner, detail::Bits seed) {
    if (position.outcome()) return position.outcome() == owner;
    // Captures made this turn can join the old chain to other owned cells.
    const auto component = active(seed, position.captured_cells(owner));
    const auto owner_live = position.live_cells(owner);
    const auto anchors = detail::vicinity(component) & owner_live;
    const int count = detail::count(anchors);
    if (!count) return false;
    if (count > 3) return true;

    const auto enemy_walls = position.captured_cells(3 - owner);
    const auto enemy = active(position.live_cells(3 - owner), enemy_walls);
    const auto available = position.empty_cells() | owner_live;
    const auto reachable = reachable_in_turn(enemy, enemy_walls, available);
    if (anchors & ~reachable) return true;

    // Reaching one anchor can use two setup actions. Cutting two or three
    // anchors leaves at most one setup, which the joint test covers.
    return count > 1 && !can_cut_together(anchors, count, enemy, enemy_walls, available);
}

inline detail::Bits exposed_focus(const Game& position, const Budget& budget) {
    const auto side = position.turn();
    const auto walls = position.captured_cells(side);
    auto remaining = walls & active(position.live_cells(side), walls);
    int largest = 4;
    detail::Bits focus;
    while (remaining && budget.available()) {
        const auto seed = detail::square(detail::select(remaining, 0));
        const auto component = active(seed, remaining);
        remaining &= ~component;
        const auto size = detail::count(component);
        if (size > largest && !survives_reply(position, side, seed)) {
            largest = size;
            focus = seed;
        }
    }
    return focus;
}

inline void enumerate(const Search& search, const Game& position, detail::Bits focus,
                      unsigned width, Budget& budget, Plan& best) {
    const auto side = position.turn();
    std::vector<Plan> current{Plan{position}};
    std::vector<Plan> next;
    next.reserve(width);
    std::unordered_set<Key, KeyHash> seen;
    while (!current.empty()) {
        next.clear();
        seen.clear();
        for (const auto& prefix : current) {
            const auto moves = prefix.position.legal_count();
            for (int rank = 0; rank < moves; ++rank) {
                if (!budget.visit()) return;
                auto turn = extend(prefix, prefix.position.action_at(rank));
                const auto identity = key(turn.position);
                if (!seen.insert(identity).second) continue;
                const bool safe = survives_reply(turn.position, side, focus);
                if (complete(turn.position, side)) {
                    if (safe) {
                        search.score(turn, side, identity);
                        if (better(turn, best)) best = turn;
                    }
                } else {
                    search.score(turn, side, identity);
                    if (safe) turn.score += 8.0;
                    bool pruned = false;
                    retain(next, turn, width, pruned);
                }
            }
        }
        // Compare the strongest prefixes first if the time limit interrupts
        // the next layer, and reach complete turns cheaply in the first pass.
        std::sort_heap(next.begin(), next.end(), better);
        current.swap(next);
    }
}

} // namespace chain_safety_detail

inline std::optional<search_detail::Plan> find_chain_safety_turn(search_detail::Search& search,
                                                                 const Game& position) {
    using namespace chain_safety_detail;
    if (search.cutoff || position.outcome() || !position.legal_count() ||
        detail::count(position.captured_cells(position.turn())) < 5 || position.steps() >= 3) return std::nullopt;

    Budget budget{std::min(search.deadline, Clock::now() + std::chrono::milliseconds(18))};
    const auto focus = exposed_focus(position, budget);
    if (!focus) return std::nullopt;

    Plan best;
    enumerate(search, position, focus, 6, budget, best);
    if (budget.available() && best.position.outcome() != position.turn()) {
        enumerate(search, position, focus, 38, budget, best);
    }
    search.nodes += budget.actions;
    if (!best.size) return std::nullopt;
    return best;
}

} // namespace virus_war::pilot::hybrid_detail

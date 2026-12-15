#pragma once

#include <span>

#include "reply_search.hpp"

namespace virus_war::pilot::hybrid_detail {

namespace chain_cut_detail {

using search_detail::Clock;
using search_detail::Plan;
using search_detail::Search;
using tuning::detail_eval::active;
using tuning::detail_eval::Bits;
using detail::count;
using detail::square;
using detail::vicinity;

inline bool visit(Search& search, unsigned& budget) {
    if (!budget || Clock::now() >= search.deadline) return false;
    --budget;
    ++search.nodes;
    return true;
}

template <typename Accept>
bool visit_support_cuts(Search& search, const Plan& prefix, int side, Bits supports,
                        unsigned& budget, int preparations, Accept& accept) {
    if (!supports) return accept(prefix);
    const auto& position = prefix.position;
    if (search_detail::complete(position, side)) return false;

    const int spare = std::min(preparations, 3 - position.steps() - count(supports));
    if (spare < 0) return false;
    const Bits walls = position.captured_cells(side);
    const Bits available = position.empty_cells() | position.live_cells(3 - side);
    const Bits legal = vicinity(active(position.live_cells(side), walls)) & available;
    Bits choices = legal & supports;
    if (choices) {
        // A support capture extends reach, so taking one now preserves the
        // remaining paths to every other support.
        choices = square(detail::select(choices, 0));
    } else {
        // Look backwards through accessible captured chains to find preparatory
        // placements and captures within the remaining action count.
        Bits approach = supports;
        for (int step = 0; step < spare; ++step) {
            approach = vicinity(active(approach, walls)) & available;
        }
        choices = legal & approach;
    }

    while (choices) {
        if (!visit(search, budget)) return false;
        const int action = detail::select(choices, 0);
        const Bits cell = square(action);
        choices &= ~cell;
        const auto next = search_detail::extend(prefix, action);
        const int remaining_preparations = preparations - int(!(supports & cell));
        if (visit_support_cuts(search, next, side, supports & ~cell, budget, remaining_preparations, accept)) {
            return true;
        }
    }
    return false;
}

inline bool capture_supports(Search& search, const Plan& prefix, int side, Bits supports,
                             unsigned& budget, Plan& result) {
    auto accept = [&](const Plan& cut) {
        result = cut;
        return true;
    };
    return visit_support_cuts(search, prefix, side, supports, budget, 3, accept);
}

inline bool finish_turn(Search& search, Plan& plan, int side, unsigned& budget) {
    while (!search_detail::complete(plan.position, side)) {
        const int moves = plan.position.legal_count();
        const unsigned reserve = 2 - plan.position.steps();
        Plan best;
        for (int rank = 0; rank < moves && budget > reserve; ++rank) {
            if (!visit(search, budget)) break;
            auto next = search_detail::extend(plan, plan.position.action_at(rank));
            search.score(next, side, search_detail::key(next.position));
            if (search_detail::better(next, best)) best = next;
        }
        if (best.size == 0) return false;
        plan = best;
    }
    search.score(plan, side, search_detail::key(plan.position));
    return true;
}

struct CutTarget {
    Bits supports;
    double loss;
    int size;
};

inline std::vector<CutTarget> cut_targets(const Search& search, const Game& position) {
    const int side = position.turn();
    const int defender = 3 - side;
    const int remaining = 3 - position.steps();
    const Bits defender_walls = position.captured_cells(defender);
    if (position.outcome() || remaining <= 0 || !defender_walls || Clock::now() >= search.deadline) return {};

    const Bits attacker_live = position.live_cells(side);
    if (!attacker_live) return {};
    const Bits defender_live = position.live_cells(defender);
    const Bits attacker_walls = position.captured_cells(side);
    const Bits attacker_active = active(attacker_live, attacker_walls);
    const Bits defender_active = active(defender_live, defender_walls);
    const Bits empty = position.empty_cells();
    const Bits before = vicinity(defender_active);
    const Bits direct = vicinity(attacker_active);
    Bits reachable;
    std::vector<CutTarget> targets;
    Bits connected = defender_walls & defender_active;
    while (connected) {
        const Bits component = active(square(detail::select(connected, 0)), connected);
        connected &= ~component;
        const Bits supports = vicinity(component) & defender_live;
        if (!supports || count(supports) > remaining) continue;
        if (supports & ~direct) {
            if (!reachable) reachable = tuning::detail_eval::reachable_in_turn(attacker_active, attacker_walls, empty | defender_live);
            if (supports & ~reachable) continue;
        }
        const Bits after = vicinity(active(defender_live & ~supports, defender_walls));
        const Bits lost = before & ~after;
        const double loss = count(lost & empty) + search.weights.capture * count(lost & attacker_live);
        if (loss > 0) targets.push_back({supports, loss, count(component)});
    }

    std::ranges::sort(targets, [](const CutTarget& left, const CutTarget& right) {
        return left.loss > right.loss || (left.loss == right.loss && left.size > right.size);
    });
    return targets;
}

inline void collect_finishes(Search& search, const Plan& prefix, int side, unsigned& budget,
                             unsigned limit, std::vector<Plan>& replies, std::span<const Plan> retained) {
    if (search_detail::complete(prefix.position, side)) {
        const auto identity = search_detail::key(prefix.position);
        const auto matches = [&](const Plan& reply) { return search_detail::key(reply.position) == identity; };
        if (std::ranges::any_of(retained, matches) || std::ranges::any_of(replies, matches)) return;
        auto scored = prefix;
        search.score(scored, side, identity);
        bool discarded = false;
        search_detail::retain(replies, scored, limit, discarded);
        return;
    }

    for (int rank = 0; rank < prefix.position.legal_count(); ++rank) {
        if (!visit(search, budget)) break;
        const auto next = search_detail::extend(prefix, prefix.position.action_at(rank));
        collect_finishes(search, next, side, budget, limit, replies, retained);
    }
}

} // namespace chain_cut_detail

// Spend at most node_budget simulated actions on one verified, complete reply.
// Empty results can mean the optional search ran out of time or actions.
inline bool find_chain_cut_reply(search_detail::Search& search, const Game& position,
                                 unsigned node_budget, search_detail::Plan& result) {
    using namespace chain_cut_detail;
    if (!node_budget) return false;
    const int side = position.turn();
    for (const auto& target : cut_targets(search, position)) {
        Plan plan;
        if (capture_supports(search, Plan{position}, side, target.supports, node_budget, plan) &&
            finish_turn(search, plan, side, node_budget)) {
            result = plan;
            return true;
        }
        if (!node_budget || Clock::now() >= search.deadline) break;
    }
    return false;
}

// Search the shortest approaches to each cut so spare actions can improve
// the rest of the board. Retain the highest-scoring distinct full turns.
inline std::vector<search_detail::Plan> find_chain_cut_replies(search_detail::Search& search,
                                                              const Game& position, unsigned node_budget,
                                                              unsigned max_replies,
                                                              std::span<const search_detail::Plan> retained = {}) {
    using namespace chain_cut_detail;
    if (!node_budget || !max_replies) return {};
    const int side = position.turn();
    std::vector<Plan> replies;
    for (const auto& target : cut_targets(search, position)) {
        bool found_cut = false;
        auto accept = [&](const Plan& cut) {
            found_cut = true;
            collect_finishes(search, cut, side, node_budget, max_replies, replies, retained);
            return !node_budget || Clock::now() >= search.deadline;
        };
        const int spare = 3 - position.steps() - count(target.supports);
        for (int preparations = 0; preparations <= spare && !found_cut; ++preparations) {
            if (visit_support_cuts(search, Plan{position}, side, target.supports, node_budget, preparations, accept)) {
                break;
            }
            if (!node_budget || Clock::now() >= search.deadline) break;
        }
        if (!node_budget || Clock::now() >= search.deadline) break;
    }
    std::sort_heap(replies.begin(), replies.end(), search_detail::better);
    return replies;
}

} // namespace virus_war::pilot::hybrid_detail

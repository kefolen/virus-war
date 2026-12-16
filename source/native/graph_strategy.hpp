#pragma once

#include "tuning_bot.hpp"

namespace virus_war::pilot::graph_strategy {

inline constexpr double adjustment_bound = 1.0;

struct Terms {
    double stable_access = 0.0;
    double cascade = 0.0;
    double bridge = 0.0;
    double anchor_slots = 0.0;
};

namespace strategy_detail {

using namespace virus_war::detail;
using tuning::detail_eval::active;
using tuning::detail_eval::reachable_in_turn;

struct SideMasks {
    Bits live;
    Bits walls;
    Bits active;
};

inline constexpr int threat_limit = 3;

inline int safe_bridge_gain(SideMasks own, SideMasks enemy, Bits empty, Bits own_reach, Bits direct_captures) {
    int best = 0;
    const Bits newly_reachable = empty & ~own_reach;
    while (direct_captures && newly_reachable && best < threat_limit) {
        const Bits target = square(select(direct_captures, 0));
        direct_captures &= ~target;
        const Bits remaining_enemy = enemy.live & ~target;
        if (!remaining_enemy) continue;

        // The captured mark becomes part of our wall component. Count only
        // empty cells that the new component can reach from a living anchor.
        const Bits component = active(target, own.walls);
        const Bits border = vicinity(component);
        const int gain = count(border & newly_reachable);
        if (gain <= best) continue;

        const Bits anchors = border & own.live;
        if (!anchors) continue;
        const Bits remaining_active = active(remaining_enemy, enemy.walls);
        const Bits reply = reachable_in_turn(remaining_active, enemy.walls, empty | own.live);
        if (!(reply & anchors)) best = std::min(gain, threat_limit);
    }
    return best;
}

inline int anchor_slots(SideMasks owner, Bits defender_live, Bits empty) {
    if (!owner.walls || !owner.live || !defender_live || !empty) return 0;

    const Bits open = full & ~owner.walls;
    Bits slots = reachable_in_turn(owner.active, owner.walls, empty | defender_live) & empty;
    int count_slots = 0;
    while (slots && count_slots < threat_limit) {
        const Bits component = active(square(select(slots, 0)), open);
        if (!(component & owner.live) && (defender_live & ~component)) {
            count_slots += count(slots & component);
        }
        slots &= ~component;
    }
    return std::min(count_slots, threat_limit);
}

} // namespace strategy_detail

inline Terms terms(const Game& position, int side, detail::Bits own_active, detail::Bits enemy_active) {
    if (position.outcome() || position.steps()) return {};

    using namespace strategy_detail;
    const SideMasks own{position.live_cells(side), position.captured_cells(side), own_active};
    const SideMasks enemy{position.live_cells(3 - side), position.captured_cells(3 - side), enemy_active};
    const Bits empty = position.empty_cells();
    const Bits own_reach = vicinity(own.active);
    const Bits direct = own_reach & enemy.live;
    const double stable = tuning::detail_eval::durable_frontier(own.live, own.walls, own.active,
        enemy.live, enemy.walls, enemy.active, empty, 1.2, true);
    const int direct_count = std::min(count(direct), threat_limit);
    const int cascade = direct_count && direct_count < threat_limit
        ? std::min(count(reachable_in_turn(own.active, own.walls, enemy.live) & enemy.live), threat_limit) - direct_count
        : 0;
    const int bridge = safe_bridge_gain(own, enemy, empty, own_reach, direct);
    const double limit = threat_limit;
    return {
        .stable_access = std::min(stable / 6.0, 1.0),
        .cascade = cascade / (limit - 1.0),
        .bridge = bridge / limit,
        .anchor_slots = anchor_slots(own, enemy.live, empty) / limit,
    };
}

inline double adjustment(const Game& position, int side, detail::Bits own_active, detail::Bits enemy_active) {
    const auto own = terms(position, side, own_active, enemy_active);
    const auto enemy = terms(position, 3 - side, enemy_active, own_active);
    const double own_threat = std::max(own.cascade, own.bridge);
    const double enemy_threat = std::max(enemy.cascade, enemy.bridge);
    return std::clamp(0.30 * (own.stable_access - enemy.stable_access) + 0.45 * (own_threat - enemy_threat) +
                      0.25 * (own.anchor_slots - enemy.anchor_slots),
                      -adjustment_bound, adjustment_bound);
}

} // namespace virus_war::pilot::graph_strategy

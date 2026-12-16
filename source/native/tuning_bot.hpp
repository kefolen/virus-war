#pragma once

#include <algorithm>
#include <array>
#include <limits>

#include "game.hpp"

namespace virus_war::tuning {

struct Weights {
    double capture = 1.2;
    double material = 0;
    double space = 0;
    double cut_penalty = 0;
    double protection = 0;
    double durable_access = 0;
    double durable_access_late = 0;
    double early_tempo = 0;
    bool fortress_bound = false;
    double early_capture_material = 0;
    double early_active_component = 0;
    double frontier_growth = 0;
    bool reuse_current_reach = false;
    bool joint_anchor_safety = false;
    double (*completed_turn_adjustment)(const Game&, int side, detail::Bits own_active,
                                        detail::Bits enemy_active) = nullptr;
};

namespace detail_eval {

using virus_war::detail::Bits;
using virus_war::detail::count;
using virus_war::detail::full;
using virus_war::detail::square;
using virus_war::detail::vicinity;

inline unsigned int next_random(unsigned int& rng) {
    rng = rng * 1664525u + 1013904223u;
    return rng;
}

inline Bits active(Bits live, Bits captured) {
    Bits reached = live;
    Bits frontier = live;
    while (frontier) {
        frontier = vicinity(frontier) & captured & ~reached;
        reached |= frontier;
    }
    return reached;
}

inline int connected_wall_bonus(Bits active_walls) {
    int largest = 0;
    while (count(active_walls) > largest) {
        const Bits start = square(virus_war::detail::select(active_walls, 0));
        const Bits component = active(start, active_walls);
        active_walls &= ~component;
        largest = std::max(largest, count(component));
    }
    // A single captured cell only earns the material bonus.
    return std::max(0, largest - 1);
}

inline Bits reachable_in_turn(Bits sources, Bits walls, Bits available) {
    for (int step = 0; step < 3; ++step) {
        const Bits next = vicinity(sources) & available & ~sources;
        if (!next) break;
        sources = active(sources | next, walls);
    }
    return sources;
}

inline void capture_reachable_anchors(Bits& sources, Bits& anchors, Bits walls) {
    while (const Bits captures = vicinity(sources) & anchors) {
        anchors &= ~captures;
        sources = active(sources | captures, walls);
    }
}

// Taking any reachable anchor first cannot reduce the attacker's reach.
// With two anchors there is room for one other action; with three there is none.
inline bool can_cut_together(Bits anchors, int anchor_count, Bits attacker, Bits walls, Bits available) {
    capture_reachable_anchors(attacker, anchors, walls);
    if (!anchors) return true;
    if (anchor_count == 3) return false;

    const Bits approaches = vicinity(active(anchors, walls));
    Bits setups = vicinity(attacker) & available & ~attacker & approaches;
    while (setups) {
        const Bits at = square(virus_war::detail::select(setups, 0));
        setups &= ~at;
        Bits sources = active(attacker | at, walls);
        Bits remaining = anchors;
        capture_reachable_anchors(sources, remaining, walls);
        if (!remaining) return true;
    }
    return false;
}

inline double exposed_frontier(Bits defender_live, Bits defender_walls, Bits defender_active,
                               Bits attacker_live, Bits attacker_walls, Bits attacker_active,
                               Bits empty, double capture_weight) {
    Bits connected_walls = defender_walls & defender_active;
    if (!connected_walls || !attacker_active) return 0;

    const Bits available = empty | defender_live;
    const Bits direct = vicinity(attacker_active);
    Bits reachable;
    const Bits before = vicinity(defender_active);
    double largest_loss = 0;
    while (connected_walls) {
        const Bits start = square(virus_war::detail::select(connected_walls, 0));
        const Bits component = active(start, connected_walls);
        connected_walls &= ~component;
        const Bits anchors = vicinity(component) & defender_live;
        const int anchor_count = count(anchors);
        if (anchor_count > 3) continue;
        if (anchors & ~direct) {
            if (!reachable) reachable = reachable_in_turn(attacker_active, attacker_walls, available);
            if (anchors & ~reachable) continue;
            if (anchor_count > 1 && !can_cut_together(anchors, anchor_count, attacker_active, attacker_walls, available)) {
                continue;
            }
        }

        // Count only targets that cannot still be reached through surviving support.
        const Bits after = vicinity(active(defender_live & ~anchors, defender_walls));
        const Bits lost = before & ~after;
        const double loss = count(lost & empty) + capture_weight * count(lost & attacker_live);
        largest_loss = std::max(largest_loss, loss);
    }
    return largest_loss;
}

inline double durable_frontier(Bits defender_live, Bits defender_walls, Bits defender_active,
                               Bits attacker_live, Bits attacker_walls, Bits attacker_active,
                               Bits empty, double capture_weight, bool joint_anchor_safety = false) {
    const Bits walls = defender_walls & defender_active;
    if (!walls || !attacker_live) return 0;

    const Bits wall_targets = vicinity(walls) & ~vicinity(defender_live) & (empty | attacker_live);
    if (!wall_targets) return 0;

    const Bits anchors = vicinity(walls) & defender_live;
    const Bits direct = vicinity(attacker_active);
    const bool has_indirect = bool(anchors & ~direct);
    if (!has_indirect && (!joint_anchor_safety || count(anchors) <= 3)) return 0;
    const Bits available = empty | defender_live;
    const Bits threatened = has_indirect ? reachable_in_turn(attacker_active, attacker_walls, available) : direct;
    const Bits safe = anchors & ~threatened;
    if (!safe && !joint_anchor_safety) return 0;

    // A single safe anchor is enough to keep a component usable. Combine
    // those components before counting targets to avoid rewarding overlap.
    Bits targets;
    if (safe) targets = (anchors & threatened) ? wall_targets & vicinity(active(safe, walls) & walls) : wall_targets;
    if (joint_anchor_safety) {
        Bits remaining = walls & vicinity(wall_targets & ~targets);
        while (remaining) {
            const Bits start = square(virus_war::detail::select(remaining, 0));
            const Bits component = active(start, walls);
            remaining &= ~component;
            const Bits extra = vicinity(component) & wall_targets & ~targets;
            if (!extra) continue;

            const Bits support = vicinity(component) & anchors;
            const int size = count(support);
            if (size > 3 || (size > 1 && (support & ~direct) &&
                             !can_cut_together(support, size, attacker_active, attacker_walls, available))) {
                targets |= extra;
            }
        }
    }
    return count(targets & empty) + capture_weight * count(targets & attacker_live);
}

inline bool protected_mark(Bits live, Bits enemy, Bits walls) {
    if (!live || !enemy || !walls) return false;
    Bits unseen = full & ~(walls | enemy);
    Bits frontier = enemy;
    while (frontier && (live & unseen)) {
        frontier = vicinity(frontier) & unseen;
        unseen &= ~frontier;
    }
    return bool(live & unseen);
}

inline int space_difference(Bits own, Bits enemy, Bits empty, Bits own_corner, Bits enemy_corner) {
    Bits unseen_own = empty;
    Bits unseen_enemy = empty;
    Bits unclaimed = empty;
    int result = 0;
    while (unclaimed && (own || enemy || own_corner || enemy_corner)) {
        own = (vicinity(own) | own_corner) & unseen_own;
        enemy = (vicinity(enemy) | enemy_corner) & unseen_enemy;
        own_corner = {};
        enemy_corner = {};
        result += count(own & ~enemy & unclaimed) - count(enemy & ~own & unclaimed);
        unclaimed &= ~(own | enemy);
        unseen_own &= ~own;
        unseen_enemy &= ~enemy;
    }
    return result;
}

inline Bits opening_corner(Bits live, Bits enemy_walls, Bits empty, int side) {
    if (live || enemy_walls) return {};
    return square(side == 1 ? 0 : cell_count - 1) & empty;
}

inline double growth_coverage(Bits sources, Bits walls, Bits empty, Bits corner) {
    const Bits first = (vicinity(sources) | corner) & empty;
    const Bits expanded = active(sources | first, walls);
    const Bits second = vicinity(expanded) & empty;
    const Bits third = vicinity(active(expanded | second, walls)) & empty;
    return count(second) + 0.5 * count(third & ~second);
}

inline double first_attack(Bits attacker, Bits walls, Bits defender, Bits empty) {
    constexpr std::array<double, 3> values{1, 0.6, 0.3};
    double threat = 0;
    for (double weight : values) {
        const Bits reached = vicinity(attacker) & (empty | defender) & ~attacker;
        if (!reached) break;
        threat += weight * count(reached & defender);
        attacker = active(attacker | reached, walls);
    }
    return std::min(3.0, threat);
}

inline double evaluate(const Game& position, int side, const Weights& weights) {
    const int outcome = position.outcome();
    constexpr double win_score = 1e9;
    if (outcome) return outcome == draw ? 0 : (outcome == side ? win_score : -win_score);

    const int enemy_side = 3 - side;
    const Bits own_live = position.live_cells(side);
    const Bits enemy_live = position.live_cells(enemy_side);
    const Bits own_walls = position.captured_cells(side);
    const Bits enemy_walls = position.captured_cells(enemy_side);
    const Bits empty = position.empty_cells();
    bool own_protected = false;
    bool enemy_protected = false;
    const bool fortress_bound = weights.fortress_bound && !position.steps();
    if ((own_walls && enemy_walls) || weights.protection != 0 || fortress_bound) {
        own_protected = protected_mark(own_live, enemy_live, own_walls);
        if (own_protected || weights.protection != 0 || fortress_bound) {
            enemy_protected = protected_mark(enemy_live, own_live, enemy_walls);
        }
        if (own_protected && enemy_protected) return 0;
    }

    const bool own_cached = weights.reuse_current_reach && position.turn() == side;
    const bool enemy_cached = weights.reuse_current_reach && position.turn() == enemy_side;
    const Bits own_active = own_cached ? position.reached_cells() : active(own_live, own_walls);
    const Bits enemy_active = enemy_cached ? position.reached_cells() : active(enemy_live, enemy_walls);
    const Bits own_corner = opening_corner(own_live, enemy_walls, empty, side);
    const Bits enemy_corner = opening_corner(enemy_live, own_walls, empty, enemy_side);
    const Bits own_targets = own_cached ? position.legal_targets() : vicinity(own_active) | own_corner;
    const Bits enemy_targets = enemy_cached ? position.legal_targets() : vicinity(enemy_active) | enemy_corner;
    const int grow = count(own_targets & empty) - count(enemy_targets & empty);
    const int captures = count(own_targets & enemy_live) - count(enemy_targets & own_live);
    const int material = count(own_live) - count(enemy_live);
    double value = grow + weights.capture * captures + weights.material * material;
    if (weights.protection != 0) value += weights.protection * (int(own_protected) - int(enemy_protected));
    if (weights.space != 0) {
        value += weights.space * space_difference(own_active, enemy_active, empty, own_corner, enemy_corner);
    }
    if (weights.frontier_growth != 0) {
        const double phase = std::clamp((count(empty) - 42) / 24.0, 0.0, 1.0);
        if (phase > 0) {
            const double own = growth_coverage(own_active, own_walls, empty, own_corner);
            const double enemy = growth_coverage(enemy_active, enemy_walls, empty, enemy_corner);
            value += weights.frontier_growth * phase * (own - enemy);
        }
    }
    if (weights.cut_penalty != 0 && !position.steps()) {
        // Charge the side handing over a fragile position. Keep intermediate
        // beam positions open to placements that add support later in the turn.
        if (position.turn() == side) {
            value += weights.cut_penalty * exposed_frontier(enemy_live, enemy_walls, enemy_active,
                own_live, own_walls, own_active, empty, weights.capture);
        } else {
            value -= weights.cut_penalty * exposed_frontier(own_live, own_walls, own_active,
                enemy_live, enemy_walls, enemy_active, empty, weights.capture);
        }
    }
    if (weights.durable_access != 0 || weights.durable_access_late != 0) {
        const double own_durable = durable_frontier(own_live, own_walls, own_active,
            enemy_live, enemy_walls, enemy_active, empty, weights.capture, weights.joint_anchor_safety);
        const double enemy_durable = durable_frontier(enemy_live, enemy_walls, enemy_active,
            own_live, own_walls, own_active, empty, weights.capture, weights.joint_anchor_safety);
        double access_weight = weights.durable_access;
        if (weights.durable_access_late != 0) {
            const double phase = std::clamp((68 - count(empty)) / 24.0, 0.0, 1.0);
            access_weight += phase * (weights.durable_access_late - weights.durable_access);
        }
        value += access_weight * (own_durable - enemy_durable);
    }
    const bool score_tempo = weights.early_tempo != 0 && !position.steps() && own_live && enemy_live;
    const Bits walls = own_walls | enemy_walls;
    const bool score_captured = (weights.early_capture_material != 0 || weights.early_active_component != 0) && walls;
    if (score_tempo || score_captured) {
        const double phase = std::min({1.0, (count(empty) - 50) / 20.0, (10 - count(walls)) / 6.0});
        if (phase > 0) {
            if (score_tempo) {
                const double attack = position.turn() == side ? first_attack(own_active, own_walls, enemy_live, empty) :
                    -first_attack(enemy_active, enemy_walls, own_live, empty);
                value += weights.early_tempo * phase * attack;
            }
            if (score_captured && weights.early_capture_material != 0) {
                value += phase * weights.early_capture_material * (count(own_walls) - count(enemy_walls));
            }
            if (score_captured && weights.early_active_component != 0) {
                const int own_component = connected_wall_bonus(own_active & own_walls);
                const int enemy_component = connected_wall_bonus(enemy_active & enemy_walls);
                value += phase * weights.early_active_component * (own_component - enemy_component);
            }
        }
    }

    if (!position.steps() && weights.completed_turn_adjustment) {
        value += weights.completed_turn_adjustment(position, side, own_active, enemy_active);
    }
    // The owner of a permanently protected mark can avoid elimination by
    // passing until the opponent runs out of board actions or accepts a draw.
    if (fortress_bound && own_protected) return std::max(0.0, value);
    if (fortress_bound && enemy_protected) return std::min(0.0, value);
    return value;
}

struct Node {
    Game position;
    double score = -std::numeric_limits<double>::infinity();
    unsigned int tie = 0;
    int first_action = pass;
};

inline bool better(double score, unsigned int tie, const Node& previous) {
    return score > previous.score || (score == previous.score && tie > previous.tie);
}

} // namespace detail_eval

// Select the first action of a promising full turn. Keep a bounded set of
// partial turns and compare finished turns, including an optional pass.
inline int beam_action(const Game& position, const Weights& weights, unsigned int& rng, int beam_width) {
    using namespace detail_eval;
    if (position.outcome() || position.legal_count() == 0) return pass;
    constexpr int max_beam = 16;
    const int limit = std::clamp(beam_width, 1, max_beam);
    const int side = position.turn();
    std::array<Node, max_beam> current, next;
    current[0].position = position;
    int count_current = 1;
    Node best;
    for (int depth = 0; count_current; ++depth) {
        int count_next = 0;
        for (int index = 0; index < count_current; ++index) {
            const Node& node = current[index];
            const int moves = node.position.legal_count();
            const int first = depth == 0 && position.steps() == 0 ? -1 : 0;
            for (int rank = first; rank < moves; ++rank) {
                const int action = rank < 0 ? pass : node.position.action_at(rank);
                Game after = node.position;
                after.play(action);
                const int first_action = depth == 0 ? action : node.first_action;
                if (after.outcome() == side) return first_action;
                const double score = evaluate(after, side, weights);
                const unsigned int tie = next_random(rng);
                if (after.outcome() || after.turn() != side) {
                    if (better(score, tie, best)) best = {after, score, tie, first_action};
                    continue;
                }
                int slot = std::min(count_next, limit - 1);
                if (count_next == limit && !better(score, tie, next[slot])) continue;
                while (slot > 0 && better(score, tie, next[slot - 1])) {
                    next[slot] = next[slot - 1];
                    --slot;
                }
                next[slot] = {after, score, tie, first_action};
                if (count_next < limit) ++count_next;
            }
        }
        count_current = count_next;
        for (int index = 0; index < count_current; ++index) current[index] = next[index];
    }
    return best.first_action;
}

} // namespace virus_war::tuning

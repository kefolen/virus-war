#pragma once

#include <optional>

#include "reply_search.hpp"

namespace virus_war::pilot::hybrid_detail {

inline std::optional<search_detail::Plan> find_chain_anchor_turn(search_detail::Search& search,
                                                                const Game& position) {
    using namespace search_detail;
    using tuning::detail_eval::active;
    using tuning::detail_eval::durable_frontier;
    using tuning::detail_eval::exposed_frontier;
    using tuning::detail_eval::reachable_in_turn;
    using detail::square;
    using detail::vicinity;

    const int side = position.turn();
    const auto own_walls = position.captured_cells(side);
    if (!own_walls || search.expired()) return std::nullopt;
    const auto own_live = position.live_cells(side);
    const auto enemy_live = position.live_cells(3 - side);
    const auto enemy_walls = position.captured_cells(3 - side);
    const auto empty = position.empty_cells();
    const auto own_active = active(own_live, own_walls);
    const auto enemy_active = active(enemy_live, enemy_walls);
    const auto capture_weight = search.weights.capture;
    if (!exposed_frontier(own_live, own_walls, own_active, enemy_live, enemy_walls, enemy_active,
                          empty, capture_weight)) return std::nullopt;

    const auto threatened = reachable_in_turn(enemy_active, enemy_walls, empty | own_live);
    auto anchors = vicinity(own_walls & own_active) & empty & ~threatened;
    if (!anchors) return std::nullopt;
    double best_access = durable_frontier(own_live, own_walls, own_active, enemy_live, enemy_walls,
                                          enemy_active, empty, capture_weight);
    Plan prefix;
    while (anchors && search.visit()) {
        const int action = detail::select(anchors, 0);
        const auto anchor = square(action);
        anchors &= ~anchor;
        // This empty cell is already a legal placement via the active chain.
        const double access = durable_frontier(own_live | anchor, own_walls, own_active | anchor,
                                               enemy_live, enemy_walls, enemy_active, empty & ~anchor,
                                               capture_weight);
        if (access <= best_access) continue;
        best_access = access;
        prefix = extend(Plan{position}, action);
    }
    if (!prefix.size || search.cutoff) return std::nullopt;
    if (!complete(prefix.position, side)) {
        const auto suffix = beam_turn(search, prefix.position, 12, 1).plans;
        if (suffix.empty() || search.cutoff) return std::nullopt;
        for (int index = 0; index < suffix.front().size; ++index) {
            prefix = extend(prefix, suffix.front().actions[index]);
        }
    }
    search.score(prefix, side, key(prefix.position));
    return prefix;
}

} // namespace virus_war::pilot::hybrid_detail

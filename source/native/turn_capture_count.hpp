#pragma once

#include <algorithm>
#include <chrono>
#include <optional>

#include "tuning_bot.hpp"

namespace virus_war::pilot {

inline std::optional<unsigned> maximum_turn_captures(const Game& position,
                                                      std::chrono::steady_clock::time_point deadline) {
    using std::chrono::steady_clock;
    using tuning::detail_eval::active;
    using tuning::detail_eval::reachable_in_turn;

    if (steady_clock::now() >= deadline) return std::nullopt;
    const int remaining = 3 - position.steps();
    const int legal = position.legal_count();
    if (position.outcome() || remaining <= 0 || !legal) return 0;

    const int captures = position.capture_count();
    if (remaining == 1) return captures ? 1u : 0u;

    const int side = position.turn();
    const auto enemy = position.live_cells(3 - side);
    if (!enemy) return 0;
    const auto walls = position.captured_cells(side);
    const auto empty = position.empty_cells();
    auto sources = active(position.live_cells(side), walls);
    // A player still entering the board has one legal opening corner. Using
    // it as a source before paying for placement only loosens the upper bound.
    if (!sources) sources = detail::square(position.action_at(0));
    const auto reachable = reachable_in_turn(sources, walls, empty | enemy);
    const auto upper = static_cast<unsigned>(std::min(remaining, detail::count(reachable & enemy)));
    if (!upper || (upper == 1 && captures)) return upper;

    unsigned best = 0;
    for (const bool capture : {true, false}) {
        const int count = capture ? captures : legal;
        for (int rank = 0; rank < count; ++rank) {
            if (steady_clock::now() >= deadline) return std::nullopt;
            const int action = capture ? position.capture_at(rank) : position.action_at(rank);
            if (!capture && !(empty & detail::square(action))) continue;

            auto next = position;
            next.play(action);
            unsigned total = capture ? 1u : 0u;
            if (!next.outcome() && next.turn() == side) {
                const auto suffix = maximum_turn_captures(next, deadline);
                if (!suffix) return std::nullopt;
                total += *suffix;
            }
            best = std::max(best, total);
            if (best == upper) return best;
        }
    }
    return best;
}

} // namespace virus_war::pilot

#pragma once

#include <optional>
#include <type_traits>

#include "reply_search.hpp"

namespace virus_war::pilot {

struct EndgameResult {
    bool attempted = false;
    bool cutoff = false;
    int outcome = 0;
    std::uint64_t nodes = 0;
    std::optional<Decision> decision;
};

enum class EndgameMode { exact_only, bounds };

namespace endgame_detail {

using search_detail::Clock;
using search_detail::Key;
using search_detail::KeyHash;
using search_detail::key;

inline detail::Bits future_reach(const Game& position, int side) {
    using tuning::detail_eval::active;
    using tuning::detail_eval::opening_corner;
    const auto walls = position.captured_cells(3 - side);
    const auto live = position.live_cells(side);
    const auto seeds = live | opening_corner(live, walls, position.empty_cells(), side);
    return active(seeds, detail::full & ~walls);
}

inline unsigned potential(const Game& position) {
    const auto x_reach = future_reach(position, 1);
    const auto o_reach = future_reach(position, 2);
    // Opponent-captured cells never become traversable. A reachable empty cell
    // can be filled and later captured; an existing mark can only be captured.
    return 2 * detail::count((x_reach | o_reach) & position.empty_cells())
        + detail::count(x_reach & position.live_cells(2))
        + detail::count(o_reach & position.live_cells(1));
}

struct Line {
    int value = -2;
    std::array<int, 3> actions{pass, pass, pass};
    int size = 0;
};

struct Bounds {
    Line lower;
    Line upper{2};
};

template<EndgameMode mode = EndgameMode::exact_only>
class Solver {
public:
    explicit Solver(Clock::time_point deadline) : deadline_(deadline) {}

    std::optional<Line> search(const Game& position, int alpha, int beta) {
        if ((mode == EndgameMode::bounds || (nodes & 15) == 0) && Clock::now() >= deadline_) {
            cutoff = true;
            if constexpr (mode == EndgameMode::exact_only) ++nodes;
            return std::nullopt;
        }
        ++nodes;
        const auto side = position.turn();
        if (const int outcome = position.outcome()) {
            return Line{outcome == draw ? 0 : outcome == side ? 1 : -1};
        }
        const auto identity = key(position);
        if (const auto found = cache_.find(identity); found != cache_.end()) {
            if constexpr (mode == EndgameMode::bounds) {
                const auto& bounds = found->second;
                if (bounds.lower.value == bounds.upper.value || bounds.lower.value >= beta) return bounds.lower;
                if (bounds.upper.value <= alpha) return bounds.upper;
            } else {
                return found->second;
            }
        }

        std::array<int, cell_count + 1> actions;
        int size = 0;
        const bool can_pass = position.steps() == 0;
        int ceiling = 1;
        if constexpr (mode == EndgameMode::bounds) {
            const auto enemy_live = position.live_cells(3 - side);
            // Opposing captured walls never move. An enemy mark outside
            // this overestimate of reach cannot ever fall.
            if (position.captured_cells(3 - side) && (enemy_live & ~future_reach(position, side))) {
                ceiling = 0;
                if (position.captured_cells(side) && (position.live_cells(side) & ~future_reach(position, 3 - side))) {
                    const auto plan = can_pass ? search_detail::extend(search_detail::Plan{position}, pass) :
                        search_detail::fallback(position);
                    return Line{0, plan.actions, plan.size};
                }
            }
        }
        if (can_pass && position.passed()) actions[size++] = pass;
        for (int rank = 0, count = position.capture_count(); rank < count; ++rank) {
            actions[size++] = position.capture_at(rank);
        }
        const auto empty = position.empty_cells();
        for (int rank = 0, count = position.legal_count(); rank < count; ++rank) {
            const int action = position.action_at(rank);
            if (detail::square(action) & empty) actions[size++] = action;
        }
        if (can_pass && !position.passed()) actions[size++] = pass;
        if (!size) return std::nullopt;

        const auto initial_alpha = alpha;
        Line best;
        for (int index = 0; index < size; ++index) {
            auto after = position;
            after.play(actions[index]);
            // Consecutive actions by this player share the same minimax sign.
            const bool same_player = after.turn() == side;
            const auto reply = same_player ? search(after, alpha, beta) : search(after, -beta, -alpha);
            if (!reply) return std::nullopt;
            const auto value = same_player ? reply->value : -reply->value;
            if (value > best.value) {
                best = Line{value};
                best.actions[0] = actions[index];
                best.size = 1;
                if (same_player) {
                    std::copy_n(reply->actions.begin(), reply->size, best.actions.begin() + 1);
                    best.size += reply->size;
                }
            }
            alpha = std::max(alpha, value);
            if (alpha >= beta || best.value == ceiling) break;
        }
        if constexpr (mode == EndgameMode::bounds) {
            // Only a lower bound carries a move proven to reach the
            // stored value. Fail-low bounds serve internal cutoffs.
            auto& bounds = cache_[identity];
            if (best.value <= initial_alpha) {
                if (best.value < bounds.upper.value) bounds.upper = best;
            } else if (best.value >= beta && best.value != ceiling) {
                if (best.value > bounds.lower.value) bounds.lower = best;
            } else {
                bounds = {best, best};
            }
        } else if (best.value > initial_alpha && best.value < beta) {
            cache_.emplace(identity, best);
        }
        return best;
    }

    bool cutoff = false;
    std::uint64_t nodes = 0;

private:
    Clock::time_point deadline_;
    using CacheEntry = std::conditional_t<mode == EndgameMode::bounds, Bounds, Line>;
    std::unordered_map<Key, CacheEntry, KeyHash> cache_;
};

template<EndgameMode mode>
EndgameResult solve(const Game& position, Clock::time_point deadline) {

    EndgameResult result{.attempted = true};
    Solver<mode> solver(deadline);
    const auto line = solver.search(position, -2, 2);
    result.nodes = solver.nodes;
    result.cutoff = solver.cutoff || (mode == EndgameMode::bounds && Clock::now() >= deadline);
    if (!line || result.cutoff) return result;
    const auto side = position.turn();
    result.outcome = line->value > 0 ? side : line->value == 0 ? draw : 3 - side;
    if (line->value >= 0) {
        result.decision = Decision{line->actions, line->size, solver.nodes, false, 0};
    }
    return result;
}

} // namespace endgame_detail

inline EndgameResult solve_endgame(const Game& position, std::chrono::steady_clock::time_point deadline,
                                  unsigned max_potential = 14, EndgameMode mode = EndgameMode::exact_only) {
    if (position.outcome()) return {.outcome = position.outcome()};
    if (position.steps() >= 3 || endgame_detail::potential(position) > max_potential) return {};
    return mode == EndgameMode::bounds ?
        endgame_detail::solve<EndgameMode::bounds>(position, deadline) :
        endgame_detail::solve<EndgameMode::exact_only>(position, deadline);
}

} // namespace virus_war::pilot

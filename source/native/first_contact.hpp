#pragma once

#include "adaptive_replies.hpp"
#include "turn_capture_count.hpp"

namespace virus_war::pilot::hybrid_detail {

inline int captures_in(const Game& before, const Game& after, int side) {
    return detail::count(after.captured_cells(side) & ~before.captured_cells(side));
}

// Recover a complete turn that realizes an already verified capture count.
inline bool find_capture_turn(const Plan& prefix, int side, unsigned needed, Clock::time_point deadline, Plan& found) {
    if (Clock::now() >= deadline) return false;
    if (complete(prefix.position, side)) {
        if (needed) return false;
        found = prefix;
        return true;
    }
    const auto& position = prefix.position;
    const auto remaining = static_cast<unsigned>(3 - position.steps());
    if (needed > remaining) return false;
    if (!needed) {
        found = prefix;
        while (!complete(found.position, side)) {
            const auto& current = found.position;
            found = extend(found, current.legal_count() ? current.action_at(0) : pass);
        }
        return true;
    }
    for (const bool capture : {true, false}) {
        if (!capture && needed == remaining) break;
        const int targets = capture ? position.capture_count() : position.legal_count();
        for (int i = 0; i < targets && Clock::now() < deadline; ++i) {
            const auto at = capture ? position.capture_at(i) : position.action_at(i);
            if (!capture && position.cell_at(at) != 0) continue;
            if (find_capture_turn(extend(prefix, at), side, needed - capture, deadline, found)) return true;
        }
    }
    return false;
}

inline std::vector<Plan> opening_capture_plans(Search& search, const Game& position) {
    const auto deadline = std::min(search.deadline, Clock::now() + std::chrono::milliseconds(8));
    const auto maximum = maximum_turn_captures(position, deadline);
    if (!maximum || !*maximum) return {};
    const int side = position.turn();
    std::vector<Plan> result;
    for (int i = 0; i < position.legal_count() && Clock::now() < deadline; ++i) {
        const auto at = position.action_at(i);
        const auto prefix = extend(Plan{position}, at);
        const auto left = complete(prefix.position, side) ? std::optional<unsigned>{0} :
            maximum_turn_captures(prefix.position, deadline);
        if (!left) break;
        if (!*left && position.cell_at(at) != 3 - side) continue;

        Plan found;
        if (!find_capture_turn(prefix, side, *left, deadline, found)) break;
        search.score(found, side, key(found.position));
        append_reply(result, found);
    }
    std::ranges::sort(result, better);
    if (result.size() > 4) result.resize(4);
    return result;
}

inline std::optional<Plan> balanced_first_capture(Search& search, const Game& position) {
    if (search.cutoff || position.steps() || position.passed() ||
        position.captured_cells(1) || position.captured_cells(2) ||
        detail::count(position.empty_cells()) < 60 ||
        !position.live_cells(1) || !position.live_cells(2)) return std::nullopt;
    const auto now = Clock::now();
    const auto slice = std::min(Clock::duration(std::chrono::milliseconds(12)), (search.deadline - now) / 10);
    if (slice <= Clock::duration::zero()) return std::nullopt;
    const auto deadline = now + slice;
    const auto available = maximum_turn_captures(position, deadline);
    if (!available || !*available) return std::nullopt;

    const int side = position.turn();
    std::optional<Plan> best;
    std::unordered_set<Key, KeyHash> seen;
    const auto visit = [&](auto&& self, Plan prefix, unsigned taken) -> bool {
        if (Clock::now() >= deadline) return false;
        const auto& board = prefix.position;
        const auto identity = key(board);
        if (!seen.insert(identity).second) return true;
        if (complete(board, side)) {
            if (!taken) return true;
            search.score(prefix, side, identity);
            if (best && !better(prefix, *best)) return true;
            const auto reply = maximum_turn_captures(board, deadline);
            if (!reply) return false;
            if (*reply <= taken) best = prefix;
            return true;
        }

        // If this is the final action and the turn has yet to take a mark,
        // only immediately legal captures can complete a candidate.
        const bool captures_only = board.steps() == 2 && !taken;
        const int count = captures_only ? board.capture_count() : board.legal_count();
        for (int rank = 0; rank < count; ++rank) {
            const auto action = captures_only ? board.capture_at(rank) : board.action_at(rank);
            ++search.nodes;
            if (!self(self, extend(prefix, action), taken + (board.cell_at(action) == 3 - side))) return false;
        }
        return true;
    };
    if (!visit(visit, Plan{position}, 0)) return std::nullopt;
    return best;
}

inline double exchange_preference(int taken, unsigned exposed) {
    if (taken == 1) return exposed <= 1 ? 1.0 : -0.5;
    if (taken >= 2 && static_cast<unsigned>(taken) >= exposed) return 1.5;
    return 0;
}

} // namespace virus_war::pilot::hybrid_detail

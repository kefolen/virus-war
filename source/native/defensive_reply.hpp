#pragma once

#include "adaptive_replies.hpp"

namespace virus_war::pilot::hybrid_detail {

// Construct once for the entire root shortlist. Probes use a fraction of the
// remaining time and charge their simulated actions against the same cap.
struct DefensiveReplyBudget {
    explicit DefensiveReplyBudget(const Search& search) {
        const auto now = Clock::now();
        const auto cap = Clock::duration(std::chrono::milliseconds(10));
        deadline = now + std::clamp((search.deadline - now) / 8, Clock::duration::zero(), cap);
    }

    bool available() const { return actions && Clock::now() < deadline; }

    Clock::time_point deadline;
    unsigned actions = 3'200;
};

namespace defensive_reply_detail {

inline detail::Bits live_walls(const Game& position, int side) {
    const auto walls = position.captured_cells(side);
    return tuning::detail_eval::active(position.live_cells(side), walls) & walls;
}

inline int wall_loss(detail::Bits before, const Game& after, int side) {
    return detail::count(before & ~live_walls(after, side));
}

struct CutTarget {
    detail::Bits supports;
    int walls_lost;
};

inline std::vector<CutTarget> targets(const Game& position, detail::Bits connected, int threshold,
                                      const DefensiveReplyBudget& budget) {
    using tuning::detail_eval::active;
    const int defender = 3 - position.turn();
    const auto own = position.live_cells(defender);
    const auto walls = position.captured_cells(defender);
    const auto attacker_walls = position.captured_cells(position.turn());
    const auto attacker = active(position.live_cells(position.turn()), attacker_walls);
    const auto reachable = tuning::detail_eval::reachable_in_turn(attacker, attacker_walls, position.empty_cells() | own);
    auto remaining = connected;
    std::vector<CutTarget> result;
    while (remaining && budget.available()) {
        const auto component = active(detail::square(detail::select(remaining, 0)), remaining);
        remaining &= ~component;
        const auto supports = detail::vicinity(component) & own;
        if (!supports || (supports & ~reachable) || detail::count(supports) > 3 - position.steps()) continue;
        const int loss = detail::count(connected & ~active(own & ~supports, walls));
        if (loss < threshold) continue;
        if (std::ranges::none_of(result, [&](const CutTarget& target) {
                return target.supports.low == supports.low && target.supports.high == supports.high;
            })) result.push_back({supports, loss});
    }
    std::ranges::sort(result, [](const CutTarget& a, const CutTarget& b) {
        return a.walls_lost > b.walls_lost ||
            (a.walls_lost == b.walls_lost && detail::count(a.supports) < detail::count(b.supports));
    });
    return result;
}

} // namespace defensive_reply_detail

// Inject a legal answer that disconnects more live walls than any retained
// beam reply. Its ordinary evaluation is the only score used by the tree.
inline bool retain_defensive_chain_cut(Search& search, const Game& position, std::vector<Plan>& replies,
                                        DefensiveReplyBudget& budget) {
    using namespace defensive_reply_detail;
    if (replies.empty() || search.cutoff || position.outcome() || !budget.available()) return false;
    const auto side = position.turn();
    const auto defender = 3 - side;
    if (replies.front().position.outcome() == side || !position.live_cells(side)) return false;
    const auto connected = live_walls(position, defender);
    if (detail::count(connected) < 4) return false;

    int threshold = 4;
    for (const auto& reply : replies) {
        threshold = std::max(threshold, wall_loss(connected, reply.position, defender) + 1);
    }
    if (detail::count(connected) < threshold) return false;
    const auto threats = targets(position, connected, threshold, budget);
    if (threats.empty() || !budget.available()) return false;

    auto local = search;
    local.deadline = budget.deadline;
    local.nodes = 0;
    constexpr unsigned per_candidate_limit = 128;
    const auto allowance = std::min(per_candidate_limit, budget.actions);
    auto remaining = allowance;
    Plan chosen;
    for (const auto& threat : threats) {
        Plan reply;
        if (chain_cut_detail::capture_supports(local, Plan{position}, side, threat.supports, remaining, reply) &&
            chain_cut_detail::finish_turn(local, reply, side, remaining) &&
            wall_loss(connected, reply.position, defender) >= threshold) {
            chosen = reply;
            break;
        }
        if (!remaining || Clock::now() >= budget.deadline) break;
    }
    budget.actions -= allowance - remaining;
    search.nodes += local.nodes;
    if (!chosen.size || !append_reply(replies, chosen)) return false;
    std::ranges::sort(replies, better);
    ++search.tactical_replies;
    return true;
}

} // namespace virus_war::pilot::hybrid_detail

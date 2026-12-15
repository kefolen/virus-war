#pragma once

#include <unordered_set>

#include "capture_quiescence.hpp"
#include "adaptive_replies.hpp"
#include "exact_capture_replies.hpp"

namespace virus_war::pilot {
namespace alpha_beta_detail {

using namespace search_detail;

struct PositionEntry {
    std::vector<Plan> plans;
    std::size_t preferred = 0;
    unsigned bound_depth = 0;
    double lower = -infinity;
    double upper = infinity;
};

inline void retain_pass_draw(Search& search, const Game& position, std::vector<Plan>& plans) {
    if (position.passed() && !search.cutoff &&
        std::ranges::none_of(plans, [](const Plan& plan) { return plan.actions[0] == pass; })) {
        auto draw_plan = extend(Plan{position}, pass);
        search.score(draw_plan, position.turn(), key(draw_plan.position));
        plans.push_back(draw_plan);
    }
}

inline bool chain_cut_at_risk(const Game& position, int attacker) {
    using tuning::detail_eval::active;
    using tuning::detail_eval::exposed_frontier;
    const int defender = 3 - attacker;
    const auto defender_walls = position.captured_cells(defender);
    if (detail::count(defender_walls) < 3) return false;
    const auto defender_live = position.live_cells(defender);
    const auto defender_active = active(defender_live, defender_walls);
    if (detail::count(defender_active & defender_walls) < 3) return false;
    const auto attacker_live = position.live_cells(attacker);
    const auto attacker_walls = position.captured_cells(attacker);
    const auto attacker_active = position.turn() == attacker ? position.reached_cells() :
        active(attacker_live, attacker_walls);
    return exposed_frontier(defender_live, defender_walls, defender_active, attacker_live, attacker_walls,
                            attacker_active, position.empty_cells(), 1) > 0;
}

// Share this counter between the initial reply lists and later tree expansions.
struct ChainCutVerificationBudget {
    unsigned actions = 2'048;
};

inline unsigned append_verified_chain_cuts(Search& search, const Game& position, std::vector<Plan>& replies,
                                           ChainCutVerificationBudget& budget) {
    if (!budget.actions || search.cutoff || replies.empty() || Clock::now() >= search.deadline ||
        replies.front().position.outcome() == position.turn() || !chain_cut_at_risk(position, position.turn())) {
        return 0;
    }

    constexpr unsigned per_node_limit = 96;
    constexpr unsigned max_replies = 2;
    const auto nodes_before = search.nodes;
    const auto cuts = hybrid_detail::find_chain_cut_replies(search, position, std::min(budget.actions, per_node_limit),
                                                           max_replies, replies);
    budget.actions -= static_cast<unsigned>(search.nodes - nodes_before);
    if (cuts.empty()) return 0;

    replies.insert(replies.end(), cuts.begin(), cuts.end());
    std::ranges::sort(replies, better);
    const auto added = static_cast<unsigned>(cuts.size());
    search.tactical_replies += added;
    return added;
}

// Extend a reply list before any bounds or preferred moves are cached for it.
inline unsigned append_exact_capture_replies(Search& search, const Game& position, std::vector<Plan>& replies,
                                             int exact_capture_side) {
    const int side = position.turn();
    if (side != exact_capture_side || position.outcome() || position.captured_cells(side) || search.cutoff) return 0;

    auto captures = exact_capture_replies(search, position);
    if (search.cutoff) return 0;
    ++search.exact_capture_nodes;
    search.exact_capture_outcomes += static_cast<unsigned>(captures.size());
    if (captures.empty()) return 0;

    std::unordered_set<Key, KeyHash> seen;
    seen.reserve(replies.size() + captures.size());
    for (const auto& reply : replies) seen.insert(key(reply.position));
    unsigned added = 0;
    for (auto& capture : captures) {
        if (seen.insert(key(capture.position)).second) {
            replies.push_back(std::move(capture));
            ++added;
        }
    }
    if (added) {
        std::ranges::sort(replies, better);
        search.tactical_replies += added;
    }
    return added;
}

// One edge in this tree is a complete turn, possibly a pass. A position is
// expanded only once so all depths compare the same reduced tree.
class Tree {
public:
    explicit Tree(Search& search, unsigned width = 4, bool tactical = false, bool check_leaf_win = false,
                  bool cache_bounds = false, bool capture_quiescence = false, bool widen_critical_replies = false,
                  ChainCutVerificationBudget* cut_verification = nullptr, int exact_capture_side = 0)
        : search_(search), width_(width), tactical_(tactical), check_leaf_win_(check_leaf_win),
          cache_bounds_(cache_bounds), capture_quiescence_(capture_quiescence),
          widen_critical_replies_(widen_critical_replies), cut_verification_(cut_verification),
          exact_capture_side_(exact_capture_side) {}

    PositionEntry& expand(const Game& position, bool root) {
        auto [entry, inserted] = entries_.try_emplace(key(position));
        auto& result = entry->second;
        if (!inserted) return result;

        const bool widen = widen_critical_replies_ && chain_cut_at_risk(position, position.turn());
        const auto width = widen ? std::max(width_, 12u) : width_;
        result.plans = beam_turn(search_, position, root ? 3 * width : width, root ? 2 * width : width).plans;
        if (tactical_ && !search_.cutoff && !result.plans.empty() &&
            result.plans.front().position.outcome() != position.turn()) {
            Plan cut;
            if (hybrid_detail::find_chain_cut_reply(search_, position, 96, cut) &&
                std::ranges::none_of(result.plans, [&](const Plan& plan) {
                    return key(plan.position) == key(cut.position);
                })) {
                result.plans.push_back(cut);
                std::ranges::sort(result.plans, better);
                ++search_.tactical_replies;
            }
        }
        if (widen && !search_.cutoff && !result.plans.empty() &&
            result.plans.front().position.outcome() != position.turn()) {
            unsigned added = 0;
            for (const auto& cut : hybrid_detail::find_chain_cut_replies(search_, position, 128, 2)) {
                added += hybrid_detail::append_reply(result.plans, cut);
            }
            if (added) {
                search_.tactical_replies += added;
                std::ranges::sort(result.plans, better);
            }
        }
        if (cut_verification_ && !widen) {
            append_verified_chain_cuts(search_, position, result.plans, *cut_verification_);
        }
        if (exact_capture_side_) append_exact_capture_replies(search_, position, result.plans, exact_capture_side_);
        retain_pass_draw(search_, position, result.plans);
        return result;
    }

    double value(PositionEntry& entry, unsigned depth, double alpha, double beta) {
        if (cache_bounds_ && entry.bound_depth == depth) {
            if (entry.lower == entry.upper || entry.lower >= beta) return entry.lower;
            if (entry.upper <= alpha) return entry.upper;
        }
        const double start_alpha = alpha;
        const auto preferred = entry.preferred;
        auto best_score = -infinity;
        auto best_index = preferred;
        for (std::size_t order = 0; order < entry.plans.size(); ++order) {
            if (search_.expired()) return 0;
            // Search the principal variation from the previous depth first.
            const auto index = order == 0 ? preferred : (order <= preferred ? order - 1 : order);
            const auto& plan = entry.plans[index];
            double score = plan.score;
            if (depth > 1 && !plan.position.outcome() && !mutual_fortress(plan.position)) {
                auto& reply = expand(plan.position, false);
                if (search_.cutoff) return 0;
                score = -value(reply, depth - 1, -beta, -alpha);
                if (search_.cutoff) return 0;
            } else if (depth == 1 && !plan.position.outcome() && (check_leaf_win_ || capture_quiescence_)) {
                if (check_leaf_win_ && detail::count(plan.position.live_cells(3 - plan.position.turn())) <= 3 &&
                    !mutual_fortress(plan.position)) {
                    Plan forced_win;
                    if (winning_turn(search_, Plan{plan.position}, plan.position.turn(), forced_win)) {
                        score = -forced_win.score;
                    }
                }
                // This check can only lower the leaf score. A move already
                // below alpha can safely keep its static value as an upper bound.
                if (capture_quiescence_ && score == plan.score && score > alpha && !search_.cutoff) {
                    score = capture_leaf_value(plan);
                }
                if (search_.cutoff) return 0;
            }
            if (score > best_score) {
                best_score = score;
                best_index = index;
            }
            alpha = std::max(alpha, score);
            if (alpha >= beta) break;
        }
        entry.preferred = best_index;
        if (cache_bounds_) {
            if (entry.bound_depth != depth) {
                entry.bound_depth = depth;
                entry.lower = -infinity;
                entry.upper = infinity;
            }
            if (best_score > start_alpha) entry.lower = std::max(entry.lower, best_score);
            if (best_score < beta) entry.upper = std::min(entry.upper, best_score);
        }
        return best_score;
    }

private:
    double capture_leaf_value(const Plan& plan) {
        const auto& position = plan.position;
        const auto minimum = capture_quiescence_threshold(position);
        if (!minimum || mutual_fortress(position)) return plan.score;
        auto [known, inserted] = capture_leaf_values_.try_emplace(key(position), plan.score);
        if (!inserted) return known->second;

        CaptureQuiescence probe(search_, position.turn());
        const auto reply = probe.best_reply(position, minimum);
        if (reply.size && -reply.score < plan.score) {
            known->second = -reply.score;
            ++search_.tactical_replies;
        }
        return known->second;
    }

    Search& search_;
    unsigned width_;
    bool tactical_;
    bool check_leaf_win_;
    bool cache_bounds_;
    bool capture_quiescence_;
    bool widen_critical_replies_;
    ChainCutVerificationBudget* cut_verification_;
    int exact_capture_side_;
    std::unordered_map<Key, PositionEntry, KeyHash> entries_;
    std::unordered_map<Key, double, KeyHash> capture_leaf_values_;
};

} // namespace alpha_beta_detail

inline Decision choose_alpha_beta(const Game& position, std::chrono::steady_clock::time_point deadline,
                                  unsigned seed, unsigned max_depth = 4, unsigned width = 4) {
    using namespace search_detail;
    auto best = fallback(position);
    Search search{deadline, seed, static_cast<std::uint64_t>(best.size)};
    unsigned completed = 0;
    if (position.outcome() || !position.legal_count() || best.position.outcome() == position.turn()) {
        return {best.actions, best.size, search.nodes, false, completed};
    }

    const bool fortress = mutual_fortress(position);
    if (position.steps() == 0 && (position.passed() || fortress)) {
        best = extend(Plan{position}, pass);
        ++search.nodes;
    }
    if (!fortress && max_depth && !search.expired()) {
        alpha_beta_detail::Tree tree(search, std::max(1u, width));
        auto& root = tree.expand(position, true);
        for (unsigned depth = 1; depth <= max_depth && !search.expired(); ++depth) {
            tree.value(root, depth, -infinity, infinity);
            if (search.expired()) break;
            best = root.plans[root.preferred];
            completed = depth;
            if (best.position.outcome() == position.turn()) break;
        }
    }
    return {best.actions, best.size, search.nodes, search.cutoff, completed};
}

} // namespace virus_war::pilot

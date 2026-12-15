#pragma once

#include <cmath>

#include "alpha_beta.hpp"
#include "adaptive_replies.hpp"
#include "mcts_actions.hpp"
#include "mcts_tactical.hpp"

namespace virus_war::pilot {
namespace mcts_detail {

using namespace search_detail;

inline constexpr unsigned max_nodes = 4096;
inline constexpr unsigned max_depth = 16;

inline double result_value(int outcome, int root_side) {
    return outcome == draw ? 0.0 : (outcome == root_side ? 1.0 : -1.0);
}

inline double side_sign(int side, int root_side) {
    return side == root_side ? 1.0 : -1.0;
}

inline double bounded_score(double score) {
    return score / (14.0 + std::abs(score));
}

inline std::vector<Plan> plans_for(Search& search, const Game& position, bool root) {
    auto plans = beam_turn(search, position, root ? 56 : 9, root ? 40 : 18).plans;
    if (plans.empty() || plans.front().position.outcome() == position.turn()) return plans;
    alpha_beta_detail::retain_pass_draw(search, position, plans);
    if (!root || search.cutoff) return plans;

    // Explore distinct regions early when their scores are close. Never give a
    // diversity bonus to a pass, whose empty area would otherwise look novel.
    std::vector<detail::Bits> areas;
    for (const auto& plan : plans) areas.push_back(hybrid_detail::reply_area(plan));
    const auto diversify = std::min<std::size_t>(12, plans.size());
    for (std::size_t rank = 1; rank < diversify; ++rank) {
        auto best = rank;
        auto best_score = -infinity;
        for (std::size_t index = rank; index < plans.size(); ++index) {
            int distance = 12;
            for (std::size_t chosen = 0; chosen < rank; ++chosen) {
                const auto here = areas[index];
                const auto other = areas[chosen];
                distance = std::min(distance, detail::count((here & ~other) | (other & ~here)));
            }
            const double score = plans[index].score + (areas[index] ? 0.28 * distance : 0.0);
            if (score > best_score) {
                best = index;
                best_score = score;
            }
        }
        std::swap(plans[rank], plans[best]);
        std::swap(areas[rank], areas[best]);
    }
    return plans;
}

struct Node {
    int side;
    double prior;
    double minimax;
    double total = 0.0;
    unsigned visits = 0;
    int proof = 0;
    bool generated = false;
    std::vector<Plan> plans;
    std::vector<unsigned> children;

    double mean() const { return visits ? total / visits : prior; }
};

inline int forced_result(Search& search, const Game& position) {
    if (position.outcome()) return position.outcome();
    if (mutual_fortress(position)) return draw;
    if (position.passed() && !position.legal_count()) return draw;
    Plan win;
    return winning_turn(search, Plan{position}, position.turn(), win) ? position.turn() : 0;
}

inline double estimate(const Node& node, bool minimax) {
    return minimax ? 0.62 * node.mean() + 0.38 * node.minimax : node.mean();
}

inline unsigned select_child(const Node& parent, const std::vector<Node>& tree, int root_side, bool minimax) {
    double best = -infinity;
    unsigned selected = max_nodes;
    const auto sign = side_sign(parent.side, root_side);
    const double exploration = 0.67 * std::sqrt(std::log(1.0 + parent.visits));
    for (const auto index : parent.children) {
        const auto& child = tree[index];
        if (child.proof) continue;
        const double value = sign * estimate(child, minimax) + exploration / std::sqrt(1.0 + child.visits)
            + 0.21 * sign * child.prior / (1.0 + 0.35 * child.visits);
        if (value > best) {
            best = value;
            selected = index;
        }
    }
    return selected;
}

inline void update(Node& node, const std::vector<Node>& tree, double value, int root_side) {
    const auto sign = side_sign(node.side, root_side);
    double best = -infinity;
    for (const auto index : node.children) {
        const auto& child = tree[index];
        if (child.proof == node.side) node.proof = node.side;
        best = std::max(best, sign * child.minimax);
    }
    if (node.proof) {
        node.minimax = result_value(node.proof, root_side);
        value = node.minimax;
    } else if (!node.children.empty()) {
        // Preserve an estimate for moves that have yet to enter the tree.
        if (node.children.size() < node.plans.size()) best = std::max(best, sign * node.prior);
        node.minimax = sign * best;
    }
    ++node.visits;
    node.total += value;
}

inline bool sample(Search& search, std::vector<Node>& tree, const Game& root,
                   bool minimax, unsigned& visited_depth) {
    const auto root_side = root.turn();
    std::array<unsigned, max_depth + 1> path{};
    auto position = root;
    unsigned depth = 0;
    double value = 0;
    while (depth < max_depth && !search.expired()) {
        const auto index = path[depth];
        auto& node = tree[index];
        if (node.proof) {
            value = result_value(node.proof, root_side);
            break;
        }
        if (!node.generated) {
            node.plans = plans_for(search, position, false);
            node.generated = true;
            if (search.cutoff) return false;
        }

        const auto allowed = 2 + static_cast<unsigned>(1.35 * std::sqrt(node.visits));
        unsigned selected = max_nodes;
        if (node.children.size() < node.plans.size() && node.children.size() < allowed) {
            selected = static_cast<unsigned>(tree.size());
        } else {
            selected = select_child(node, tree, root_side, minimax);
            if (selected == max_nodes && node.children.size() < node.plans.size()) {
                selected = static_cast<unsigned>(tree.size());
            }
        }
        if (selected == max_nodes) {
            value = node.minimax;
            break;
        }
        if (selected == tree.size()) {
            const auto& plan = node.plans[node.children.size()];
            const auto prior = side_sign(node.side, root_side) * bounded_score(plan.score);
            const auto proof = forced_result(search, plan.position);
            if (search.cutoff) return false;
            value = proof ? result_value(proof, root_side) : prior;
            auto& child = tree.emplace_back(plan.position.turn(), prior, value);
            child.proof = proof;
            node.children.push_back(selected);
            path[++depth] = selected;
            break;
        }

        // Children are admitted in the same order as their beam plans.
        const auto child = std::find(node.children.begin(), node.children.end(), selected);
        position = node.plans[child - node.children.begin()].position;
        path[++depth] = selected;
        value = tree[selected].minimax;
    }
    if (search.cutoff) return false;
    visited_depth = std::max(visited_depth, depth);
    for (int index = static_cast<int>(depth); index >= 0; --index) {
        auto& node = tree[path[index]];
        update(node, tree, value, root_side);
        if (node.proof) value = result_value(node.proof, root_side);
    }
    return true;
}

inline const Plan& choose_plan(const Node& root, const std::vector<Node>& tree,
                              const Plan& fallback, bool minimax) {
    const auto draw_plan = std::ranges::find_if(root.plans, [](const Plan& plan) {
        return plan.position.outcome() == draw || mutual_fortress(plan.position);
    });
    const Plan* result = &fallback;
    unsigned visits = 0;
    double score = draw_plan == root.plans.end() ? -infinity : 0.0;
    if (draw_plan != root.plans.end()) result = &*draw_plan;
    for (std::size_t index = 0; index < root.children.size(); ++index) {
        const auto& child = tree[root.children[index]];
        if (child.proof == root.side) return root.plans[index];
        if (child.proof && child.proof != draw) continue;
        const double value = child.proof == draw ? 0.0 : estimate(child, minimax);
        if (draw_plan != root.plans.end() && value <= 0.0) continue;
        if (child.visits > visits || (child.visits == visits && value > score)) {
            result = &root.plans[index];
            visits = child.visits;
            score = value;
        }
    }
    return *result;
}

} // namespace mcts_detail

inline Decision choose_mcts(const Game& position, std::chrono::steady_clock::time_point deadline,
                            unsigned seed, unsigned mode = 0) {
    if (mode == 2) return mcts_action_detail::choose(position, deadline, seed);
    if (mode == 3) return mcts_tactical_detail::choose(position, deadline, seed);
    using namespace mcts_detail;
    auto best = fallback(position);
    Search search{deadline, seed, static_cast<std::uint64_t>(best.size)};
    search.weights.cut_penalty = 0.65;
    const auto side = position.turn();
    if (position.outcome() || !position.legal_count() || best.position.outcome() == side) {
        return {best.actions, best.size, search.nodes, false, 0};
    }
    const bool fortress = mutual_fortress(position);
    if (position.steps() == 0 && (position.passed() || fortress)) {
        best = extend(Plan{position}, pass);
        ++search.nodes;
        best.score = 0;
    }
    if (fortress) return {best.actions, best.size, search.nodes, false, 0};

    auto plans = plans_for(search, position, true);
    if (plans.empty()) return {best.actions, best.size, search.nodes, search.cutoff, 0};
    if (plans.front().position.outcome() == side) {
        return {plans.front().actions, plans.front().size, search.nodes, false, 1};
    }
    if (plans.front().score >= best.score) best = plans.front();
    if (search.cutoff) return {best.actions, best.size, search.nodes, true, 1};

    std::vector<Node> tree;
    tree.reserve(max_nodes);
    auto& root = tree.emplace_back(side, bounded_score(best.score), bounded_score(best.score));
    root.plans = std::move(plans);
    root.generated = true;
    unsigned depth = 1;
    const bool minimax = mode == 1;
    for (unsigned iteration = 0;
         iteration < 4 * max_nodes && tree.size() < max_nodes && !root.proof && !search.expired();
         ++iteration) {
        if (!sample(search, tree, position, minimax, depth)) break;
    }
    best = choose_plan(root, tree, best, minimax);
    return {best.actions, best.size, search.nodes, search.cutoff, depth};
}

} // namespace virus_war::pilot

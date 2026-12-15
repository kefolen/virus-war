#pragma once

#include <cmath>

#include "hybrid_search.hpp"

namespace virus_war::pilot::mcts_tactical_detail {

using namespace search_detail;

inline constexpr unsigned node_limit = 4096;
inline constexpr unsigned depth_limit = 15;

inline double sign(int side, int root_side) {
    return side == root_side ? 1.0 : -1.0;
}

inline double exact_value(int outcome, int root_side) {
    return outcome == draw ? 0.0 : sign(outcome, root_side);
}

inline double normalize(double score) {
    return score / (14.0 + std::abs(score));
}

struct Node {
    int side;
    int proof = 0;
    bool draw_available = false;
    double prior = 0.0;
    double minimax = 0.0;
    double total = 0.0;
    unsigned visits = 0;
    unsigned admitted = 0;
    std::vector<Plan> plans;
    std::vector<unsigned> children;

    double value(int root_side) const {
        if (proof) return exact_value(proof, root_side);
        const double average = (total + 2.0 * prior) / (visits + 2.0);
        return 0.72 * minimax + 0.28 * average;
    }
};

inline void prepare_node(Search& search, const Game& position, Node& node, int root_side) {
    node.proof = position.outcome();
    if (!node.proof && mutual_fortress(position)) node.proof = draw;
    if (node.proof) return;

    node.plans = beam_turn(search, position, 11, 14).plans;
    if (search.cutoff || node.plans.empty()) return;
    if (node.plans.front().position.outcome() == node.side) {
        node.proof = node.side;
        return;
    }
    Plan cut;
    if (hybrid_detail::find_chain_cut_reply(search, position, 96, cut)) {
        const auto identity = key(cut.position);
        search.score(cut, node.side, identity);
        const auto existing = std::ranges::find_if(node.plans, [&](const auto& plan) {
            return key(plan.position) == identity;
        });
        const auto found_index = existing - node.plans.begin();
        if (existing == node.plans.end()) {
            node.plans.push_back(cut);
            ++search.tactical_replies;
        }
        const auto found = node.plans.begin() + found_index;
        // Give a verified cut a place among the first few explored replies.
        const auto first = node.plans.begin() + std::min<std::size_t>(2, node.plans.size() - 1);
        if (found > first) std::rotate(first, found, found + 1);
    }
    alpha_beta_detail::retain_pass_draw(search, position, node.plans);
    node.draw_available = position.passed();
    const auto best = std::ranges::max_element(node.plans, {}, &Plan::score)->score;
    node.prior = sign(node.side, root_side) * normalize(best);
    node.minimax = node.prior;
}

inline unsigned next_plan(const Node& node, const std::vector<Node>& tree, int root_side) {
    const auto allowed = 3 + static_cast<unsigned>(1.35 * std::sqrt(node.visits));
    if (node.admitted < node.plans.size() && node.admitted < allowed) return node.admitted;
    const auto direction = sign(node.side, root_side);
    const auto exploration = 0.47 * std::sqrt(std::log(node.visits + 1.0));
    unsigned selected = node_limit;
    double best = -infinity;
    for (unsigned index = 0; index < node.admitted; ++index) {
        const auto& child = tree[node.children[index]];
        if (child.proof) continue;
        const auto score = direction * child.value(root_side) + exploration / std::sqrt(child.visits + 1.0)
            + 0.25 * direction * child.prior / (1.0 + 0.4 * child.visits);
        if (score > best) {
            best = score;
            selected = index;
        }
    }
    if (selected == node_limit && node.admitted < node.plans.size()) return node.admitted;
    return selected;
}

inline void update_node(Node& node, const std::vector<Node>& tree, double& sample, int root_side) {
    if (!node.proof && node.admitted) {
        const auto direction = sign(node.side, root_side);
        double best = node.draw_available ? 0.0 : -infinity;
        for (unsigned index = 0; index < node.admitted; ++index) {
            const auto& child = tree[node.children[index]];
            if (child.proof == node.side) node.proof = child.proof;
            const auto child_value = child.proof ? exact_value(child.proof, root_side) : child.minimax;
            best = std::max(best, direction * child_value);
        }
        node.minimax = direction * best;
    }
    if (node.proof) sample = exact_value(node.proof, root_side);
    ++node.visits;
    node.total += sample;
}

inline bool simulate(Search& search, std::vector<Node>& tree, unsigned& deepest) {
    std::array<unsigned, depth_limit + 1> path{};
    const auto root_side = tree.front().side;
    unsigned depth = 0;
    while (depth < depth_limit && !search.expired()) {
        auto& node = tree[path[depth]];
        if (node.proof) break;
        const auto index = next_plan(node, tree, root_side);
        if (index == node_limit) break;
        const bool fresh = index == node.admitted;
        if (fresh) {
            if (index == node.children.size()) {
                const auto& after = node.plans[index].position;
                Node child{after.turn()};
                prepare_node(search, after, child, root_side);
                if (search.expired()) return false;
                node.children.push_back(static_cast<unsigned>(tree.size()));
                tree.push_back(std::move(child));
            }
            ++node.admitted;
        }
        path[++depth] = node.children[index];
        if (fresh) break;
    }
    if (search.cutoff) return false;
    const auto& leaf = tree[path[depth]];
    deepest = std::max(deepest, depth + (leaf.plans.empty() ? 0 : 1));
    auto sample = leaf.value(root_side);
    for (int index = static_cast<int>(depth); index >= 0; --index) {
        update_node(tree[path[index]], tree, sample, root_side);
    }
    return true;
}

inline void warm_priors(Search& search, const std::vector<Node>& tree, const Game& position,
                        std::vector<double>& priors, Clock::time_point warm_deadline) {
    const auto count = std::min<std::size_t>(4, priors.size());
    if (!count || Clock::now() >= warm_deadline) return;
    auto probe = search;
    probe.deadline = warm_deadline;
    alpha_beta_detail::Tree tree_probe(probe, 4);
    std::array<double, 4> warmed{};
    for (std::size_t index = 0; index < count && !probe.expired(); ++index) {
        const auto& child = tree[tree.front().children[index]];
        if (child.proof || child.plans.empty()) {
            warmed[index] = child.value(position.turn());
        } else {
            alpha_beta_detail::PositionEntry replies{child.plans};
            warmed[index] = normalize(-tree_probe.value(replies, 3, -infinity, infinity));
        }
    }
    search.nodes = probe.nodes;
    if (!probe.expired()) std::copy_n(warmed.begin(), count, priors.begin());
}

inline Decision choose(const Game& position, Clock::time_point deadline, unsigned seed) {
    const auto begin = Clock::now();
    const auto side = position.turn();
    auto best = fallback(position);
    Search search{deadline, seed, static_cast<std::uint64_t>(best.size)};
    search.weights.cut_penalty = 0.65;
    if (position.outcome() || !position.legal_count() || best.position.outcome() == side) {
        return {best.actions, best.size, search.nodes, false, 0};
    }
    const bool fortress = mutual_fortress(position);
    if (!position.steps() && (position.passed() || fortress)) {
        best = extend(Plan{position}, pass);
        ++search.nodes;
        best.score = 0.0;
    }
    if (fortress) return {best.actions, best.size, search.nodes, false, 0};

    Plan win;
    if (winning_turn(search, Plan{position}, side, win)) {
        return {win.actions, win.size, search.nodes, false, 1};
    }
    Plan root_cut;
    const bool found_cut = hybrid_detail::find_chain_cut_reply(search, position, 160, root_cut);
    if (found_cut) search.score(root_cut, side, key(root_cut.position));
    search.adaptive_replies = true;
    const auto tactical_turns = found_cut ? std::span<const Plan>(&root_cut, 1) : std::span<const Plan>{};
    auto ranked = hybrid_detail::rank_turns(search, position, best, position.passed(),
                                          {72, 24, 24, 11}, tactical_turns);
    if (ranked.empty()) return {best.actions, best.size, search.nodes, search.cutoff, 0};
    if (ranked.front().turn.position.outcome() == side) {
        best = ranked.front().turn;
        return {best.actions, best.size, search.nodes, false, 1};
    }

    std::vector<Node> tree;
    tree.reserve(node_limit);
    auto& root = tree.emplace_back(side);
    root.draw_available = position.passed();
    std::vector<double> priors;
    for (auto& candidate : ranked) {
        const auto& after = candidate.turn.position;
        auto& child = tree.emplace_back(after.turn());
        child.proof = after.outcome();
        if (!child.proof && mutual_fortress(after)) child.proof = draw;
        if (!child.proof && !candidate.replies.plans.empty() && candidate.replies.plans.front().position.outcome() == child.side) {
            child.proof = child.side;
        }
        child.draw_available = after.passed();
        child.plans = std::move(candidate.replies.plans);
        child.prior = normalize(candidate.shallow_score);
        child.minimax = child.prior;
        root.plans.push_back(candidate.turn);
        root.children.push_back(static_cast<unsigned>(tree.size() - 1));
        priors.push_back(child.value(side));
    }

    warm_priors(search, tree, position, priors, std::min(begin + (deadline - begin) / 4, begin + std::chrono::milliseconds(85)));
    if (!root.draw_available || priors.front() > 0.0) best = root.plans.front();
    double best_value = root.draw_available ? 0.0 : priors.front();
    for (std::size_t index = 0; index < priors.size(); ++index) {
        auto& child = tree[root.children[index]];
        child.prior = priors[index];
        child.minimax = priors[index];
        if (priors[index] > best_value) {
            best = root.plans[index];
            best_value = priors[index];
        }
    }

    const auto draw_plan = std::ranges::find_if(root.plans, [](const auto& plan) {
        return plan.position.outcome() == draw || mutual_fortress(plan.position);
    });
    unsigned deepest = 2;
    for (unsigned iteration = 0; iteration < 4 * node_limit && tree.size() < node_limit &&
         !root.proof && !search.expired(); ++iteration) {
        if (!simulate(search, tree, deepest)) break;
    }
    best_value = -infinity;
    if (root.admitted && draw_plan != root.plans.end()) {
        best = *draw_plan;
        best_value = 0.0;
    }
    for (std::size_t index = 0; index < root.admitted; ++index) {
        const auto& child = tree[root.children[index]];
        const auto score = child.value(side) - (child.proof ? 0.0 : 0.05 / std::sqrt(child.visits + 1.0));
        if (score > best_value) {
            best_value = score;
            best = root.plans[index];
        }
    }
    return {best.actions, best.size, search.nodes, search.cutoff, deepest, false,
            search.tactical_replies, search.diverse_replies};
}

} // namespace virus_war::pilot::mcts_tactical_detail

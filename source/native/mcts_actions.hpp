#pragma once

#include <cmath>
#include <span>

#include "reply_search.hpp"

namespace virus_war::pilot::mcts_action_detail {

using namespace search_detail;

inline constexpr unsigned node_limit = 262144;
inline constexpr unsigned action_limit = 45;

inline double perspective(int side, int root_side) {
    return side == root_side ? 1.0 : -1.0;
}

inline double result_value(int outcome, int root_side) {
    return outcome == draw ? 0.0 : perspective(outcome, root_side);
}

struct Edge {
    int action;
    float prior;
    std::uint32_t tie;
    unsigned child = node_limit;
};

struct Node {
    int side;
    float prior = 0.0f;
    unsigned visits = 0;
    double total = 0.0;
    int proof = 0;
    unsigned first_edge = 0;
    unsigned edge_count = 0;
    unsigned admitted = 0;

    double value(int root_side) const {
        if (proof) return result_value(proof, root_side);
        return visits ? total / visits : prior;
    }
};

inline void rank_actions(Search& search, Node& node, const Game& position, std::vector<Edge>& edges) {
    const auto side = position.turn();
    const int first = position.steps() == 0 ? -1 : 0;
    const int actions = position.legal_count();
    const auto seed = KeyHash{}(key(position)) ^ search.seed;
    node.first_edge = static_cast<unsigned>(edges.size());
    for (int rank = first; rank < actions; ++rank) {
        if (!search.visit()) return;
        const auto action = rank < 0 ? pass : position.action_at(rank);
        auto after = position;
        after.play(action);
        const auto score = tuning::detail_eval::evaluate(after, side, search.weights);
        const auto prior = static_cast<float>(score / (14.0 + std::abs(score)));
        const auto tie = static_cast<std::uint32_t>(mix(seed + static_cast<unsigned>(action + 1)));
        edges.push_back({action, prior, tie});
    }
    node.edge_count = static_cast<unsigned>(edges.size()) - node.first_edge;
    std::ranges::sort(std::span(edges).subspan(node.first_edge), [](const Edge& left, const Edge& right) {
        if (left.prior != right.prior) return left.prior > right.prior;
        return left.tie > right.tie;
    });
}

inline int forced_result(Search& search, const Game& position) {
    if (position.outcome()) return position.outcome();
    if (position.steps()) return 0;
    if (mutual_fortress(position) || (position.passed() && !position.legal_count())) return draw;
    Plan win;
    return winning_turn(search, Plan{position}, position.turn(), win) ? position.turn() : 0;
}

inline unsigned select_edge(const Node& node, const std::vector<Node>& tree, std::span<const Edge> edges, int root_side) {
    const auto allowed = 2 + static_cast<unsigned>(1.45 * std::sqrt(node.visits));
    if (node.admitted < node.edge_count && node.admitted < allowed) return node.admitted;
    const auto sign = perspective(node.side, root_side);
    const auto exploration = 0.68 * std::sqrt(std::log(1.0 + node.visits));
    double best = -infinity;
    unsigned selected = node_limit;
    for (unsigned index = 0; index < node.admitted; ++index) {
        const auto& edge = edges[index];
        const auto& child = tree[edge.child];
        if (child.proof) continue;
        const auto value = sign * child.value(root_side) + exploration / std::sqrt(1.0 + child.visits)
            + 0.25 * edge.prior / (1.0 + 0.35 * child.visits);
        if (value > best) {
            best = value;
            selected = index;
        }
    }
    if (selected == node_limit && node.admitted < node.edge_count) return node.admitted;
    return selected;
}

inline void backup(Node& node, const std::vector<Node>& tree, std::span<const Edge> edges, double& value, int root_side) {
    if (!node.proof) {
        const auto side = node.side;
        auto best_outcome = 3 - side;
        auto unsolved = node.edge_count - node.admitted;
        for (unsigned index = 0; index < node.admitted; ++index) {
            const auto proof = tree[edges[index].child].proof;
            if (proof == side) {
                node.proof = proof;
                break;
            }
            if (proof == draw) best_outcome = draw;
            if (!proof) ++unsolved;
        }
        if (!node.proof && node.edge_count && !unsolved) node.proof = best_outcome;
    }
    if (node.proof) value = result_value(node.proof, root_side);
    ++node.visits;
    node.total += value;
}

inline bool sample(Search& search, std::vector<Node>& tree, std::vector<Edge>& edges, const Game& root, unsigned& max_turns) {
    std::array<unsigned, action_limit + 3> path{};
    auto position = root;
    const auto root_side = root.turn();
    unsigned depth = 0;
    unsigned turns = 0;
    double value = 0.0;
    while (!search.expired()) {
        auto& node = tree[path[depth]];
        value = node.value(root_side);
        if (node.proof || (depth >= action_limit && !position.steps())) break;
        if (!node.edge_count) {
            rank_actions(search, node, position, edges);
            if (search.cutoff) return false;
        }
        auto choices = std::span(edges).subspan(node.first_edge, node.edge_count);
        const auto selected = select_edge(node, tree, choices, root_side);
        if (selected == node_limit) break;
        auto& edge = choices[selected];
        const bool fresh = edge.child == node_limit;
        position.play(edge.action);
        if (fresh) {
            if (tree.size() == node_limit) return false;
            const auto proof = forced_result(search, position);
            if (search.cutoff) return false;
            const auto prior = static_cast<float>(perspective(node.side, root_side) * edge.prior);
            edge.child = static_cast<unsigned>(tree.size());
            ++node.admitted;
            tree.emplace_back(position.turn(), prior).proof = proof;
        }
        path[++depth] = edge.child;
        const auto& child = tree[edge.child];
        const bool handoff = complete(position, node.side);
        turns += handoff;
        if (fresh && handoff) {
            value = child.value(root_side);
            break;
        }
        // A new partial turn continues through its strongest legal actions.
        // This leaves the next sample free to try alternatives at each step.
    }
    if (search.cutoff) return false;
    max_turns = std::max(max_turns, turns);
    for (int index = static_cast<int>(depth); index >= 0; --index) {
        auto& node = tree[path[index]];
        backup(node, tree, std::span(edges).subspan(node.first_edge, node.edge_count), value, root_side);
    }
    return true;
}

inline const Edge* preferred(const Node& node, const std::vector<Node>& tree, std::span<const Edge> edges, int side) {
    const Edge* best = nullptr;
    auto best_visits = 0u;
    auto best_value = -infinity;
    for (unsigned index = 0; index < node.admitted; ++index) {
        const auto& edge = edges[index];
        const auto& child = tree[edge.child];
        if (child.proof == side) return &edge;
        if (child.proof == draw) best_value = std::max(best_value, 0.0);
    }
    const bool can_draw = best_value == 0.0;
    for (unsigned index = 0; index < node.admitted; ++index) {
        const auto& edge = edges[index];
        const auto& child = tree[edge.child];
        if (!child.visits) continue;
        const auto value = child.value(side);
        if (can_draw && value <= 0.0 && child.proof != draw) continue;
        if ((child.proof == 3 - side) && best_value > -1.0) continue;
        if (!best || (best_value == -1.0 && value > best_value) ||
            (child.visits > best_visits || (child.visits == best_visits && value > best_value))) {
            best = &edge;
            best_visits = child.visits;
            best_value = value;
        }
    }
    return best;
}

inline Plan full_turn(const std::vector<Node>& tree, std::span<const Edge> edges, const Game& position,
                      const Plan& backup_plan) {
    const auto side = position.turn();
    const auto* node = &tree.front();
    Plan result{position};
    while (!complete(result.position, side)) {
        const auto* edge = node ? preferred(*node, tree, edges.subspan(node->first_edge, node->edge_count), side) : nullptr;
        if (!edge && result.size == 0) return backup_plan;
        if (edge && result.size == 0 && backup_plan.actions[0] == pass &&
            backup_plan.position.outcome() == draw && tree[edge->child].value(side) <= 0.0) return backup_plan;
        const int action = edge ? edge->action : (result.position.legal_count() ? result.position.action_at(0) : pass);
        result = extend(result, action);
        node = edge ? &tree[edge->child] : nullptr;
    }
    return result;
}

inline Decision choose(const Game& position, Clock::time_point deadline, unsigned seed) {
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
    }
    if (fortress) return {best.actions, best.size, search.nodes, false, 0};
    Plan win;
    if (winning_turn(search, Plan{position}, side, win)) {
        return {win.actions, win.size, search.nodes, false, 1};
    }
    if (search.expired()) return {best.actions, best.size, search.nodes, true, 0};

    std::vector<Node> tree;
    tree.reserve(node_limit);
    tree.emplace_back(side);
    std::vector<Edge> edges;
    edges.reserve(48000);
    unsigned turns = 0;
    for (unsigned iteration = 0; iteration < 3 * node_limit && tree.size() < node_limit &&
         !tree.front().proof && !search.expired(); ++iteration) {
        if (!sample(search, tree, edges, position, turns)) break;
    }
    best = full_turn(tree, edges, position, best);
    return {best.actions, best.size, search.nodes, search.cutoff, turns};
}

} // namespace virus_war::pilot::mcts_action_detail

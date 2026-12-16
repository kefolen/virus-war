#pragma once

#include <cassert>
#include <cstddef>
#include <cmath>
#include <deque>
#include <limits>
#include <optional>
#include <stdexcept>

#include "alpha_beta.hpp"
#include "graph_strategy.hpp"
#include "packed_turn.hpp"

namespace virus_war::pilot::full_turn_mcts {

using search_detail::Clock;

namespace leaf_detail {

using namespace search_detail;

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
    std::vector<Plan> plans;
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

} // namespace leaf_detail

struct Metrics {
    std::uint64_t simulations = 0;
    std::uint64_t expansions = 0;
    std::uint64_t cross_parent_hits = 0;
    std::uint64_t root_visits_before = 0;
    std::uint64_t root_children_before = 0;
    bool reused_root = false;
    std::uint64_t coverage_candidates = 0;
    std::uint64_t coverage_visits = 0;
    std::uint64_t prefix_matches = 0;
};

class Session {
    using Key = search_detail::Key;
    using KeyHash = search_detail::KeyHash;
    using PositionSet = std::unordered_set<Key, KeyHash>;
    using Plan = search_detail::Plan;
    using Search = search_detail::Search;
    using NodeId = std::size_t;

    static constexpr unsigned depth_limit = leaf_detail::depth_limit;
    static constexpr auto missing = std::numeric_limits<NodeId>::max();
    static constexpr unsigned coverage_width = 384;
    static constexpr unsigned coverage_bucket_width = 24;
    static constexpr unsigned coverage_prefix_width = 12;
    static constexpr unsigned coverage_generation_limit = 32'768;

    struct Edge {
        NodeId child = missing;
        PackedTurn turn;
    };

    struct ActionStats {
        std::uint64_t visits = 0;
        double total = 0.0;
        double score = -search_detail::infinity;
        int outcome = 0;
    };

    // All numeric values use X's perspective, including across re-roots.
    struct Node {
        Game position;
        NodeId first_parent = missing;
        unsigned admitted = 0;
        int proof = 0;
        bool draw_available = false;
        bool coverage_ready = false;
        std::uint64_t visits = 0;
        double prior = 0.0;
        double minimax = 0.0;
        double total = 0.0;
        std::vector<Edge> edges;
        std::vector<ActionStats> actions;

        double value() const {
            if (proof) return leaf_detail::exact_value(proof, 1);
            return 0.72 * minimax + 0.28 * (total + 2.0 * prior) / (visits + 2.0);
        }
    };

public:
    explicit Session(bool merge_positions, bool strategic = false)
        : merge_positions_(merge_positions), strategic_(strategic) {}

    void reset() {
        clear_nodes();
        seed_.reset();
    }

    [[nodiscard]] std::size_t stored_nodes() const { return nodes_.size(); }

    // Call once a complete turn has been accepted by the game.
    std::size_t commit(const Game& position) {
        const auto previous_size = nodes_.size();
        if (position.outcome()) {
            reset();
            return previous_size;
        }
        if (!merge_positions_ || position.steps()) return 0;

        std::vector<NodeId> remap(previous_size, missing);
        NodeId retained_count = 0;
        for (const auto& [key, id] : index_) {
            if (can_descend_from(position, key)) remap[id] = retained_count++;
        }
        if (retained_count == previous_size) return 0;

        std::deque<Node> retained_nodes(retained_count);
        decltype(index_) retained_index;
        retained_index.reserve(retained_count);
        for (const auto& [key, id] : index_) {
            if (remap[id] != missing) retained_index.emplace(key, remap[id]);
        }

        for (NodeId old_id = 0; old_id < previous_size; ++old_id) {
            if (remap[old_id] == missing) continue;
            auto& node = retained_nodes[remap[old_id]];
            node = std::move(nodes_[old_id]);
            if (node.first_parent != missing) node.first_parent = remap[node.first_parent];
            // A legal descendant of a retained node satisfies the same cell constraints.
            for (auto& edge : node.edges) {
                if (edge.child == missing) continue;
                edge.child = remap[edge.child];
                assert(edge.child != missing);
            }
        }
        nodes_.swap(retained_nodes);
        index_.swap(retained_index);
        return previous_size - retained_count;
    }

    [[nodiscard]] Metrics inspect(const Game& position) const {
        Metrics metrics;
        const auto index = find(position);
        if (index != missing) {
            const auto& node = nodes_[index];
            metrics.reused_root = true;
            metrics.root_visits_before = node.visits;
            metrics.root_children_before = node.admitted;
        }
        return metrics;
    }

    Decision choose(const Game& position, Clock::time_point deadline, unsigned seed, Metrics& metrics) {
        return run(position, deadline, seed, metrics, false);
    }

    Decision ponder(const Game& position, Clock::time_point deadline, unsigned seed, Metrics& metrics) {
        return run(position, deadline, seed, metrics, true);
    }

    Decision ponder(const Game& full_turn_start, PackedTurn played_prefix, Clock::time_point deadline,
                    unsigned seed, Metrics& metrics) {
        if (!played_prefix.size()) return ponder(full_turn_start, deadline, seed, metrics);
        if (full_turn_start.steps() || played_prefix.size() > 2) {
            throw std::invalid_argument("Expected one or two actions from the start of a turn");
        }
        const auto partial = replay(full_turn_start, played_prefix);
        if (!partial || search_detail::complete(*partial, full_turn_start.turn())) {
            throw std::invalid_argument("Expected a legal prefix of an unfinished turn");
        }
        return run(*partial, deadline, seed, metrics, true, &full_turn_start, played_prefix);
    }

private:
    bool merge_positions_;
    bool strategic_;
    std::optional<unsigned> seed_;
    // Expanding an edge may append a child while holding references to its parent and edge.
    std::deque<Node> nodes_;
    std::unordered_map<Key, NodeId, KeyHash> index_;

    static bool can_descend_from(const Game& actual, const Key& candidate) {
        const auto board = [&](std::size_t offset) {
            // The last key word also contains turn, steps, outcome, and pass state.
            return detail::Bits{candidate.boards[offset], candidate.boards[offset + 1] & detail::full.high};
        };
        const auto live_x = board(0);
        const auto live_o = board(2);
        const auto captured_x = board(4);
        const auto captured_o = board(6);
        return !(actual.captured_cells(1) & ~captured_x) && !(actual.captured_cells(2) & ~captured_o) &&
               !(actual.live_cells(1) & ~(live_x | captured_o)) && !(actual.live_cells(2) & ~(live_o | captured_x));
    }

    Decision run(const Game& position, Clock::time_point deadline, unsigned seed, Metrics& metrics, bool pondering,
                 const Game* full_turn_start = nullptr, PackedTurn played_prefix = {}) {
        const auto begin = Clock::now();
        if (!merge_positions_) clear_nodes();
        metrics = inspect(position);
        // Preserve tie-breaking order when a retained position becomes the root.
        if (!seed_) seed_ = seed;

        auto best = search_detail::fallback(position);
        const auto side = position.turn();
        Search search{deadline, *seed_, static_cast<std::uint64_t>(best.size)};
        search.weights.cut_penalty = 0.65;
        search.weights.fortress_bound = true;
        if (position.outcome() || (!pondering && (!position.legal_count() || best.position.outcome() == side))) {
            return decision(pack(best), search, 0);
        }

        const bool fortress = mutual_fortress(position);
        if (!position.steps() && (position.passed() || fortress)) {
            best = search_detail::extend(Plan{position}, pass);
            ++search.nodes;
        }
        if (fortress && !pondering) return decision(pack(best), search, 0);

        auto root = find(position);
        if (root == missing) root = expand(position, missing, search, metrics);
        if (root == missing) return decision(pack(best), search, 0);

        unsigned deepest = 1;
        if (pondering && deadline > begin) {
            const auto share = (deadline - begin) / 5;
            std::optional<PositionSet> planned;
            if (full_turn_start) {
                add_prefix_matches(root, find(*full_turn_start), played_prefix, metrics, planned, begin + share);
            }
            prepare_coverage(root, position, search, metrics, std::move(planned), begin + share);
            seed_coverage(root, search, metrics, deepest, begin + 3 * share);
        }
        while (!nodes_[root].proof && !search.expired()) {
            if (!simulate(root, search, metrics, deepest)) break;
        }
        if (fortress) return decision(pack(best), search, 0);
        return decision(preferred(nodes_[root], best), search, deepest);
    }

    void clear_nodes() {
        index_.clear();
        nodes_.clear();
    }

    NodeId find(const Game& position) const {
        if (!merge_positions_) return missing;
        const auto entry = index_.find(search_detail::key(position));
        return entry == index_.end() ? missing : entry->second;
    }

    static double sign(int side) { return leaf_detail::sign(side, 1); }

    static PackedTurn pack(const Plan& plan) {
        return PackedTurn::pack(std::span<const int>(plan.actions).first(plan.size));
    }

    static std::optional<Game> replay(Game position, PackedTurn turn) {
        const int side = position.turn();
        for (unsigned index = 0; index < turn.size(); ++index) {
            if (position.turn() != side || !position.play(turn.action(index))) return std::nullopt;
        }
        return position;
    }

    static Decision decision(PackedTurn turn, const Search& search, unsigned depth) {
        std::array<int, 3> actions{pass, pass, pass};
        for (unsigned index = 0; index < turn.size(); ++index) actions[index] = turn.action(index);
        return {actions, static_cast<int>(turn.size()), search.nodes, search.cutoff, depth, false,
                search.tactical_replies, search.diverse_replies};
    }

    static void add_edge(Node& node, PackedTurn turn, double score, int outcome) {
        node.actions.push_back({.score = score, .outcome = outcome});
        try {
            node.edges.push_back({.turn = turn});
        } catch (...) {
            node.actions.pop_back();
            throw;
        }
    }

    static void adjust_leaf(leaf_detail::Node& prepared, Search& search) {
        auto weights = search.weights;
        weights.completed_turn_adjustment = graph_strategy::adjustment;
        const auto strongest = std::ranges::max_element(prepared.plans, {}, &Plan::score)->score;
        const auto threshold = strongest - 2 * graph_strategy::adjustment_bound;
        double best = -search_detail::infinity;
        for (auto& plan : prepared.plans) {
            if (search.expired()) return;
            // A correction bounded on both moves can only reverse a gap up to twice its bound.
            if (plan.score >= threshold) {
                plan.score = tuning::detail_eval::evaluate(plan.position, prepared.side, weights);
            }
            best = std::max(best, plan.score);
        }
        prepared.prior = sign(prepared.side) * leaf_detail::normalize(best);
        prepared.minimax = prepared.prior;
    }

    NodeId expand(const Game& position, NodeId parent, Search& search, Metrics& metrics) {
        if (search.expired()) return missing;
        // Use one candidate generator whether a position is the root or is
        // first reached from an edge. Interrupted beams never enter the cache.
        leaf_detail::Node prepared{position.turn()};
        leaf_detail::prepare_node(search, position, prepared, 1);
        if (strategic_ && !prepared.proof && !prepared.plans.empty()) adjust_leaf(prepared, search);
        if (search.expired()) return missing;

        const auto index = nodes_.size();
        auto& node = nodes_.emplace_back(position);
        node.first_parent = parent;
        node.proof = prepared.proof;
        node.draw_available = prepared.draw_available;
        node.prior = prepared.prior;
        node.minimax = prepared.minimax;
        node.edges.reserve(prepared.plans.size());
        node.actions.reserve(prepared.plans.size());
        for (const auto& plan : prepared.plans) add_edge(node, pack(plan), plan.score, plan.position.outcome());
        if (merge_positions_) index_.emplace(search_detail::key(position), index);
        ++metrics.expansions;
        return index;
    }

    Game after_edge(const Node& node, const Edge& edge) const {
        if (edge.child != missing) return nodes_[edge.child].position;
        return replay(node.position, edge.turn).value();
    }

    PositionSet planned_positions(const Node& node) const {
        PositionSet seen;
        seen.reserve(node.edges.size());
        for (const auto& edge : node.edges) seen.insert(search_detail::key(after_edge(node, edge)));
        return seen;
    }

    void add_prefix_matches(NodeId root, NodeId full_root, PackedTurn prefix, Metrics& metrics,
                            std::optional<PositionSet>& planned, Clock::time_point deadline) {
        if (full_root == missing || Clock::now() >= deadline) return;
        auto& partial = nodes_[root];
        const auto& full = nodes_[full_root];
        const auto played = prefix.size();
        const auto mask = played == 1 ? PackedTurn::first_mask : PackedTurn::second_mask;
        const auto prefix_bits = prefix.bits();
        for (std::size_t index = 0; index < full.edges.size(); ++index) {
            if ((index & 31) == 0 && Clock::now() >= deadline) break;
            const auto turn = full.edges[index].turn;
            if ((turn.bits() & mask) != prefix_bits) continue;
            const auto turn_size = turn.size();
            if (turn_size <= played) continue;
            ++metrics.prefix_matches;
            if (partial.edges.size() >= coverage_width) continue;

            const auto suffix = turn.suffix(turn_size - played);
            const auto after = replay(partial.position, suffix);
            if (!after || !search_detail::complete(*after, partial.position.turn())) continue;
            if (!planned) planned = planned_positions(partial);
            if (!planned->insert(search_detail::key(*after)).second) continue;
            add_edge(partial, suffix, full.actions[index].score, after->outcome());
            ++metrics.coverage_candidates;
        }
    }

    struct CoverageBucket {
        Plan first;
        std::vector<Plan> prefixes;
        std::vector<Plan> completions;
    };

    void prepare_coverage(NodeId root, const Game& position, Search& search, Metrics& metrics,
                          std::optional<PositionSet> planned, Clock::time_point deadline) {
        using namespace search_detail;
        auto& node = nodes_[root];
        if (node.coverage_ready || node.edges.size() >= coverage_width || Clock::now() >= deadline) return;

        auto generation = search;
        generation.deadline = std::min(search.deadline, deadline);
        const int side = position.turn();
        auto seen = planned ? std::move(*planned) : planned_positions(node);
        std::vector<CoverageBucket> buckets;
        buckets.reserve(position.legal_count() + !position.steps());
        auto visit = [&] {
            return !generation.cutoff && generation.nodes - search.nodes < coverage_generation_limit && generation.visit();
        };
        auto retain_complete = [&](CoverageBucket& bucket, Plan& plan) {
            // A forced win is useful to the regular search, but alternative
            // human moves still need coverage. Leave equivalent wins to it.
            if (position.steps() < 2 && plan.position.outcome() == side && node.proof == side) return;
            const auto identity = key(plan.position);
            if (!seen.insert(identity).second) return;
            generation.score(plan, side, identity);
            bool pruned = false;
            retain(bucket.completions, plan, coverage_bucket_width, pruned);
        };

        const int first_rank = position.steps() == 0 ? -1 : 0;
        for (int rank = first_rank; rank < position.legal_count() && visit(); ++rank) {
            const int action = rank < 0 ? pass : position.action_at(rank);
            auto& bucket = buckets.emplace_back();
            bucket.first = extend(Plan{position}, action);
            generation.score(bucket.first, side, key(bucket.first.position));
            if (complete(bucket.first.position, side)) retain_complete(bucket, bucket.first);
        }
        std::ranges::sort(buckets, [](const CoverageBucket& a, const CoverageBucket& b) {
            return better(a.first, b.first);
        });
        for (auto& bucket : buckets) {
            const auto& first = bucket.first;
            if (complete(first.position, side)) continue;
            for (int rank = 0; rank < first.position.legal_count() && visit(); ++rank) {
                auto plan = extend(first, first.position.action_at(rank));
                if (complete(plan.position, side)) {
                    retain_complete(bucket, plan);
                } else {
                    generation.score(plan, side, key(plan.position));
                    bool pruned = false;
                    retain(bucket.prefixes, plan, coverage_prefix_width, pruned);
                }
            }
            std::sort_heap(bucket.prefixes.begin(), bucket.prefixes.end(), better);
            if (generation.cutoff) break;
        }

        // Give every first action a chance before expanding another prefix
        // from the same bucket, including when the generation budget is small.
        for (unsigned index = 0; index < coverage_prefix_width && !generation.cutoff; ++index) {
            for (auto& bucket : buckets) {
                if (index >= bucket.prefixes.size()) continue;
                const auto& prefix = bucket.prefixes[index];
                for (int rank = 0; rank < prefix.position.legal_count() && visit(); ++rank) {
                    auto plan = extend(prefix, prefix.position.action_at(rank));
                    retain_complete(bucket, plan);
                }
                if (generation.cutoff) break;
            }
        }

        for (auto& bucket : buckets) std::sort_heap(bucket.completions.begin(), bucket.completions.end(), better);
        for (unsigned index = 0; index < coverage_bucket_width && node.edges.size() < coverage_width; ++index) {
            for (auto& bucket : buckets) {
                if (index >= bucket.completions.size()) continue;
                const auto& plan = bucket.completions[index];
                add_edge(node, pack(plan), plan.score, plan.position.outcome());
                ++metrics.coverage_candidates;
                if (node.edges.size() == coverage_width) break;
            }
        }
        search.nodes = generation.nodes;
        node.coverage_ready = !generation.cutoff || node.edges.size() == coverage_width;
    }

    void seed_coverage(NodeId root, Search& search, Metrics& metrics, unsigned& deepest,
                       Clock::time_point deadline) {
        const auto original_deadline = search.deadline;
        const bool original_cutoff = search.cutoff;
        search.deadline = std::min(original_deadline, deadline);
        auto& node = nodes_[root];
        while (node.admitted < node.edges.size() && !search.expired()) {
            const auto index = node.admitted;
            auto& edge = node.edges[index];
            if (connect(edge, root, search, metrics) == missing) break;
            ++node.admitted;
            auto& child = nodes_[edge.child];
            auto sample = child.value();
            backup(child, sample);
            auto& stats = node.actions[index];
            ++stats.visits;
            stats.total += sample;
            backup(node, sample);
            deepest = std::max(deepest, 1u + !child.edges.empty());
            ++metrics.coverage_visits;
            ++metrics.simulations;
        }
        search.deadline = original_deadline;
        search.cutoff = original_cutoff;
    }

    NodeId connect(Edge& edge, NodeId parent, Search& search, Metrics& metrics) {
        const auto position = after_edge(nodes_[parent], edge);
        const auto child = find(position);
        if (child == missing) {
            edge.child = expand(position, parent, search, metrics);
            return edge.child;
        }
        auto& node = nodes_[child];
        if (node.first_parent == missing) node.first_parent = parent;
        else if (node.first_parent != parent) ++metrics.cross_parent_hits;
        edge.child = child;
        return child;
    }

    static double value(const ActionStats& stats, const Node& child) {
        if (child.proof) return leaf_detail::exact_value(child.proof, 1);
        return 0.72 * child.minimax + 0.28 * (stats.total + 2.0 * child.prior) / (stats.visits + 2.0);
    }

    std::size_t select(const Node& node) const {
        const auto allowed = 3 + static_cast<unsigned>(1.35 * std::sqrt(node.visits));
        const bool has_more = node.admitted < node.edges.size();
        if (has_more && node.admitted < allowed) return node.admitted;

        const auto direction = sign(node.position.turn());
        const auto exploration = 0.47 * std::sqrt(std::log(node.visits + 1.0));
        auto selected = missing;
        auto best = -search_detail::infinity;
        for (unsigned index = 0; index < node.admitted; ++index) {
            const auto& edge = node.edges[index];
            const auto& child = nodes_[edge.child];
            if (child.proof) continue;
            const auto& stats = node.actions[index];
            const auto score = direction * value(stats, child) + exploration / std::sqrt(stats.visits + 1.0)
                + 0.25 * direction * child.prior / (1.0 + 0.4 * stats.visits);
            if (score > best) {
                best = score;
                selected = index;
            }
        }
        if (selected == missing && has_more) return node.admitted;
        return selected;
    }

    void backup(Node& node, double& sample) {
        if (!node.proof && node.admitted) {
            const auto side = node.position.turn();
            const auto direction = sign(side);
            auto best = node.draw_available ? 0.0 : -search_detail::infinity;
            for (unsigned index = 0; index < node.admitted; ++index) {
                const auto& child = nodes_[node.edges[index].child];
                if (child.proof == side) node.proof = side;
                const auto estimate = child.proof ? leaf_detail::exact_value(child.proof, 1) : child.minimax;
                best = std::max(best, direction * estimate);
            }
            node.minimax = direction * best;
        }
        if (node.proof) sample = leaf_detail::exact_value(node.proof, 1);
        ++node.visits;
        node.total += sample;
    }

    bool simulate(NodeId root, Search& search, Metrics& metrics, unsigned& deepest) {
        std::array<NodeId, depth_limit + 1> path{root};
        std::array<std::size_t, depth_limit> choices{};
        unsigned depth = 0;
        while (depth < depth_limit && !search.expired()) {
            auto& node = nodes_[path[depth]];
            if (node.proof) break;
            const auto index = select(node);
            if (index == missing) break;
            auto& edge = node.edges[index];
            const bool fresh = edge.child == missing;
            if (fresh) {
                if (connect(edge, path[depth], search, metrics) == missing) return false;
                ++node.admitted;
            }
            choices[depth] = index;
            path[++depth] = edge.child;
            if (fresh) break;
        }
        if (search.cutoff || !depth) return false;

        const auto& leaf = nodes_[path[depth]];
        deepest = std::max(deepest, depth + !leaf.edges.empty());
        auto sample = leaf.value();
        while (depth > 0) {
            backup(nodes_[path[depth]], sample);
            --depth;
            auto& stats = nodes_[path[depth]].actions[choices[depth]];
            ++stats.visits;
            stats.total += sample;
        }
        backup(nodes_[root], sample);
        ++metrics.simulations;
        return true;
    }

    PackedTurn preferred(const Node& root, const Plan& fallback) const {
        auto best = pack(fallback);
        auto best_value = fallback.position.outcome() == draw ? 0.0 : -search_detail::infinity;
        const auto side = root.position.turn();
        const auto direction = sign(side);
        for (std::size_t index = 0; index < root.edges.size(); ++index) {
            const auto& edge = root.edges[index];
            const auto proof = edge.child == missing ? root.actions[index].outcome : nodes_[edge.child].proof;
            if (proof == side) return edge.turn;
            if (proof == draw && best_value < 0.0) {
                best = edge.turn;
                best_value = 0.0;
            }
        }
        for (std::size_t index = 0; index < root.edges.size(); ++index) {
            const auto& edge = root.edges[index];
            const auto& stats = root.actions[index];
            if (!stats.visits && root.admitted) continue;
            auto score = leaf_detail::normalize(stats.score);
            if (edge.child != missing) {
                const auto& child = nodes_[edge.child];
                score = direction * value(stats, child);
                if (!child.proof) score -= 0.05 / std::sqrt(stats.visits + 1.0);
            }
            if (score > best_value) {
                best = edge.turn;
                best_value = score;
            }
        }
        return best;
    }
};

} // namespace virus_war::pilot::full_turn_mcts

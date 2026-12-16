#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "tuning_bot.hpp"

namespace virus_war::pilot {

struct Decision {
    std::array<int, 3> actions{pass, pass, pass};
    int size = 0;
    std::uint64_t nodes = 0;
    bool cutoff = false;
    unsigned depth = 0;
    bool changed_after_reply = false;
    unsigned tactical_replies = 0;
    unsigned diverse_replies = 0;
    bool endgame_attempted = false;
    bool endgame_proven = false;
    bool used_partial_root = false;
    bool used_wider_recheck = false;
    bool completed_chain_recheck = false;
    bool changed_after_chain_recheck = false;
    unsigned first_capture_check_depth = 0;
    unsigned exact_capture_nodes = 0;
    unsigned exact_capture_outcomes = 0;
    bool attempted_first_capture_check = false;
    bool changed_after_first_capture_check = false;
};

inline bool mutual_fortress(const Game& position) {
    using tuning::detail_eval::protected_mark;
    const auto x_walls = position.captured_cells(1);
    const auto o_walls = position.captured_cells(2);
    if (!x_walls || !o_walls) return false;
    const auto x_live = position.live_cells(1);
    const auto o_live = position.live_cells(2);
    return protected_mark(x_live, o_live, x_walls) && protected_mark(o_live, x_live, o_walls);
}

namespace search_detail {

using Clock = std::chrono::steady_clock;
inline constexpr double infinity = std::numeric_limits<double>::infinity();

struct Key {
    std::array<std::uint64_t, 8> boards;
    std::uint64_t hash;

    bool operator==(const Key& other) const {
        return hash == other.hash && boards == other.boards;
    }
};

inline Key key(const Game& position) {
    const auto x_live = position.live_cells(1);
    const auto o_live = position.live_cells(2);
    const auto x_captured = position.captured_cells(1);
    const auto o_captured = position.captured_cells(2);
    // Put the seven state bits in the unused tail of the last mask. A key
    // still fits in nine words, including the cached hash.
    static_assert(cell_count > 64 && cell_count + 7 <= 128);
    const auto state = std::uint64_t{position.position_state()} << (cell_count - 64);
    return {{x_live.low, x_live.high, o_live.low, o_live.high,
             x_captured.low, x_captured.high, o_captured.low, o_captured.high | state},
            position.position_hash()};
}

inline std::uint64_t mix(std::uint64_t value) {
    return detail::position_hash_mix(value);
}

struct KeyHash {
    std::uint64_t operator()(const Key& item) const {
        return item.hash;
    }
};

struct Plan {
    Game position;
    std::array<int, 3> actions{pass, pass, pass};
    int size = 0;
    double score = -infinity;
    std::uint64_t tie = 0;
};

inline bool better(const Plan& a, const Plan& b) {
    return a.score > b.score || (a.score == b.score && a.tie > b.tie);
}

struct Search {
    Clock::time_point deadline;
    unsigned seed;
    std::uint64_t nodes = 0;
    bool cutoff = false;
    tuning::Weights weights{};
    bool adaptive_replies = false;
    bool diversify_replies = true;
    unsigned tactical_replies = 0;
    unsigned diverse_replies = 0;
    unsigned exact_capture_nodes = 0;
    unsigned exact_capture_outcomes = 0;
    bool flat_seen = false;

    bool expired() {
        cutoff = cutoff || Clock::now() >= deadline;
        return cutoff;
    }

    bool visit() {
        ++nodes;
        return (nodes & 31) != 0 || !expired();
    }

    void score(Plan& plan, int side, std::uint64_t hash) const {
        plan.score = tuning::detail_eval::evaluate(plan.position, side, weights);
        plan.tie = mix(hash ^ seed);
    }

    void score(Plan& plan, int side, const Key& identity) const {
        score(plan, side, KeyHash{}(identity));
    }
};

inline bool complete(const Game& position, int side) {
    return position.outcome() || position.turn() != side;
}

inline Plan extend(const Plan& plan, int action) {
    Plan next = plan;
    next.position.play(action);
    next.actions[next.size++] = action;
    return next;
}

inline Plan fallback(const Game& position) {
    Plan plan{position};
    while (!complete(plan.position, position.turn())) {
        const int action = plan.position.legal_count() ? plan.position.action_at(0) : pass;
        plan = extend(plan, action);
    }
    return plan;
}

// Every remaining enemy mark has to be captured within this turn. With no
// spare action, a growth move cannot be part of a winning sequence.
inline bool winning_turn(Search& search, const Plan& prefix, int side, Plan& found) {
    const auto& position = prefix.position;
    const int enemies = detail::count(position.live_cells(3 - side));
    const int remaining = 3 - position.steps();
    if (enemies == 0 || enemies > remaining || search.expired()) return false;
    const bool captures_only = enemies == remaining;
    const int actions = captures_only ? position.capture_count() : position.legal_count();
    for (int index = 0; index < actions; ++index) {
        if (!search.visit()) return false;
        const int action = captures_only ? position.capture_at(index) : position.action_at(index);
        const auto next = extend(prefix, action);
        if (next.position.outcome() == side) {
            found = next;
            search.score(found, side, key(found.position));
            return true;
        }
        if (!complete(next.position, side) && winning_turn(search, next, side, found)) return true;
        if (search.cutoff) return false;
    }
    return false;
}

// A bounded heap retains the strongest positions, with the weakest at its root.
inline void retain(std::vector<Plan>& plans, const Plan& plan, unsigned limit, bool& pruned) {
    if (plans.size() == limit) {
        pruned = true;
        if (!better(plan, plans.front())) return;
        std::pop_heap(plans.begin(), plans.end(), better);
        plans.back() = plan;
    } else {
        plans.push_back(plan);
    }
    std::push_heap(plans.begin(), plans.end(), better);
}

struct TurnSearch {
    std::vector<Plan> plans;
    bool pruned = false;
    bool omitted = false;
    bool refuted = false;
};

class BeamSeen {
public:
    void prepare(const std::vector<Plan>&) { seen_.clear(); }

    bool score_new(Plan& plan, int side, const Search& search) {
        const auto identity = key(plan.position);
        if (!seen_.insert(identity).second) return false;
        search.score(plan, side, identity);
        return true;
    }

private:
    std::unordered_set<Key, KeyHash> seen_;
};

class FlatBeamSeen {
public:
    // Keep storage bounded and the load factor at most one half. Larger runs
    // still use the original membership set.
    static constexpr unsigned max_width = (1u << 15) / (cell_count + 1);

    void prepare(const std::vector<Plan>& prefixes) {
        std::size_t actions = 0;
        for (const auto& prefix : prefixes) {
            actions += static_cast<unsigned>(prefix.position.legal_count()) + (prefix.position.steps() == 0);
        }
        const auto slots = std::bit_ceil(std::max(std::size_t{2}, 2 * actions));
        mask_ = slots - 1;
        keys_.clear();
        if (slots > slots_.size()) {
            slots_.resize(slots);
            keys_.reserve(slots / 2);
        }
        if (++generation_ == 0) {
            std::ranges::fill(slots_, Slot{});
            generation_ = 1;
        }
    }

    bool insert(const Key& identity, std::uint64_t hash) {
        auto index = static_cast<std::size_t>(hash) & mask_;
        while (slots_[index].generation == generation_) {
            const auto& slot = slots_[index];
            if (slot.hash == hash && keys_[slot.key_index] == identity) return false;
            index = (index + 1) & mask_;
        }
        slots_[index] = {hash, generation_, static_cast<unsigned>(keys_.size())};
        keys_.push_back(identity);
        return true;
    }

    bool score_new(Plan& plan, int side, const Search& search) {
        const auto identity = key(plan.position);
        const auto hash = KeyHash{}(identity);
        if (!insert(identity, hash)) return false;
        search.score(plan, side, hash);
        return true;
    }

private:
    struct Slot {
        std::uint64_t hash = 0;
        unsigned generation = 0;
        unsigned key_index = 0;
    };
    std::vector<Slot> slots_;
    std::vector<Key> keys_;
    std::size_t mask_ = 0;
    unsigned generation_ = 0;
};

template<class Seen>
inline TurnSearch beam_layers(Search& search, const Game& position, unsigned width,
                              unsigned shortlist, double refute_at, Seen& seen) {
    const int side = position.turn();
    TurnSearch result;
    auto& finished = result.plans;
    finished.reserve(shortlist);
    std::vector<Plan> current{Plan{position}};
    std::vector<Plan> next;
    while (!current.empty() && !search.expired()) {
        next.clear();
        seen.prepare(current);
        for (const auto& prefix : current) {
            const int start = prefix.position.steps() == 0 ? -1 : 0;
            const int actions = prefix.position.legal_count();
            for (int rank = start; rank < actions; ++rank) {
                if (!search.visit()) break;
                auto plan = extend(prefix, rank < 0 ? pass : prefix.position.action_at(rank));
                if (!seen.score_new(plan, side, search)) continue;
                if (!complete(plan.position, side)) {
                    retain(next, plan, width, result.pruned);
                } else if (plan.position.outcome() == side || plan.score > refute_at) {
                    result.refuted = plan.score > refute_at;
                    finished.assign(1, plan);
                    return result;
                } else {
                    retain(finished, plan, shortlist, result.omitted);
                }
            }
            if (search.cutoff) break;
        }
        current.swap(next);
    }
    std::sort_heap(finished.begin(), finished.end(), better);
    return result;
}

inline TurnSearch beam_turn(Search& search, const Game& position, unsigned width,
                            unsigned shortlist, double refute_at = infinity) {
    Plan win;
    if (winning_turn(search, Plan{position}, position.turn(), win)) return {{win}};
    if (search.flat_seen && width <= FlatBeamSeen::max_width) {
        // Beam search is synchronous and does not recurse into another beam.
        static thread_local FlatBeamSeen seen;
        return beam_layers(search, position, width, shortlist, refute_at, seen);
    }
    BeamSeen seen;
    return beam_layers(search, position, width, shortlist, refute_at, seen);
}

inline Plan own_turn(Search& search, const Game& position, Plan best) {
    const int side = position.turn();
    for (unsigned width : {8u, 32u, 128u, 512u, 2048u}) {
        const auto turn = beam_turn(search, position, width, 1);
        if (!turn.plans.empty() && better(turn.plans.front(), best)) best = turn.plans.front();
        if (search.cutoff || !turn.pruned || best.position.outcome() == side) break;
    }
    return best;
}

inline Plan against_reply(Search& search, const Game& position, Plan best) {
    const int side = position.turn();
    bool have_comparison = false;
    std::unordered_map<Key, double, KeyHash> replies;
    struct Round { unsigned root_width, candidates, reply_width; };
    for (auto round : {Round{8, 4, 4}, Round{24, 8, 8}, Round{72, 16, 16}, Round{216, 32, 32}}) {
        auto turn = beam_turn(search, position, round.root_width, round.candidates);
        if (!turn.plans.empty() && turn.plans.front().position.outcome() == side) return turn.plans.front();
        if (search.cutoff) break;

        if (have_comparison) {
            const Key incumbent = key(best.position);
            const auto previous = std::find_if(turn.plans.begin(), turn.plans.end(), [&](const Plan& plan) {
                return key(plan.position) == incumbent;
            });
            if (previous != turn.plans.end()) turn.plans.erase(previous);
            turn.plans.insert(turn.plans.begin(), best);
        } else if (best.position.outcome() == draw) {
            // A second consecutive pass always secures the draw.
            turn.plans.insert(turn.plans.begin(), best);
        }

        Plan round_best;
        bool any_reply_pruned = false;
        for (auto plan : turn.plans) {
            if (search.expired()) break;
            if (plan.position.outcome() || mutual_fortress(plan.position)) {
                search.score(plan, side, key(plan.position));
            } else {
                const Key identity = key(plan.position);
                auto cached = replies.find(identity);
                // A reply from any completed search already rules out this plan.
                if (cached != replies.end() && cached->second < round_best.score) continue;
                const auto reply = beam_turn(search, plan.position, round.reply_width, 1, -round_best.score);
                if (search.cutoff) break;
                plan.score = -reply.plans.front().score;
                if (cached == replies.end()) replies.emplace(identity, plan.score);
                else plan.score = cached->second = std::min(cached->second, plan.score);
                any_reply_pruned = any_reply_pruned || reply.pruned || reply.refuted;
            }
            if (better(plan, round_best)) round_best = plan;
        }
        // Do not prefer a plan merely because its strongest replies have yet
        // to be checked in an interrupted comparison.
        if (search.cutoff) break;
        best = round_best;
        have_comparison = true;
        if (!turn.pruned && !turn.omitted && !any_reply_pruned) break;
    }
    return best;
}

} // namespace search_detail

inline Decision choose_turn(const Game& position, bool see_reply,
                            std::chrono::steady_clock::time_point deadline, unsigned seed) {
    using namespace search_detail;
    Plan best = fallback(position);
    if (position.outcome() || position.legal_count() == 0 || best.position.outcome() == position.turn()) {
        return {best.actions, best.size, static_cast<std::uint64_t>(best.size), false};
    }
    Search search{deadline, seed, static_cast<std::uint64_t>(best.size)};
    const bool fortress = mutual_fortress(position);
    if (position.steps() == 0 && (position.passed() || fortress)) {
        const auto pass_plan = extend(Plan{position}, pass);
        ++search.nodes;
        if (fortress) return {pass_plan.actions, pass_plan.size, search.nodes, false};
        best = pass_plan;
    } else if (fortress) {
        return {best.actions, best.size, search.nodes, false};
    }
    search.score(best, position.turn(), key(best.position));
    if (!search.expired()) {
        best = see_reply ? against_reply(search, position, best) : own_turn(search, position, best);
    }
    return {best.actions, best.size, search.nodes, search.cutoff};
}

} // namespace virus_war::pilot

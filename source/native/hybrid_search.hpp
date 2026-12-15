#pragma once

#include <optional>
#include <span>

#include "alpha_beta.hpp"
#include "adaptive_replies.hpp"
#include "chain_anchor_turn.hpp"
#include "chain_safety_turn.hpp"
#include "defensive_reply.hpp"
#include "first_contact.hpp"
#include "quiet_spread_turn.hpp"
#include "quiet_threat_reply.hpp"
#include "turn_capture_count.hpp"

namespace virus_war::pilot {
namespace hybrid_detail {

using namespace search_detail;
using alpha_beta_detail::PositionEntry;

struct Candidate {
    Plan turn;
    PositionEntry replies;
    double shallow_score;
    double opening_risk = 0;
};

struct Widths {
    unsigned root;
    unsigned turns;
    unsigned reply;
    unsigned replies;
};

struct OpeningWidths {
    Widths search;
    unsigned finalists;
    unsigned initial_finalists;
    unsigned inner_width;
};

using RankCandidates = std::vector<Candidate> (*)(Search&, const std::vector<Plan>&, Widths, unsigned);
struct DeepeningOptions;
using DeepenFinalists = Plan (*)(Search&, std::vector<Candidate>, unsigned, const Plan&, const Plan&, unsigned&,
                                DeepeningOptions);

enum class ReplyVerification { none, chain_cuts, quiet_threats };

struct DeepeningOptions {
    unsigned finalists = 4;
    unsigned inner_width = 4;
    bool diversify_replies = true;
    bool prioritize_ties = false;
    bool include_root_cut = false;
    double protection_weight = 0;
    bool diversify_finalists = false;
    bool tactical_inner = false;
    bool check_leaf_win = false;
    bool cache_bounds = false;
    double durable_access_weight = 0;
    double durable_access_late_weight = 0;
    unsigned root_workers = 1;
    RankCandidates rank_candidates = nullptr;
    bool include_root_anchor = false;
    bool flat_seen = false;
    double early_tempo_weight = 0;
    double space_weight = 0;
    double material_weight = 0;
    bool fortress_bound = false;
    bool include_safe_root = false;
    bool wider_opening = false;
    bool diversify_opening = false;
    double opening_risk_weight = 0;
    double early_capture_material = 0;
    double early_active_component = 0;
    double first_contact_weight = 0;
    double frontier_growth = 0;
    bool capture_quiescence = false;
    bool defend_chain_replies = false;
    double frontier_ordering = 0;
    bool retain_partial_root = false;
    bool reuse_current_reach = false;
    DeepenFinalists deepen_finalists = nullptr;
    double chain_loss_weight = 0;
    bool include_quiet_spread = false;
    bool include_balanced_first_capture = false;
    bool expand_quiet_replies = false;
    bool verify_opening_replies = false;
    bool joint_anchor_safety = false;
    std::optional<OpeningWidths> early_opening_widths;
    void (*observe_root_pool)(const std::vector<Candidate>&) = nullptr;
    bool widen_critical_replies = false;
    ReplyVerification reply_verification = ReplyVerification::none;
    bool verify_inner_chain_cuts = false;
    bool verify_first_capture = false;
};

inline bool early_opening(const Game& position) {
    return detail::count(position.empty_cells()) >= 72 &&
        detail::count(position.captured_cells(1) | position.captured_cells(2)) <= 3;
}

inline constexpr Widths phased_widths{144, 32, 40, 12};
inline constexpr unsigned phased_depth = 6;
inline constexpr DeepeningOptions phased_options{
    .finalists = 8,
    .inner_width = 6,
    .cache_bounds = true,
    .durable_access_weight = 0.30,
    .durable_access_late_weight = 0.60,
    .flat_seen = true,
    .early_tempo_weight = 1.5,
};
inline constexpr OpeningWidths standard_opening_widths{
    {phased_widths.root, 64, phased_widths.reply, phased_widths.replies},
    12, 16, phased_options.inner_width,
};
inline constexpr DeepeningOptions opening_area_options = [] {
    auto options = phased_options;
    options.diversify_opening = true;
    return options;
}();
inline constexpr DeepeningOptions opening_wide_area_options = [] {
    auto options = opening_area_options;
    options.wider_opening = true;
    return options;
}();
inline constexpr DeepeningOptions first_contact_eval_options = [] {
    auto options = opening_wide_area_options;
    options.early_capture_material = 2.0;
    options.early_active_component = 1.0;
    return options;
}();
inline constexpr DeepeningOptions cached_reach_options = [] {
    auto options = first_contact_eval_options;
    options.reuse_current_reach = true;
    return options;
}();
inline constexpr DeepeningOptions opening_wide_combined_options = [] {
    auto options = cached_reach_options;
    options.early_opening_widths = OpeningWidths{
        {224, 96, phased_widths.reply, phased_widths.replies}, 18, 24, phased_options.inner_width,
    };
    return options;
}();
inline constexpr DeepeningOptions opening_adaptive_replies_options = [] {
    auto options = opening_wide_combined_options;
    options.widen_critical_replies = true;
    return options;
}();
inline constexpr DeepeningOptions opening_chain_check_options = [] {
    auto options = opening_wide_combined_options;
    options.reply_verification = ReplyVerification::chain_cuts;
    return options;
}();
inline constexpr DeepeningOptions opening_quiet_threat_options = [] {
    auto options = opening_wide_combined_options;
    options.reply_verification = ReplyVerification::quiet_threats;
    return options;
}();
inline constexpr DeepeningOptions opening_quiet_chain_options = [] {
    auto options = opening_quiet_threat_options;
    options.verify_inner_chain_cuts = true;
    return options;
}();
inline constexpr DeepeningOptions opening_exact_capture_options = [] {
    auto options = opening_quiet_chain_options;
    options.verify_first_capture = true;
    return options;
}();
inline constexpr DeepeningOptions first_contact_tactics_options = [] {
    auto options = opening_wide_area_options;
    options.first_contact_weight = 2.5;
    return options;
}();
inline constexpr DeepeningOptions first_contact_options = [] {
    auto options = first_contact_eval_options;
    options.first_contact_weight = first_contact_tactics_options.first_contact_weight;
    return options;
}();

inline std::optional<Candidate> rank_candidate(Search& search, const Plan& turn, Widths widths,
                                               Clock::duration* quiet_reply_budget = nullptr) {
    if (search.expired()) return std::nullopt;
    if (turn.position.outcome() || mutual_fortress(turn.position)) return Candidate{turn, {}, turn.score};

    const bool adapt = search.adaptive_replies && widths.replies >= 8 && expand_reply_pool(turn.position);
    auto replies = beam_turn(search, turn.position, widths.reply, adapt ? 3 * widths.replies : widths.replies).plans;
    if (search.expired()) return std::nullopt;
    if (adapt) {
        replies = adapt_replies(search, turn.position, std::move(replies), widths.replies);
        if (search.expired()) return std::nullopt;
    }
    if (quiet_reply_budget && *quiet_reply_budget > Clock::duration::zero()) {
        const auto before = Clock::now();
        const auto alternatives = quiet_spread_plans(search, turn.position, before + *quiet_reply_budget);
        unsigned added = 0;
        for (const auto& reply : alternatives) added += append_reply(replies, reply);
        if (added) {
            search.diverse_replies += added;
            std::ranges::sort(replies, better);
        }
        *quiet_reply_budget -= Clock::now() - before;
    }
    alpha_beta_detail::retain_pass_draw(search, turn.position, replies);
    const auto shallow_score = -replies.front().score;
    return Candidate{turn, {std::move(replies)}, shallow_score};
}

inline std::vector<Candidate> rank_turns(Search& search, const Game& position,
                                         const Plan& incumbent, bool keep_incumbent, Widths widths,
                                         std::span<const Plan> tactical_turns = {}, RankCandidates rank_candidates = nullptr,
                                         unsigned workers = 1, bool* partial = nullptr,
                                         bool expand_quiet_replies = false) {
    auto turns = beam_turn(search, position, widths.root, widths.turns).plans;
    const auto side = position.turn();
    if (!turns.empty() && turns.front().position.outcome() == side) {
        return {{turns.front(), {}, turns.front().score}};
    }
    if (keep_incumbent && !search.cutoff) {
        const auto identity = key(incumbent.position);
        const auto existing = std::ranges::find_if(turns, [&](const Plan& turn) { return key(turn.position) == identity; });
        if (existing == turns.end()) {
            turns.push_back(incumbent);
            if (partial) std::swap(turns.front(), turns.back());
        } else if (partial) {
            std::iter_swap(turns.begin(), existing);
        }
    }
    if (!search.cutoff) {
        for (const auto& tactical : tactical_turns) append_reply(turns, tactical);
    }

    std::vector<Candidate> ranked;
    if (rank_candidates && workers > 1 && turns.size() > 1) {
        ranked = rank_candidates(search, turns, widths, workers);
    } else {
        ranked.reserve(turns.size());
        auto quiet_reply_budget = expand_quiet_replies ?
            std::min(Clock::duration(std::chrono::milliseconds(25)), (search.deadline - Clock::now()) / 20) :
            Clock::duration::zero();
        for (const auto& turn : turns) {
            auto candidate = rank_candidate(search, turn, widths,
                                            expand_quiet_replies ? &quiet_reply_budget : nullptr);
            if (!candidate) {
                // Recheck the incumbent at the same width before comparing
                // any fully evaluated alternatives from an interrupted layer.
                if (!partial || ranked.size() < 2) return {};
                *partial = true;
                break;
            }
            ranked.push_back(std::move(*candidate));
        }
    }
    std::ranges::sort(ranked, [](const Candidate& first, const Candidate& second) {
        if (first.shallow_score != second.shallow_score) return first.shallow_score > second.shallow_score;
        return first.turn.tie > second.turn.tie;
    });
    return ranked;
}

inline void score_opening_risk(Search& search, std::vector<Candidate>& ranked, double weight) {
    const auto deadline = std::min(search.deadline, Clock::now() + std::chrono::milliseconds(35));
    std::vector<unsigned> captures;
    captures.reserve(ranked.size());
    for (const auto& candidate : ranked) {
        const auto exposure = candidate.replies.plans.empty() ? std::optional<unsigned>{0} :
            maximum_turn_captures(candidate.turn.position, deadline);
        if (!exposure) return;
        captures.push_back(*exposure);
    }
    // Apply the extra criterion only when every shortlisted turn was checked.
    for (std::size_t index = 0; index < captures.size(); ++index) {
        ranked[index].opening_risk = weight * captures[index];
        ranked[index].shallow_score -= ranked[index].opening_risk;
    }
    std::ranges::stable_sort(ranked, [](const Candidate& a, const Candidate& b) {
        return a.shallow_score > b.shallow_score;
    });
}

inline void score_opening_exchange(Search& search, const Game& root, std::vector<Candidate>& ranked, double weight) {
    const auto deadline = std::min(search.deadline, Clock::now() + std::chrono::milliseconds(12));
    struct Reply {
        unsigned captures = 0;
        Plan witness;
    };
    std::vector<Reply> checked;
    checked.reserve(ranked.size());
    const int enemy = 3 - root.turn();
    for (const auto& candidate : ranked) {
        Reply reply;
        if (!candidate.replies.plans.empty()) {
            const auto& position = candidate.turn.position;
            const auto maximum = maximum_turn_captures(position, deadline);
            if (!maximum) return;
            reply.captures = *maximum;
            if (*maximum && std::ranges::none_of(candidate.replies.plans, [&](const Plan& plan) {
                    return captures_in(position, plan.position, enemy) >= static_cast<int>(*maximum);
                })) {
                if (!find_capture_turn(Plan{position}, enemy, *maximum, deadline, reply.witness)) return;
                search.score(reply.witness, enemy, key(reply.witness.position));
            }
        }
        checked.push_back(std::move(reply));
    }

    // Use one complete comparison. An interrupted tactical scan leaves
    // the ordinary reply search intact for every candidate.
    for (std::size_t index = 0; index < ranked.size(); ++index) {
        auto& candidate = ranked[index];
        if (candidate.replies.plans.empty()) continue;
        const auto& reply = checked[index];
        if (reply.witness.size) {
            search.tactical_replies += append_reply(candidate.replies.plans, reply.witness);
            std::ranges::sort(candidate.replies.plans, better);
        }
        const auto taken = captures_in(root, candidate.turn.position, root.turn());
        candidate.opening_risk = -weight * exchange_preference(taken, reply.captures);
        candidate.shallow_score = -candidate.replies.plans.front().score - candidate.opening_risk;
    }
    std::ranges::stable_sort(ranked, [](const Candidate& a, const Candidate& b) {
        return a.shallow_score > b.shallow_score;
    });
}

inline void rank_opening_frontier(std::vector<Candidate>& ranked, int side, double weight) {
    using tuning::detail_eval::active;
    using tuning::detail_eval::growth_coverage;
    for (auto& candidate : ranked) {
        if (candidate.replies.plans.empty()) continue;
        const auto& board = candidate.replies.plans.front().position;
        if (board.outcome()) continue;
        const auto own = board.captured_cells(side);
        const auto enemy = board.captured_cells(3 - side);
        const auto empty = board.empty_cells();
        const auto growth = growth_coverage(active(board.live_cells(side), own), own, empty, {});
        const auto other_growth = growth_coverage(active(board.live_cells(3 - side), enemy), enemy, empty, {});
        candidate.shallow_score += weight * (growth - other_growth);
    }
    // This orders the shortlist. Deeper evaluations still use ordinary scores.
    std::ranges::stable_sort(ranked, [](const Candidate& a, const Candidate& b) {
        return a.shallow_score > b.shallow_score;
    });
}

inline std::vector<Candidate> nominate(std::vector<Candidate>& ranked, std::size_t limit, bool prioritize_ties = false) {
    std::array<bool, cell_count + 1> used{};
    std::vector<Candidate> choices;
    std::vector<std::size_t> alternatives;
    choices.reserve(limit);
    for (std::size_t index = 0; index < ranked.size() && choices.size() < limit; ++index) {
        auto& candidate = ranked[index];
        const auto first = static_cast<std::size_t>(candidate.turn.actions[0] + 1);
        if (used[first]) {
            alternatives.push_back(index);
        } else {
            used[first] = true;
            choices.push_back(std::move(candidate));
        }
    }
    // When the first action is forced, still compare ways to complete the turn.
    for (auto index : alternatives) {
        if (choices.size() == limit) break;
        choices.push_back(std::move(ranked[index]));
    }
    if (prioritize_ties && choices.size() > 4) {
        const double threshold = choices[3].shallow_score - 2;
        choices.erase(std::remove_if(choices.begin() + 4, choices.end(), [&](const Candidate& candidate) {
            return candidate.shallow_score < threshold;
        }), choices.end());
    }
    return choices;
}

inline std::vector<Candidate> nominate_by_area(std::vector<Candidate>& ranked, std::size_t limit) {
    const auto selected = std::min(limit, ranked.size());
    std::vector<detail::Bits> areas;
    areas.reserve(ranked.size());
    for (const auto& candidate : ranked) areas.push_back(reply_area(candidate.turn));

    // Keep the three best shallow scores. Use the remaining slots to cover
    // distinct parts of the board among turns with competitive scores.
    for (std::size_t next = 3; next < selected; ++next) {
        std::size_t best = next;
        double best_score = -infinity;
        for (std::size_t index = next; index < ranked.size(); ++index) {
            int distance = 12;
            const auto area = areas[index];
            for (std::size_t previous = 0; previous < next; ++previous) {
                const auto difference = (area & ~areas[previous]) | (areas[previous] & ~area);
                distance = std::min(distance, detail::count(difference));
            }
            const double score = ranked[index].shallow_score + (area ? 0.35 * distance : 0);
            if (score > best_score) {
                best = index;
                best_score = score;
            }
        }
        std::swap(ranked[next], ranked[best]);
        std::swap(areas[next], areas[best]);
    }
    ranked.resize(selected);
    return std::move(ranked);
}

inline bool critical_replies(const Game& position) {
    using tuning::detail_eval::active;
    using tuning::detail_eval::reachable_in_turn;
    const auto x = position.live_cells(1);
    const auto o = position.live_cells(2);
    if (!x || !o) return false;
    if (early_opening(position)) {
        // The players can make contact over their next two full turns.
        const auto x_walls = position.captured_cells(1);
        const auto x_active = active(x, x_walls);
        const auto empty = position.empty_cells();
        const auto x_reach = reachable_in_turn(x_active, x_walls, empty | o);
        if (reachable_in_turn(x_reach, x_walls, empty | o) & o) return true;
        const auto o_walls = position.captured_cells(2);
        const auto o_active = active(o, o_walls);
        const auto o_reach = reachable_in_turn(o_active, o_walls, empty | x);
        if (reachable_in_turn(o_reach, o_walls, empty | x) & x) return true;
    }
    return alpha_beta_detail::chain_cut_at_risk(position, 1) || alpha_beta_detail::chain_cut_at_risk(position, 2);
}

inline bool widen_finalist_replies(Search& search, const Game& position, std::vector<Candidate>& choices) {
    const auto now = Clock::now();
    auto scan = search;
    scan.deadline = now + (search.deadline - now) / 4;
    scan.nodes = 0;
    scan.tactical_replies = 0;
    const bool opening = early_opening(position);
    std::vector<std::vector<Plan>> lists;
    lists.reserve(choices.size());
    for (const auto& candidate : choices) {
        if (candidate.replies.plans.empty()) {
            lists.emplace_back();
            continue;
        }
        const auto& after = candidate.turn.position;
        auto replies = beam_turn(scan, after, opening ? 256 : 128, opening ? 192 : 48).plans;
        if (scan.expired() || replies.empty()) break;
        if (replies.front().position.outcome() != after.turn()) {
            for (const auto& reply : candidate.replies.plans) append_reply(replies, reply);
            if (alpha_beta_detail::chain_cut_at_risk(after, after.turn())) {
                for (const auto& cut : find_chain_cut_replies(scan, after, 384, 3)) {
                    scan.tactical_replies += append_reply(replies, cut);
                }
            }
            std::ranges::sort(replies, better);
        }
        lists.push_back(std::move(replies));
    }
    search.nodes += scan.nodes;
    // Keep comparisons symmetric when the allotted time runs out.
    if (lists.size() != choices.size()) return false;
    search.tactical_replies += scan.tactical_replies;
    for (std::size_t index = 0; index < lists.size(); ++index) {
        if (lists[index].empty()) continue;
        auto& candidate = choices[index];
        candidate.replies.plans = std::move(lists[index]);
        candidate.shallow_score = -candidate.replies.plans.front().score - candidate.opening_risk;
    }
    std::ranges::stable_sort(choices, [](const Candidate& a, const Candidate& b) {
        return a.shallow_score > b.shallow_score;
    });
    return true;
}

inline bool retain_quiet_threats(Search& search, std::vector<Candidate>& choices) {
    const auto now = Clock::now();
    const auto remaining = search.deadline - now;
    const auto slice = std::min(remaining / 8, Clock::duration(std::chrono::milliseconds(64)));
    const auto deadline = now + slice;
    unsigned added = 0;
    for (auto& candidate : choices) {
        if (Clock::now() >= deadline) break;
        if (candidate.replies.plans.empty()) continue;
        unsigned new_replies = 0;
        for (const auto& reply : quiet_threat_replies(search, candidate.turn.position, deadline)) {
            new_replies += append_reply(candidate.replies.plans, reply);
        }
        if (!new_replies) continue;
        std::ranges::sort(candidate.replies.plans, better);
        candidate.shallow_score = -candidate.replies.plans.front().score - candidate.opening_risk;
        added += new_replies;
    }
    if (!added) return false;
    search.diverse_replies += added;
    std::ranges::stable_sort(choices, [](const Candidate& a, const Candidate& b) {
        return a.shallow_score > b.shallow_score;
    });
    return true;
}

inline Plan deepen_with_replies(Search& search, std::vector<Candidate>& choices, unsigned max_depth,
                                const Plan& shallow, const Plan& draw_plan, unsigned& completed,
                                DeepeningOptions options, alpha_beta_detail::ChainCutVerificationBudget* cut_budget,
                                int exact_capture_side = 0, unsigned* completed_exact_outcomes = nullptr) {
    alpha_beta_detail::Tree tree(search, options.inner_width, options.tactical_inner, options.check_leaf_win,
                                options.cache_bounds, options.capture_quiescence, options.widen_critical_replies,
                                cut_budget, exact_capture_side);
    Plan best = shallow;
    for (unsigned depth = exact_capture_side ? 4u : 3u; depth <= max_depth && !search.expired(); ++depth) {
        double best_score = draw_plan.size ? 0 : -infinity;
        std::size_t best_index = choices.size();
        for (std::size_t index = 0; index < choices.size() && !search.expired(); ++index) {
            auto& candidate = choices[index];
            const auto value = candidate.replies.plans.empty() ? candidate.shallow_score :
                -tree.value(candidate.replies, depth - 1, -infinity, -best_score - candidate.opening_risk)
                    - candidate.opening_risk;
            if (value > best_score) {
                best_score = value;
                best_index = index;
            }
        }
        if (search.expired()) break;
        if (best_index == choices.size()) {
            best = draw_plan;
        } else {
            std::swap(choices.front(), choices[best_index]);
            best = choices.front().turn;
        }
        completed = depth;
        if (completed_exact_outcomes) *completed_exact_outcomes = search.exact_capture_outcomes;
    }
    return best;
}

struct FirstCaptureCheck {
    Plan turn;
    unsigned depth = 0;
    bool changed = false;
};

inline Plan quiet_first_capture_alternative(Search& search, const Game& position) {
    auto scan = search;
    scan.deadline = std::min(search.deadline, Clock::now() + std::chrono::milliseconds(5));
    scan.nodes = 0;
    const int side = position.turn();
    const auto visit = [&](auto&& self, const Plan& prefix) -> std::optional<Plan> {
        if (complete(prefix.position, side)) return prefix;
        const auto& after = prefix.position;
        for (int index = 0; index < after.legal_count(); ++index) {
            const auto action = after.action_at(index);
            if (after.cell_at(action) != 0) continue;
            if (!scan.visit()) return std::nullopt;
            if (const auto quiet = self(self, extend(prefix, action))) return quiet;
        }
        return std::nullopt;
    };
    const auto quiet = visit(visit, Plan{position});
    auto plan = quiet ? *quiet : extend(Plan{position}, pass);
    search.nodes += scan.nodes;
    search.score(plan, side, key(plan.position));
    return plan;
}

inline FirstCaptureCheck verify_first_capture_search(Search& search, std::vector<Candidate>& choices, int side,
                                                     unsigned max_depth, const Plan& shallow, const Plan& draw_plan,
                                                     unsigned& completed, DeepeningOptions options) {
    const auto deadline = search.deadline;
    const auto now = Clock::now();
    // Keep a legal ordinary-search fallback while reserving most of the time
    // for comparing complete capture replies on at least four full turns.
    const auto fallback_slice = std::min((deadline - now) / 5, Clock::duration(std::chrono::milliseconds(500)));
    search.deadline = now + fallback_slice;
    alpha_beta_detail::ChainCutVerificationBudget normal_cuts;
    auto* normal_budget = options.verify_inner_chain_cuts ? &normal_cuts : nullptr;
    const auto provisional = deepen_with_replies(search, choices, max_depth, shallow, draw_plan, completed,
                                                 options, normal_budget);
    search.deadline = deadline;
    search.cutoff = false;
    if (search.expired()) return {provisional};

    const auto takes = [side](const Candidate& candidate) {
        return bool(candidate.turn.position.captured_cells(side));
    };
    // Keep the provisional winner and near alternatives, and explicitly keep
    // both taking and waiting in the comparison when both are available.
    std::vector<Candidate> checked;
    const auto shortlist = std::min<std::size_t>(4, choices.size());
    checked.assign(choices.begin(), choices.begin() + shortlist);
    for (bool capture : {false, true}) {
        const auto matches = [&](const Candidate& candidate) { return takes(candidate) == capture; };
        if (std::ranges::any_of(checked, matches)) continue;
        const auto alternative = std::ranges::find_if(choices, matches);
        if (alternative != choices.end()) checked.push_back(*alternative);
    }
    std::ranges::stable_partition(checked, [&](const Candidate& candidate) { return !takes(candidate); });
    const int opponent = 3 - side;
    for (auto& candidate : checked) {
        auto& plans = candidate.replies.plans;
        if (!plans.empty()) {
            alpha_beta_detail::append_exact_capture_replies(search, candidate.turn.position, plans, opponent);
            if (search.expired()) return {provisional};
            candidate.shallow_score = -plans.front().score - candidate.opening_risk;
        }
        // Normal-search bounds and ordering do not carry over to these replies.
        candidate.replies.preferred = 0;
        candidate.replies.bound_depth = 0;
        candidate.replies.lower = -infinity;
        candidate.replies.upper = infinity;
    }
    alpha_beta_detail::ChainCutVerificationBudget checked_cuts;
    auto* checked_budget = options.verify_inner_chain_cuts ? &checked_cuts : nullptr;
    unsigned verified_depth = 0;
    unsigned verified_outcomes = 0;
    const auto verified = deepen_with_replies(search, checked, max_depth, provisional, draw_plan, verified_depth,
                                              options, checked_budget, opponent, &verified_outcomes);
    if (verified_depth < 4 || !verified_outcomes) return {provisional, verified_depth};
    completed = verified_depth;
    return {verified, verified_depth, key(verified.position) != key(provisional.position)};
}

inline Plan deepen(Search& search, std::vector<Candidate> choices, unsigned max_depth,
                   const Plan& shallow, const Plan& draw_plan, unsigned& completed, DeepeningOptions options) {
    if (options.verify_inner_chain_cuts) {
        alpha_beta_detail::ChainCutVerificationBudget budget;
        return deepen_with_replies(search, choices, max_depth, shallow, draw_plan, completed, options, &budget);
    }
    return deepen_with_replies(search, choices, max_depth, shallow, draw_plan, completed, options, nullptr);
}

inline bool chain_check_position(const Game& position) {
    if (alpha_beta_detail::chain_cut_at_risk(position, 1) || alpha_beta_detail::chain_cut_at_risk(position, 2)) {
        return true;
    }
    if (!early_opening(position)) return false;
    using tuning::detail_eval::active;
    using tuning::detail_eval::reachable_in_turn;
    for (int side : {1, 2}) {
        const auto own = position.live_cells(side);
        const auto enemy = position.live_cells(3 - side);
        if (!own || !enemy) return false;
        const auto walls = position.captured_cells(side);
        if (reachable_in_turn(active(own, walls), walls, position.empty_cells() | enemy) & enemy) return true;
    }
    return false;
}

struct ChainRecheck {
    Plan turn;
    bool completed = false;
    bool changed = false;
};

inline ChainRecheck verify_chain_search(Search& search, std::vector<Candidate>& choices, unsigned max_depth,
                                       const Plan& shallow, const Plan& draw_plan, unsigned& completed,
                                       DeepeningOptions options) {
    const auto deadline = search.deadline;
    const auto now = Clock::now();
    search.deadline = now + 3 * (deadline - now) / 5;
    const auto provisional = deepen_with_replies(search, choices, max_depth, shallow, draw_plan, completed,
                                                 options, nullptr);
    search.deadline = deadline;
    search.cutoff = false;
    if (search.expired() || completed < 3) return {provisional};

    // The normal search leaves its best choice at the front. Verify it with
    // several alternatives under the same depth and reply generation rules.
    if (choices.size() > 5) choices.resize(5);
    alpha_beta_detail::ChainCutVerificationBudget budget;
    const auto before = search.tactical_replies;
    for (auto& candidate : choices) {
        if (alpha_beta_detail::append_verified_chain_cuts(search, candidate.turn.position,
                                                         candidate.replies.plans, budget)) {
            candidate.replies.preferred = 0;
            candidate.shallow_score = -candidate.replies.plans.front().score - candidate.opening_risk;
        }
        // Cached bounds from the normal reply tree do not apply here.
        candidate.replies.bound_depth = 0;
        candidate.replies.lower = -infinity;
        candidate.replies.upper = infinity;
    }
    unsigned checked = 2;
    const auto verified = deepen_with_replies(search, choices, completed, provisional, draw_plan, checked,
                                              options, &budget);
    if (checked != completed || search.tactical_replies == before) return {provisional};
    return {verified, true, key(verified.position) != key(provisional.position)};
}

} // namespace hybrid_detail

inline Decision choose_hybrid(const Game& position, std::chrono::steady_clock::time_point deadline,
                              unsigned seed, unsigned max_depth = 4, bool resilient_eval = false,
                              hybrid_detail::Widths wide_widths = {72, 24, 12, 4}, bool adaptive_replies = false,
                              hybrid_detail::DeepeningOptions options = {}) {
    using namespace search_detail;
    if (options.widen_critical_replies) {
        const auto ordinary_deadline = Clock::now() + std::chrono::milliseconds(500);
        options.widen_critical_replies = deadline > ordinary_deadline && hybrid_detail::critical_replies(position);
        if (!options.widen_critical_replies) deadline = std::min(deadline, ordinary_deadline);
    }
    auto best = fallback(position);
    Search search{deadline, seed, static_cast<std::uint64_t>(best.size)};
    if (resilient_eval) search.weights.cut_penalty = 0.65;
    search.weights.protection = options.protection_weight;
    search.weights.durable_access = options.durable_access_weight;
    search.weights.durable_access_late = options.durable_access_late_weight;
    search.weights.early_tempo = options.early_tempo_weight;
    search.weights.early_capture_material = options.early_capture_material;
    search.weights.early_active_component = options.early_active_component;
    search.weights.frontier_growth = options.frontier_growth;
    search.weights.reuse_current_reach = options.reuse_current_reach;
    search.weights.joint_anchor_safety = options.joint_anchor_safety;
    search.weights.space = options.space_weight;
    search.weights.material = options.material_weight;
    search.weights.fortress_bound = options.fortress_bound;
    search.adaptive_replies = adaptive_replies;
    search.diversify_replies = options.diversify_replies;
    search.flat_seen = options.flat_seen;
    unsigned completed = 0;
    if (position.outcome() || !position.legal_count() || best.position.outcome() == position.turn()) {
        return {best.actions, best.size, search.nodes, false, completed};
    }

    const bool fortress = mutual_fortress(position);
    Plan draw_plan;
    if (position.steps() == 0 && (position.passed() || fortress)) {
        best = extend(Plan{position}, pass);
        ++search.nodes;
        search.score(best, position.turn(), key(best.position));
        if (position.passed()) draw_plan = best;
    }
    if (fortress) return {best.actions, best.size, search.nodes, false, completed};

    const bool in_opening = (options.wider_opening || options.diversify_opening || options.opening_risk_weight != 0) &&
        hybrid_detail::early_opening(position);
    const bool verify_first_capture = options.verify_first_capture && max_depth >= 4 && !position.steps() &&
        !position.captured_cells(1) && !position.captured_cells(2);
    const bool first_contact = (options.first_contact_weight != 0 || options.verify_opening_replies) &&
        position.steps() == 0 &&
        position.live_cells(1) && position.live_cells(2) && detail::count(position.empty_cells()) >= 60 &&
        detail::count(position.captured_cells(1) | position.captured_cells(2)) <= 4;
    if (in_opening && options.wider_opening) {
        const bool initial = !position.live_cells(position.turn());
        wide_widths.turns = hybrid_detail::standard_opening_widths.search.turns;
        options.finalists = initial ? hybrid_detail::standard_opening_widths.initial_finalists :
            hybrid_detail::standard_opening_widths.finalists;
        // Eighteen placements take six full turns. Passes and captures can extend this window.
        if (options.early_opening_widths && position.steps() == 0 &&
            detail::count(position.empty_cells()) > cell_count - 18) {
            const auto& opening = *options.early_opening_widths;
            wide_widths = opening.search;
            options.finalists = initial ? opening.initial_finalists : opening.finalists;
            options.inner_width = opening.inner_width;
        }
    }
    if (in_opening && options.diversify_opening && position.live_cells(1) && position.live_cells(2)) {
        options.diversify_finalists = true;
    }

    const auto quick = hybrid_detail::rank_turns(search, position, best, draw_plan.size > 0, {8, 4, 4, 1});
    if (quick.empty()) return {best.actions, best.size, search.nodes, search.cutoff, completed};
    best = quick.front().turn;
    if (best.position.outcome() == position.turn()) return {best.actions, best.size, search.nodes, false, 1};
    completed = 2;

    std::vector<Plan> tactical_turns;
    if (first_contact && options.first_contact_weight != 0) {
        tactical_turns = hybrid_detail::opening_capture_plans(search, position);
    }
    if (verify_first_capture) {
        for (const auto& capture : hybrid_detail::opening_capture_plans(search, position)) {
            hybrid_detail::append_reply(tactical_turns, capture);
        }
    }
    if (options.include_balanced_first_capture) {
        const auto balanced = hybrid_detail::balanced_first_capture(search, position);
        if (balanced) hybrid_detail::append_reply(tactical_turns, *balanced);
    }
    if (options.include_quiet_spread && in_opening) {
        for (const auto& spread : hybrid_detail::quiet_spread_plans(search, position)) {
            hybrid_detail::append_reply(tactical_turns, spread);
        }
    }
    if (options.include_root_cut) {
        Plan cut;
        if (hybrid_detail::find_chain_cut_reply(search, position, 192, cut)) tactical_turns.push_back(std::move(cut));
    }
    if (options.include_root_anchor) {
        auto anchor = hybrid_detail::find_chain_anchor_turn(search, position);
        if (anchor) hybrid_detail::append_reply(tactical_turns, *anchor);
    }
    if (options.include_safe_root) {
        auto defense = hybrid_detail::find_chain_safety_turn(search, position);
        if (defense) hybrid_detail::append_reply(tactical_turns, *defense);
    }
    bool partial_root = false;
    auto wide = hybrid_detail::rank_turns(search, position, best, true, wide_widths, tactical_turns,
                                         options.rank_candidates, options.root_workers,
                                         options.retain_partial_root ? &partial_root : nullptr,
                                         in_opening && options.expand_quiet_replies);
    if (wide.empty()) {
        return {best.actions, best.size, search.nodes, search.cutoff, completed, false,
                search.tactical_replies, search.diverse_replies};
    }
    if (in_opening && options.opening_risk_weight != 0 && wide.size() > 1) {
        hybrid_detail::score_opening_risk(search, wide, options.opening_risk_weight);
    }
    if (first_contact) {
        hybrid_detail::score_opening_exchange(search, position, wide, options.first_contact_weight);
    }
    if (options.defend_chain_replies) {
        hybrid_detail::DefensiveReplyBudget budget(search);
        bool changed = false;
        for (auto& candidate : wide) {
            if (candidate.replies.plans.empty() || search.expired()) continue;
            const auto& after = candidate.turn.position;
            const bool added = hybrid_detail::retain_defensive_chain_cut(search, after, candidate.replies.plans, budget);
            double cost = 0;
            if (options.chain_loss_weight != 0) {
                using namespace hybrid_detail::defensive_reply_detail;
                const auto connected = live_walls(after, position.turn());
                if (detail::count(connected) >= 4) {
                    int loss = 0;
                    for (const auto& reply : candidate.replies.plans) {
                        loss = std::max(loss, wall_loss(connected, reply.position, position.turn()));
                    }
                    cost = options.chain_loss_weight * std::clamp(loss - 3, 0, 12);
                    candidate.opening_risk += cost;
                }
            }
            if (added || cost != 0) {
                candidate.shallow_score = -candidate.replies.plans.front().score - candidate.opening_risk;
                changed = true;
            }
        }
        if (changed) std::ranges::stable_sort(wide, [](const auto& a, const auto& b) {
            return a.shallow_score > b.shallow_score;
        });
    }
    if (in_opening && options.frontier_ordering != 0 && position.live_cells(1) && position.live_cells(2)) {
        hybrid_detail::rank_opening_frontier(wide, position.turn(), options.frontier_ordering);
    }
    if (options.observe_root_pool) options.observe_root_pool(wide);
    best = wide.front().turn;
    if (best.position.outcome() == position.turn()) return {best.actions, best.size, search.nodes, false, 1};
    if (draw_plan.size && wide.front().shallow_score < 0) best = draw_plan;

    auto shallow_actions = best.actions;
    bool completed_chain_recheck = false;
    bool changed_after_chain_recheck = false;
    unsigned first_capture_check_depth = 0;
    bool attempted_first_capture_check = false;
    bool changed_after_first_capture_check = false;
    if (max_depth > 2 && !search.expired()) {
        std::vector<hybrid_detail::Candidate> tactical_choices;
        for (const auto& turn : tactical_turns) {
            const auto target = key(turn.position);
            const auto tactical = std::ranges::find_if(wide, [&](const auto& candidate) {
                return key(candidate.turn.position) == target;
            });
            if (tactical != wide.end()) tactical_choices.push_back(*tactical);
        }
        if (verify_first_capture) {
            const auto quiet = std::ranges::find_if(wide, [&](const auto& candidate) {
                return !candidate.turn.position.captured_cells(position.turn());
            });
            if (quiet != wide.end()) tactical_choices.push_back(*quiet);
            else {
                const auto alternative = hybrid_detail::quiet_first_capture_alternative(search, position);
                if (const auto ranked = hybrid_detail::rank_candidate(search, alternative, wide_widths)) {
                    tactical_choices.push_back(*ranked);
                }
            }
        }
        auto choices = options.diversify_finalists ? hybrid_detail::nominate_by_area(wide, options.finalists) :
            hybrid_detail::nominate(wide, options.finalists, options.prioritize_ties);
        for (auto& tactical : tactical_choices) {
            if (std::ranges::none_of(choices, [&](const auto& candidate) {
                    return key(candidate.turn.position) == key(tactical.turn.position);
                })) choices.push_back(std::move(tactical));
        }
        if (options.widen_critical_replies && hybrid_detail::widen_finalist_replies(search, position, choices)) {
            best = draw_plan.size && choices.front().shallow_score < 0 ? draw_plan : choices.front().turn;
            shallow_actions = best.actions;
        }
        if (options.reply_verification == hybrid_detail::ReplyVerification::quiet_threats &&
            in_opening && !position.captured_cells(1) && !position.captured_cells(2) &&
            hybrid_detail::retain_quiet_threats(search, choices)) {
            best = draw_plan.size && choices.front().shallow_score < 0 ? draw_plan : choices.front().turn;
            shallow_actions = best.actions;
        }
        const auto deepen_finalists = options.deepen_finalists ? options.deepen_finalists : hybrid_detail::deepen;
        if (verify_first_capture) {
            attempted_first_capture_check = true;
            const auto checked = hybrid_detail::verify_first_capture_search(search, choices, position.turn(), max_depth,
                                                                           best, draw_plan, completed, options);
            best = checked.turn;
            first_capture_check_depth = checked.depth;
            changed_after_first_capture_check = checked.changed;
        } else if (options.reply_verification == hybrid_detail::ReplyVerification::chain_cuts &&
            hybrid_detail::chain_check_position(position)) {
            const auto checked = hybrid_detail::verify_chain_search(search, choices, max_depth, best, draw_plan,
                                                                   completed, options);
            best = checked.turn;
            completed_chain_recheck = checked.completed;
            changed_after_chain_recheck = checked.changed;
        } else {
            best = deepen_finalists(search, std::move(choices), max_depth, best, draw_plan, completed, options);
        }
    }
    Decision result{best.actions, best.size, search.nodes, search.cutoff, completed, best.actions != shallow_actions,
                    search.tactical_replies, search.diverse_replies};
    result.used_partial_root = partial_root;
    result.completed_chain_recheck = completed_chain_recheck;
    result.changed_after_chain_recheck = changed_after_chain_recheck;
    result.first_capture_check_depth = first_capture_check_depth;
    result.exact_capture_nodes = search.exact_capture_nodes;
    result.exact_capture_outcomes = search.exact_capture_outcomes;
    result.attempted_first_capture_check = attempted_first_capture_check;
    result.changed_after_first_capture_check = changed_after_first_capture_check;
    return result;
}

} // namespace virus_war::pilot

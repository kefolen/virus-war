#include "alpha_beta.hpp"
#include "endgame_solver.hpp"
#include "hybrid_search.hpp"
#include "mcts_search.hpp"
#include "parallel_deepening.hpp"
#include "parallel_root.hpp"
#include "recheck_width.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {
using virus_war::Game;
using virus_war::pilot::hybrid_detail::DeepeningOptions;
using virus_war::pilot::hybrid_detail::OpeningWidths;
using virus_war::pilot::hybrid_detail::Widths;
using virus_war::pilot::hybrid_detail::opening_area_options;
using virus_war::pilot::hybrid_detail::opening_wide_area_options;
using virus_war::pilot::hybrid_detail::phased_depth;
using virus_war::pilot::hybrid_detail::phased_options;
using virus_war::pilot::hybrid_detail::phased_widths;
using virus_war::pilot::hybrid_detail::standard_opening_widths;
using Clock = std::chrono::steady_clock;
constexpr unsigned max_arena_depth = 8;
constexpr Widths wider_reply{72, 24, 24, 8};
constexpr Widths wider_turns{144, 32, 40, 12};
constexpr Widths very_wide_turns{256, 48, 64, 18};

constexpr DeepeningOptions opening_width_options(OpeningWidths widths) {
    auto options = virus_war::pilot::hybrid_detail::cached_reach_options;
    options.early_opening_widths = widths;
    return options;
}

struct ExperimentPolicy {
    std::string_view name;
    Widths widths = wider_reply;
    unsigned depth = 4;
    bool adaptive = false;
    DeepeningOptions deepening;
    int mcts_mode = -1;
    bool web_hybrid = false;
    unsigned endgame_gate = 0;
    bool staged = false;
    unsigned endgame_budget_ms = 30;
    virus_war::pilot::EndgameMode endgame_mode = virus_war::pilot::EndgameMode::exact_only;
    bool endgame_pressure_gate = false;
    bool win_after_pass = false;
    bool recheck_width = false;

    bool is_mcts() const { return mcts_mode >= 0; }
};

constexpr ExperimentPolicy experiment_policies[] = {
    {"static4", {72, 24, 24, 4}},
    {"static8", wider_reply},
    {"static11", {72, 24, 24, 11}},
    {"static16", {72, 24, 24, 16}},
    {"adaptive", wider_reply, 4, true},
    {"depth6", wider_reply, 6},
    {"tactical", wider_reply, 4, true, {4, 4, false, false}},
    {"wide", wider_turns, 4, false, {8, 6, true, false}},
    {"wide-tactical", wider_turns, 4, true, {8, 6, false, false}},
    {"close-finalists", {72, 24, 24, 11}, 4, false, {8, 4, true, true}},
    {"root-cut", {72, 24, 24, 11}, 4, false, {4, 4, true, false, true, 0.0}},
    {"fortress", {72, 24, 24, 11}, 4, false, {4, 4, true, false, false, 6.0}},
    {"root-width", {144, 32, 24, 11}},
    {"reply-width", {72, 24, 40, 12}},
    {"tree-width", {72, 24, 24, 11}, 4, false, {.finalists = 8, .inner_width = 6}},
    {"root-reply-width", wider_turns},
    {"root-tree-width", {144, 32, 24, 11}, 4, false, {.finalists = 8, .inner_width = 6}},
    {"reply-tree-width", {72, 24, 40, 12}, 4, false, {.finalists = 8, .inner_width = 6}},
    {"finalist-count", {72, 24, 24, 11}, 4, false, {.finalists = 8}},
    {"inner-width", {72, 24, 24, 11}, 4, false, {.inner_width = 6}},
    {"static11-depth6", {72, 24, 24, 11}, 6},
    {"wide-cut", wider_turns, 4, false, {.finalists = 8, .inner_width = 6, .include_root_cut = true}},
    {"wide-depth6", wider_turns, 6, false, {.finalists = 8, .inner_width = 6}},
    {"wide-area", {144, 48, 40, 12}, 4, false,
     {.finalists = 8, .inner_width = 6, .diversify_finalists = true}},
    {"wide-tactical-tree", wider_turns, 4, false,
     {.finalists = 8, .inner_width = 6, .include_root_cut = true, .tactical_inner = true, .check_leaf_win = true}},
    {"very-wide", very_wide_turns, 4, false, {.finalists = 12, .inner_width = 8}},
    {"very-wide-parallel", very_wide_turns, 4, false,
     {.finalists = 12, .inner_width = 8, .root_workers = 4,
      .rank_candidates = virus_war::pilot::hybrid_detail::rank_candidates_parallel}},
    {"very-wide-depth6", very_wide_turns, 6, false, {.finalists = 12, .inner_width = 8, .cache_bounds = true}},
    {"very-wide-depth6-parallel", very_wide_turns, 6, false,
     {.finalists = 12, .inner_width = 8, .cache_bounds = true, .root_workers = 4,
      .rank_candidates = virus_war::pilot::hybrid_detail::rank_candidates_parallel}},
    {"wide-anchor03", wider_turns, 4, false, {.finalists = 8, .inner_width = 6, .durable_access_weight = 0.30}},
    {"wide-anchor06", wider_turns, 4, false, {.finalists = 8, .inner_width = 6, .durable_access_weight = 0.60}},
    {"wide-anchor03-fast", wider_turns, 4, false,
     {.finalists = 8, .inner_width = 6, .durable_access_weight = 0.30, .flat_seen = true}},
    {"wide-anchor06-fast", wider_turns, 4, false,
     {.finalists = 8, .inner_width = 6, .durable_access_weight = 0.60, .flat_seen = true}},
    {"wide-anchor03-depth6-fast", wider_turns, 6, false,
     {.finalists = 8, .inner_width = 6, .cache_bounds = true, .durable_access_weight = 0.30, .flat_seen = true}},
    {"wide-anchor03-protect-fast", wider_turns, 4, false,
     {.finalists = 8, .inner_width = 6, .durable_access_weight = 0.30, .flat_seen = true, .include_safe_root = true}},
    {"wide-anchor-turn", wider_turns, 4, false,
     {.finalists = 8, .inner_width = 6, .include_root_anchor = true}},
    {"wide-safe-root", wider_turns, 4, false,
     {.finalists = 8, .inner_width = 6, .flat_seen = true, .include_safe_root = true}},
    {"wide-fast", wider_turns, 4, false, {.finalists = 8, .inner_width = 6, .flat_seen = true}},
    {"wide-cut-fast", wider_turns, 4, false,
     {.finalists = 8, .inner_width = 6, .include_root_cut = true, .flat_seen = true}},
    {"wide-depth6-fast", wider_turns, 6, false,
     {.finalists = 8, .inner_width = 6, .cache_bounds = true, .flat_seen = true}},
    {"wide-area-fast", {144, 48, 40, 12}, 4, false,
     {.finalists = 8, .inner_width = 6, .diversify_finalists = true, .flat_seen = true}},
    {"very-wide-fast", very_wide_turns, 4, false, {.finalists = 12, .inner_width = 8, .flat_seen = true}},
    {"very-wide-fast-parallel", very_wide_turns, 4, false,
     {.finalists = 12, .inner_width = 8, .root_workers = 4,
      .rank_candidates = virus_war::pilot::hybrid_detail::rank_candidates_parallel, .flat_seen = true}},
    {"wide-tempo15", wider_turns, 4, false,
     {.finalists = 8, .inner_width = 6, .flat_seen = true, .early_tempo_weight = 1.5}},
    {"wide-tempo30", wider_turns, 4, false,
     {.finalists = 8, .inner_width = 6, .flat_seen = true, .early_tempo_weight = 3.0}},
    {"wide-tempo-anchor-fast", wider_turns, 4, false,
     {.finalists = 8, .inner_width = 6, .durable_access_weight = 0.30, .flat_seen = true, .early_tempo_weight = 1.5}},
    {"wide-tempo-anchor06-fast", wider_turns, 4, false,
     {.finalists = 8, .inner_width = 6, .durable_access_weight = 0.60, .flat_seen = true, .early_tempo_weight = 1.5}},
    {"wide-tempo-anchor-phased", wider_turns, 4, false,
     {.finalists = 8, .inner_width = 6, .durable_access_weight = 0.30, .durable_access_late_weight = 0.60,
      .flat_seen = true, .early_tempo_weight = 1.5}},
    {"wide-tempo-anchor-depth6-fast", wider_turns, 6, false,
     {.finalists = 8, .inner_width = 6, .cache_bounds = true, .durable_access_weight = 0.30,
      .flat_seen = true, .early_tempo_weight = 1.5}},
    {"wide-tempo-anchor06-depth6-fast", wider_turns, 6, false,
     {.finalists = 8, .inner_width = 6, .cache_bounds = true, .durable_access_weight = 0.60,
      .flat_seen = true, .early_tempo_weight = 1.5}},
    {"wide-tempo-anchor-phased-depth6", phased_widths, phased_depth, false, phased_options},
    {"opening-wide", phased_widths, phased_depth, false, [] {
        auto options = phased_options;
        options.wider_opening = true;
        return options;
    }()},
    {"opening-area", phased_widths, phased_depth, false, opening_area_options},
    {"opening-wide-area", phased_widths, phased_depth, false, opening_wide_area_options},
    {"first-contact-eval", phased_widths, phased_depth, false, virus_war::pilot::hybrid_detail::first_contact_eval_options},
    {"first-contact-tactics", phased_widths, phased_depth, false, virus_war::pilot::hybrid_detail::first_contact_tactics_options},
    {"first-contact", phased_widths, phased_depth, false, virus_war::pilot::hybrid_detail::first_contact_options},
    {"frontier-25", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::first_contact_eval_options;
        options.frontier_growth = 0.25;
        return options;
    }()},
    {"frontier-50", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::first_contact_eval_options;
        options.frontier_growth = 0.50;
        return options;
    }()},
    {"frontier-order", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::first_contact_eval_options;
        options.frontier_ordering = 0.25;
        return options;
    }()},
    {"partial-root", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::first_contact_eval_options;
        options.retain_partial_root = true;
        return options;
    }()},
    {"cached-reach", phased_widths, phased_depth, false, virus_war::pilot::hybrid_detail::cached_reach_options},
    {"opening-wide-prefix", phased_widths, phased_depth, false, [] {
        auto widths = standard_opening_widths;
        widths.search.root = 224;
        return opening_width_options(widths);
    }()},
    {"opening-wide-pool", phased_widths, phased_depth, false, [] {
        auto widths = standard_opening_widths;
        widths.search.turns = 96;
        return opening_width_options(widths);
    }()},
    {"opening-wide-finalists", phased_widths, phased_depth, false,
     opening_width_options({standard_opening_widths.search, 18, 24, phased_options.inner_width})},
    {"opening-wide-combined", phased_widths, phased_depth, false,
     virus_war::pilot::hybrid_detail::opening_wide_combined_options},
    {"opening-adaptive-replies", phased_widths, phased_depth, false,
     virus_war::pilot::hybrid_detail::opening_adaptive_replies_options},
    {"opening-chain-check", phased_widths, phased_depth, false,
     virus_war::pilot::hybrid_detail::opening_chain_check_options},
    {"opening-quiet-threats", phased_widths, phased_depth, false,
     virus_war::pilot::hybrid_detail::opening_quiet_threat_options},
    {"opening-quiet-and-chain", phased_widths, phased_depth, false,
     virus_war::pilot::hybrid_detail::opening_quiet_chain_options},
    {"opening-exact-captures", phased_widths, phased_depth, false,
     virus_war::pilot::hybrid_detail::opening_exact_capture_options},
    {"opening-width-reference", phased_widths, phased_depth, false,
     opening_width_options({{288, 128, 64, 18}, 24, 32, 8})},
    {.name = "rechecked-width", .recheck_width = true},
    {"quiet-spread", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::cached_reach_options;
        options.include_quiet_spread = true;
        return options;
    }()},
    {"quiet-replies", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::cached_reach_options;
        options.expand_quiet_replies = true;
        return options;
    }()},
    {"balanced-first-capture", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::cached_reach_options;
        options.include_balanced_first_capture = true;
        return options;
    }()},
    {"verified-contact-replies", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::cached_reach_options;
        options.verify_opening_replies = true;
        return options;
    }()},
    {"multi-anchor", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::cached_reach_options;
        options.joint_anchor_safety = true;
        return options;
    }()},
    {"parallel-rank", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::first_contact_eval_options;
        options.root_workers = 4;
        options.rank_candidates = virus_war::pilot::hybrid_detail::rank_candidates_parallel;
        return options;
    }()},
    {"parallel-wide", {176, 40, 56, 16}, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::first_contact_eval_options;
        options.root_workers = 4;
        options.rank_candidates = virus_war::pilot::hybrid_detail::rank_candidates_parallel;
        return options;
    }()},
    {"parallel-finalists", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::first_contact_eval_options;
        options.root_workers = 4;
        options.deepen_finalists = virus_war::pilot::hybrid_detail::deepen_parallel;
        return options;
    }()},
    {"cached-parallel", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::cached_reach_options;
        options.root_workers = 4;
        options.deepen_finalists = virus_war::pilot::hybrid_detail::deepen_parallel;
        return options;
    }()},
    {"cached-parallel-gated", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::cached_reach_options;
        options.root_workers = 4;
        options.deepen_finalists = virus_war::pilot::hybrid_detail::deepen_parallel_gated;
        return options;
    }()},
    {"capture-quiescence", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::first_contact_eval_options;
        options.capture_quiescence = true;
        return options;
    }()},
    {"chain-cut-replies", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::first_contact_eval_options;
        options.defend_chain_replies = true;
        return options;
    }()},
    {"guarded-chains", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::first_contact_eval_options;
        options.include_safe_root = true;
        options.include_root_anchor = true;
        options.defend_chain_replies = true;
        return options;
    }()},
    {"chain-loss-cost", phased_widths, phased_depth, false, [] {
        auto options = virus_war::pilot::hybrid_detail::first_contact_eval_options;
        options.include_safe_root = true;
        options.include_root_anchor = true;
        options.defend_chain_replies = true;
        options.chain_loss_weight = 0.55;
        return options;
    }()},
    {.name = "bounded-endgame", .widths = phased_widths, .depth = phased_depth,
     .deepening = virus_war::pilot::hybrid_detail::first_contact_eval_options, .endgame_gate = 28,
     .endgame_budget_ms = 50, .endgame_mode = virus_war::pilot::EndgameMode::bounds},
    {.name = "legacy-endgame-28", .widths = phased_widths, .depth = phased_depth,
     .deepening = virus_war::pilot::hybrid_detail::first_contact_eval_options, .endgame_gate = 28,
     .endgame_budget_ms = 50},
    {.name = "pressure-endgame", .widths = phased_widths, .depth = phased_depth,
     .deepening = virus_war::pilot::hybrid_detail::first_contact_eval_options, .endgame_gate = 28,
     .endgame_budget_ms = 50, .endgame_mode = virus_war::pilot::EndgameMode::bounds, .endgame_pressure_gate = true},
    {.name = "draw-win-proof", .widths = phased_widths, .depth = phased_depth,
     .deepening = virus_war::pilot::hybrid_detail::first_contact_eval_options,
     .endgame_budget_ms = 45, .endgame_mode = virus_war::pilot::EndgameMode::bounds, .win_after_pass = true},
    {"opening-safety", phased_widths, phased_depth, false, [] {
        auto options = phased_options;
        options.opening_risk_weight = 1.5;
        return options;
    }()},
    {"wide-space12", wider_turns, 4, false,
     {.finalists = 8, .inner_width = 6, .flat_seen = true, .space_weight = 0.12}},
    {"wide-material15", wider_turns, 4, false,
     {.finalists = 8, .inner_width = 6, .flat_seen = true, .material_weight = 0.15}},
    {"wide-fortress-bound", wider_turns, 4, false,
     {.finalists = 8, .inner_width = 6, .flat_seen = true, .fortress_bound = true}},
    {.name = "staged", .widths = very_wide_turns, .depth = 6,
     .deepening = {.finalists = 12, .inner_width = 8, .cache_bounds = true, .flat_seen = true}, .staged = true},
    {"wide-deep8", wider_turns, 8, false, {.finalists = 8, .inner_width = 6}},
    {"wide-deep8-cache", wider_turns, 8, false, {.finalists = 8, .inner_width = 6, .cache_bounds = true}},
    {.name = "wide-exact", .widths = wider_turns, .deepening = {.finalists = 8, .inner_width = 6},
     .endgame_gate = 14},
    {.name = "web-hybrid", .web_hybrid = true},
    {.name = "mcts", .mcts_mode = 0},
    {.name = "mcts-alt", .mcts_mode = 1},
    {.name = "mcts-action", .mcts_mode = 2},
    {.name = "mcts-tactical", .mcts_mode = 3},
};

struct Options {
    std::filesystem::path starts;
    std::filesystem::path out;
    unsigned budget_ms = 25;
    unsigned budget_b_ms = 0;
    unsigned workers = 4;
    unsigned seed = 42;
    unsigned depth_a = 0;
    unsigned depth_b = 4;
    unsigned width_b = 4;
    Widths control_widths = wider_reply;
    const ExperimentPolicy* experiment_a = nullptr;
    const ExperimentPolicy* experiment_b = nullptr;
    bool identical = false;
    bool alpha_beta = false;
    bool hybrid = false;
    bool resilient_eval = false;
    bool resilient_depth = false;
    bool resilient_width = false;
    bool adaptive_replies = false;

    bool compares_hybrids() const { return resilient_eval || resilient_depth || resilient_width || adaptive_replies; }
};

struct Start {
    std::string id;
    std::string family;
    Game position;
};

struct Stats {
    std::vector<std::int64_t> durations_us;
    std::vector<std::uint64_t> depth_counts = std::vector<std::uint64_t>(max_arena_depth + 1);
    std::uint64_t nodes = 0;
    std::uint64_t cutoffs = 0;
    std::uint64_t changed_after_reply = 0;
    std::uint64_t tactical_replies = 0;
    std::uint64_t diverse_replies = 0;
    std::uint64_t turns_with_tactical_replies = 0;
    std::uint64_t turns_with_diverse_replies = 0;
    std::uint64_t completed_chain_rechecks = 0;
    std::uint64_t changed_after_chain_rechecks = 0;
    std::array<std::uint64_t, max_arena_depth + 1> first_capture_depths{};
    std::uint64_t exact_capture_nodes = 0;
    std::uint64_t exact_capture_outcomes = 0;
    std::uint64_t changed_after_first_capture_checks = 0;
    std::uint64_t overruns = 0;
    std::uint64_t overruns_1ms = 0;
    std::uint64_t endgame_attempts = 0;
    std::uint64_t endgame_proofs = 0;
    std::uint64_t partial_roots = 0;
    std::uint64_t wider_rechecks = 0;

    void record(Clock::duration elapsed, Clock::duration budget, const virus_war::pilot::Decision& decision,
                bool track_depth) {
        durations_us.push_back(std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count());
        if (track_depth) {
            if (decision.depth >= depth_counts.size()) depth_counts.resize(decision.depth + 1);
            ++depth_counts[decision.depth];
        }
        nodes += decision.nodes;
        cutoffs += decision.cutoff;
        changed_after_reply += decision.changed_after_reply;
        tactical_replies += decision.tactical_replies;
        diverse_replies += decision.diverse_replies;
        turns_with_tactical_replies += decision.tactical_replies != 0;
        turns_with_diverse_replies += decision.diverse_replies != 0;
        completed_chain_rechecks += decision.completed_chain_recheck;
        changed_after_chain_rechecks += decision.changed_after_chain_recheck;
        if (decision.attempted_first_capture_check) ++first_capture_depths.at(decision.first_capture_check_depth);
        exact_capture_nodes += decision.exact_capture_nodes;
        exact_capture_outcomes += decision.exact_capture_outcomes;
        changed_after_first_capture_checks += decision.changed_after_first_capture_check;
        overruns += elapsed > budget;
        overruns_1ms += elapsed > budget + std::chrono::milliseconds(1);
        endgame_attempts += decision.endgame_attempted;
        endgame_proofs += decision.endgame_proven;
        partial_roots += decision.used_partial_root;
        wider_rechecks += decision.used_wider_recheck;
    }

    void merge(const Stats& other) {
        durations_us.insert(durations_us.end(), other.durations_us.begin(), other.durations_us.end());
        if (other.depth_counts.size() > depth_counts.size()) depth_counts.resize(other.depth_counts.size());
        for (std::size_t depth = 0; depth < other.depth_counts.size(); ++depth) {
            depth_counts[depth] += other.depth_counts[depth];
        }
        nodes += other.nodes;
        cutoffs += other.cutoffs;
        changed_after_reply += other.changed_after_reply;
        tactical_replies += other.tactical_replies;
        diverse_replies += other.diverse_replies;
        turns_with_tactical_replies += other.turns_with_tactical_replies;
        turns_with_diverse_replies += other.turns_with_diverse_replies;
        completed_chain_rechecks += other.completed_chain_rechecks;
        changed_after_chain_rechecks += other.changed_after_chain_rechecks;
        for (std::size_t depth = 0; depth < first_capture_depths.size(); ++depth) {
            first_capture_depths[depth] += other.first_capture_depths[depth];
        }
        exact_capture_nodes += other.exact_capture_nodes;
        exact_capture_outcomes += other.exact_capture_outcomes;
        changed_after_first_capture_checks += other.changed_after_first_capture_checks;
        overruns += other.overruns;
        overruns_1ms += other.overruns_1ms;
        endgame_attempts += other.endgame_attempts;
        endgame_proofs += other.endgame_proofs;
        partial_roots += other.partial_roots;
        wider_rechecks += other.wider_rechecks;
    }
};

struct GameResult {
    std::vector<int> actions;
    std::vector<unsigned> depths;
    std::vector<std::int64_t> durations_us;
    int winner = 0;
    int fortress_at_turn = -1;
};

struct PairResult {
    GameResult b_x;
    GameResult b_o;
    Stats a;
    Stats b;
};

unsigned parse_unsigned(std::string_view text) {
    unsigned value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) {
        throw std::invalid_argument("Expected an unsigned integer, got " + std::string(text));
    }
    return value;
}

unsigned parse_range(std::string_view option, std::string_view text, unsigned min, unsigned max) {
    const auto value = parse_unsigned(text);
    if (value < min || value > max) {
        throw std::invalid_argument(std::string(option) + " must be between " + std::to_string(min) +
                                    " and " + std::to_string(max));
    }
    return value;
}

const ExperimentPolicy* parse_policy(std::string_view name) {
    for (const auto& policy : experiment_policies) {
        if (policy.name == name) return &policy;
    }
    std::string message = "Unknown experiment policy: " + std::string(name) + ". Available:";
    for (const auto& policy : experiment_policies) message += " " + std::string(policy.name);
    throw std::invalid_argument(message);
}

virus_war::pilot::Decision choose_experiment(const Game& position, Clock::time_point deadline,
                                            unsigned seed, const ExperimentPolicy& policy) {
    if (policy.web_hybrid) return virus_war::pilot::choose_hybrid(position, deadline, 42);
    if (policy.recheck_width) {
        bool used_wider = false;
        auto decision = virus_war::pilot::choose_rechecked_width(position, deadline, seed, &used_wider);
        decision.used_wider_recheck = used_wider;
        return decision;
    }
    if (policy.is_mcts()) {
        return virus_war::pilot::choose_mcts(position, deadline, seed, static_cast<unsigned>(policy.mcts_mode));
    }
    if (policy.staged) {
        const auto start = Clock::now();
        const auto first_deadline = start + std::min((deadline - start) * 2 / 5,
            Clock::duration(std::chrono::milliseconds(220)));
        auto quick = virus_war::pilot::choose_hybrid(position, first_deadline, seed, 4, true, wider_turns, false,
                                                    {.finalists = 8, .inner_width = 6, .flat_seen = true});
        if (position.outcome() || !position.legal_count() || virus_war::pilot::mutual_fortress(position)) return quick;
        Game quick_after = position;
        for (int index = 0; index < quick.size; ++index) quick_after.play(quick.actions[index]);
        if (quick_after.outcome() == position.turn() || Clock::now() >= deadline) return quick;

        auto deep = virus_war::pilot::choose_hybrid(position, deadline, seed, policy.depth, true,
                                                  policy.widths, policy.adaptive, policy.deepening);
        if (deep.depth >= quick.depth) {
            deep.nodes += quick.nodes;
            return deep;
        }
        quick.nodes += deep.nodes;
        quick.cutoff = deep.cutoff;
        return quick;
    }
    virus_war::pilot::EndgameResult endgame;
    const bool offered_draw = policy.win_after_pass && position.passed() && position.steps() == 0;
    if ((policy.endgame_gate || offered_draw) && position.legal_count() && !virus_war::pilot::mutual_fortress(position)) {
        auto gate = offered_draw ? 50u : policy.endgame_gate;
        if (policy.endgame_pressure_gate) {
            const int enemy = virus_war::detail::count(position.live_cells(3 - position.turn()));
            if (position.legal_count() <= 24 && enemy >= 4 && enemy <= 6 && 2 * position.capture_count() >= enemy) gate = 50;
        }
        const auto probe_deadline = std::min(deadline, Clock::now() + std::chrono::milliseconds(policy.endgame_budget_ms));
        endgame = virus_war::pilot::solve_endgame(position, probe_deadline, gate, policy.endgame_mode);
        if (offered_draw && endgame.outcome != position.turn()) endgame.decision.reset();
    }
    auto decision = endgame.decision ? *endgame.decision :
        virus_war::pilot::choose_hybrid(position, deadline, seed, policy.depth, true,
                                       policy.widths, policy.adaptive, policy.deepening);
    if (!endgame.decision) decision.nodes += endgame.nodes;
    decision.endgame_attempted = endgame.attempted;
    decision.endgame_proven = endgame.outcome != 0;
    return decision;
}

Options parse_options(int argc, char** argv) {
    Options options;
    bool alpha_beta_options_given = false;
    bool depth_b_given = false;
    bool control_replies_given = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view key(argv[i]);
        if (key == "--identical") {
            options.identical = true;
            continue;
        }
        if (key == "--alpha-beta") {
            options.alpha_beta = true;
            continue;
        }
        if (key == "--hybrid") {
            options.hybrid = true;
            continue;
        }
        if (key == "--resilient-eval") {
            options.resilient_eval = true;
            continue;
        }
        if (key == "--resilient-depth") {
            options.resilient_depth = true;
            continue;
        }
        if (key == "--resilient-width") {
            options.resilient_width = true;
            continue;
        }
        if (key == "--adaptive-replies") {
            options.adaptive_replies = true;
            continue;
        }
        if (++i == argc) throw std::invalid_argument("Option requires a value: " + std::string(key));
        const std::string_view value(argv[i]);
        if (key == "--starts") options.starts = value;
        else if (key == "--out") options.out = value;
        else if (key == "--budget-ms") options.budget_ms = parse_unsigned(value);
        else if (key == "--budget-b-ms") {
            options.budget_b_ms = parse_unsigned(value);
            if (!options.budget_b_ms) throw std::invalid_argument("--budget-b-ms must be positive");
        } else if (key == "--depth-a") {
            options.depth_a = parse_range(key, value, 1, max_arena_depth);
            alpha_beta_options_given = true;
        } else if (key == "--depth-b") {
            options.depth_b = parse_range(key, value, 1, max_arena_depth);
            depth_b_given = true;
        } else if (key == "--width-b") {
            options.width_b = parse_range(key, value, 2, 32);
            alpha_beta_options_given = true;
        } else if (key == "--control-replies") {
            options.control_widths.replies = parse_range(key, value, 1, wider_reply.reply);
            control_replies_given = true;
        } else if (key == "--experiment-a") options.experiment_a = parse_policy(value);
        else if (key == "--experiment-b") options.experiment_b = parse_policy(value);
        else if (key == "--workers") options.workers = parse_unsigned(value);
        else if (key == "--seed") options.seed = parse_unsigned(value);
        else throw std::invalid_argument("Unknown option: " + std::string(key));
    }
    if (options.starts.empty() || options.out.empty() || !options.budget_ms || !options.workers) {
        throw std::invalid_argument("Use --starts and --out with positive --budget-ms and --workers");
    }
    const int legacy_modes = options.identical + options.alpha_beta + options.hybrid + options.resilient_eval +
                             options.resilient_depth + options.resilient_width + options.adaptive_replies;
    if (legacy_modes > 1) {
        throw std::invalid_argument("Choose at most one of --identical, --alpha-beta, --hybrid, "
                                    "--resilient-eval, --resilient-depth, --resilient-width, and --adaptive-replies");
    }
    if ((options.experiment_a == nullptr) != (options.experiment_b == nullptr)) {
        throw std::invalid_argument("Use --experiment-a and --experiment-b together");
    }
    if (options.experiment_a && legacy_modes) {
        throw std::invalid_argument("Experiment policies cannot be combined with legacy match modes");
    }
    if (alpha_beta_options_given && !options.alpha_beta) {
        throw std::invalid_argument("--depth-a and --width-b require --alpha-beta");
    }
    if (control_replies_given && !options.adaptive_replies) {
        throw std::invalid_argument("--control-replies requires --adaptive-replies");
    }
    const bool hybrid_search = options.hybrid || options.compares_hybrids();
    if (depth_b_given && !options.alpha_beta && !hybrid_search) {
        throw std::invalid_argument("--depth-b requires --alpha-beta or a hybrid mode");
    }
    if (hybrid_search && !options.resilient_depth && (options.depth_b < 2 || options.depth_b > 4)) {
        throw std::invalid_argument("--depth-b must be between 2 and 4 for hybrid search");
    }
    if (options.resilient_depth) {
        if (!depth_b_given) options.depth_b = 6;
        if (options.depth_b < 5) throw std::invalid_argument("--depth-b must be between 5 and 8 with --resilient-depth");
    }
    return options;
}

std::vector<Start> read_starts(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("Cannot open starts file: " + path.string());
    std::vector<Start> starts;
    std::unordered_set<std::string> ids;
    std::string line;
    std::size_t line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        if (line_number == 1 && line.starts_with("\xef\xbb\xbf")) line.erase(0, 3);
        if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
        std::istringstream row(line);
        Start start;
        int turn = 0, steps = 0, passed = 0;
        std::array<int, virus_war::cell_count> board;
        auto invalid = [&] { return std::runtime_error("Invalid start at line " + std::to_string(line_number)); };
        if (!(row >> start.id >> start.family >> turn >> steps >> passed)) throw invalid();
        for (int& value : board) if (!(row >> value)) throw invalid();
        std::string extra;
        if ((row >> extra) || steps < 0 || steps >= 3 || passed < 0 || passed > 1 || (passed && steps) ||
            !start.position.reset(board.data(), turn, steps, passed != 0, 0) ||
            (steps && !start.position.legal_count())) {
            throw invalid();
        }
        if (!ids.insert(start.id).second) throw std::runtime_error("Duplicate start ID: " + start.id);
        starts.push_back(std::move(start));
    }
    if (!input.eof()) throw std::runtime_error("Cannot read starts file: " + path.string());
    if (starts.empty()) throw std::runtime_error("Starts file contains no games");
    return starts;
}

unsigned mixed_seed(unsigned value) {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
}

unsigned opening_seed(const Start& start, unsigned seed) {
    unsigned hash = 2166136261u;
    for (const unsigned char byte : start.id) {
        hash ^= byte;
        hash *= 16777619u;
    }
    return mixed_seed(hash ^ seed);
}

GameResult play_game(const Options& options, const Start& start, unsigned seed, int b_side, PairResult& pair) {
    Game position = start.position;
    GameResult result;
    unsigned player_seeds[] = {mixed_seed(seed ^ 0x38ef49ebu), mixed_seed(seed ^ 0x94d049bbu)};
    int turn_number = 0;
    auto illegal = [&](const char* problem) {
        return std::runtime_error(start.id + " (B as " + (b_side == 1 ? 'X' : 'O') + ", after " +
                                  std::to_string(result.actions.size()) + " actions): " + problem);
    };

    while (!position.outcome()) {
        if (options.experiment_a && result.fortress_at_turn < 0 && virus_war::pilot::mutual_fortress(position)) {
            result.fortress_at_turn = turn_number;
        }
        // Each of 100 cells can be placed and captured once. Passes must be
        // separated by board actions, except for the pair that ends a draw.
        if (result.actions.size() >= 4 * virus_war::cell_count + 2) throw illegal("Exceeded action bound");
        const int side = position.turn();
        const bool is_b = side == b_side;
        const auto budget = std::chrono::milliseconds(is_b && options.budget_b_ms ? options.budget_b_ms : options.budget_ms);
        auto& player_seed = player_seeds[side - 1];
        player_seed += 0x9e3779b9u;
        const unsigned turn_seed = mixed_seed(player_seed);
        const unsigned alpha_beta_depth = is_b ? options.depth_b : options.depth_a;
        const bool use_alpha_beta = options.alpha_beta && alpha_beta_depth != 0;
        const bool use_hybrid = options.compares_hybrids() || (options.hybrid && is_b);
        const auto* experiment = is_b ? options.experiment_b : options.experiment_a;
        const auto started = Clock::now();
        const auto deadline = started + budget;
        virus_war::pilot::Decision decision;
        if (experiment) {
            decision = choose_experiment(position, deadline, turn_seed, *experiment);
        } else if (use_hybrid) {
            const unsigned depth = options.resilient_depth && !is_b ? 4 : options.depth_b;
            const bool resilient = options.resilient_depth || options.resilient_width || options.adaptive_replies ||
                                   (options.resilient_eval && is_b);
            if (options.adaptive_replies || (options.resilient_width && is_b)) {
                const auto widths = is_b ? wider_reply : options.control_widths;
                decision = virus_war::pilot::choose_hybrid(position, deadline, turn_seed, depth, resilient, widths,
                                                           options.adaptive_replies && is_b);
            } else {
                decision = virus_war::pilot::choose_hybrid(position, deadline, turn_seed, depth, resilient);
            }
        } else if (use_alpha_beta) {
            decision = virus_war::pilot::choose_alpha_beta(position, deadline, turn_seed, alpha_beta_depth,
                                                           options.width_b);
        } else {
            const bool see_reply = options.alpha_beta || options.hybrid || (is_b && !options.identical);
            decision = virus_war::pilot::choose_turn(position, see_reply, deadline, turn_seed);
        }
        if (decision.size < 1 || decision.size > static_cast<int>(decision.actions.size())) {
            throw illegal("Empty or oversized turn");
        }
        for (int index = 0; index < decision.size; ++index) {
            if (position.turn() != side || position.outcome() || !position.play(decision.actions[index])) {
                throw illegal("Illegal action or action after the turn ended");
            }
        }
        if (!position.outcome() && position.turn() == side) throw illegal("Incomplete turn");
        const auto elapsed = Clock::now() - started;
        auto& stats = is_b ? pair.b : pair.a;
        stats.record(elapsed, budget, decision, experiment || use_alpha_beta || use_hybrid);
        if (options.experiment_a) {
            result.depths.push_back(decision.depth);
            result.durations_us.push_back(stats.durations_us.back());
        }
        result.actions.insert(result.actions.end(), decision.actions.begin(), decision.actions.begin() + decision.size);
        ++turn_number;
    }
    result.winner = position.outcome();
    return result;
}

void write_stats(std::ostream& out, const Stats& stats, bool include_durations, bool include_hybrid,
                 bool include_adaptive, bool include_mcts) {
    auto ordered = stats.durations_us;
    std::sort(ordered.begin(), ordered.end());
    auto percentile_ms = [&](std::size_t percent) {
        return ordered.empty() ? 0.0 : static_cast<double>(ordered[(ordered.size() * percent + 99) / 100 - 1]) / 1000;
    };
    const auto total_us = std::accumulate(ordered.begin(), ordered.end(), std::int64_t{0});
    const double mean_ms = ordered.empty() ? 0.0 : static_cast<double>(total_us) / static_cast<double>(ordered.size()) / 1000;
    out << "{\"turns\":" << ordered.size() << ",\"cutoffs\":" << stats.cutoffs
        << ",\"overruns\":" << stats.overruns << ",\"overruns_1ms\":" << stats.overruns_1ms
        << ",\"nodes\":" << stats.nodes << ",\"mean_ms\":" << mean_ms
        << ",\"p50_ms\":" << percentile_ms(50) << ",\"p95_ms\":" << percentile_ms(95)
        << ",\"max_ms\":" << percentile_ms(100);
    if (std::ranges::any_of(stats.depth_counts, [](std::uint64_t count) { return count > 0; })) {
        out << ",\"depth_counts\":[";
        for (std::size_t depth = 0; depth < stats.depth_counts.size(); ++depth) {
            if (depth) out << ',';
            out << stats.depth_counts[depth];
        }
        out << ']';
    }
    if (include_mcts) out << ",\"depth_measure\":\"deepest_sampled_turn\"";
    if (include_hybrid) out << ",\"changed_after_reply\":" << stats.changed_after_reply;
    if (stats.endgame_attempts) {
        out << ",\"endgame_attempts\":" << stats.endgame_attempts << ",\"endgame_proofs\":" << stats.endgame_proofs;
    }
    if (stats.partial_roots) out << ",\"partial_roots\":" << stats.partial_roots;
    if (stats.wider_rechecks) out << ",\"wider_rechecks\":" << stats.wider_rechecks;
    if (include_adaptive) {
        out << ",\"tactical_replies\":" << stats.tactical_replies << ",\"diverse_replies\":" << stats.diverse_replies
            << ",\"turns_with_tactical_replies\":" << stats.turns_with_tactical_replies
            << ",\"turns_with_diverse_replies\":" << stats.turns_with_diverse_replies
            << ",\"completed_chain_rechecks\":" << stats.completed_chain_rechecks
            << ",\"changed_after_chain_rechecks\":" << stats.changed_after_chain_rechecks;
    }
    if (std::ranges::any_of(stats.first_capture_depths, [](auto count) { return count != 0; })) {
        out << ",\"first_capture_depths\":[";
        for (std::size_t depth = 0; depth < stats.first_capture_depths.size(); ++depth) {
            if (depth) out << ',';
            out << stats.first_capture_depths[depth];
        }
        out << "],\"exact_capture_nodes\":" << stats.exact_capture_nodes
            << ",\"exact_capture_outcomes\":" << stats.exact_capture_outcomes
            << ",\"changed_after_first_capture_checks\":" << stats.changed_after_first_capture_checks;
    }
    if (include_durations) {
        out << ",\"durations_us\":[";
        for (std::size_t i = 0; i < stats.durations_us.size(); ++i) {
            if (i) out << ',';
            out << stats.durations_us[i];
        }
        out << ']';
    }
    out << '}';
}

void write_match_stats(std::ostream& out, const Stats& stats, const Options& options, bool is_b, bool include_durations) {
    const auto* experiment = is_b ? options.experiment_b : options.experiment_a;
    const bool mcts = experiment && experiment->is_mcts();
    const bool hybrid = (experiment && !mcts) || options.compares_hybrids() || (is_b && options.hybrid);
    const bool adaptive = experiment ? experiment->adaptive || experiment->deepening.tactical_inner ||
        experiment->deepening.capture_quiescence || experiment->deepening.defend_chain_replies ||
        experiment->deepening.reply_verification != virus_war::pilot::hybrid_detail::ReplyVerification::none :
        is_b && options.adaptive_replies;
    write_stats(out, stats, include_durations, hybrid, adaptive, mcts);
}

void write_game(std::ostream& out, const GameResult& game) {
    out << "{\"fortress_at_turn\":" << game.fortress_at_turn << ",\"actions\":[";
    for (std::size_t index = 0; index < game.actions.size(); ++index) {
        if (index) out << ',';
        out << game.actions[index];
    }
    out << "],\"depths\":[";
    for (std::size_t index = 0; index < game.depths.size(); ++index) {
        if (index) out << ',';
        out << game.depths[index];
    }
    out << "],\"durations_us\":[";
    for (std::size_t index = 0; index < game.durations_us.size(); ++index) {
        if (index) out << ',';
        out << game.durations_us[index];
    }
    out << "]}";
}

std::string pair_json(const Start& start, const PairResult& pair, const Options& options) {
    std::ostringstream out;
    out << std::setprecision(9) << std::boolalpha << "{\"id\":" << std::quoted(start.id)
        << ",\"family\":" << std::quoted(start.family) << ",\"winner_b_x\":" << pair.b_x.winner
        << ",\"winner_b_o\":" << pair.b_o.winner << ",\"same_path\":" << (pair.b_x.actions == pair.b_o.actions);
    if (options.experiment_a) {
        out << ",\"game_b_x\":";
        write_game(out, pair.b_x);
        out << ",\"game_b_o\":";
        write_game(out, pair.b_o);
    }
    out << ",\"a\":";
    write_match_stats(out, pair.a, options, false, true);
    out << ",\"b\":";
    write_match_stats(out, pair.b, options, true, true);
    out << "}\n";
    return out.str();
}

std::vector<PairResult> run(const Options& options, const std::vector<Start>& starts, std::size_t worker_count) {
    if (std::filesystem::exists(options.out) && std::filesystem::equivalent(options.starts, options.out)) {
        throw std::invalid_argument("--out must differ from --starts");
    }
    std::ofstream out(options.out);
    if (!out) throw std::runtime_error("Cannot open output: " + options.out.string());
    out.exceptions(std::ios::failbit | std::ios::badbit);
    std::vector<PairResult> results(starts.size());
    std::atomic<std::size_t> next{0};
    std::atomic<bool> stop{false};
    std::mutex output_mutex;
    std::exception_ptr failure;
    {
        std::vector<std::jthread> workers;
        workers.reserve(worker_count);
        for (std::size_t worker = 0; worker < worker_count; ++worker) {
            workers.emplace_back([&] {
                try {
                    while (!stop.load(std::memory_order_relaxed)) {
                        const std::size_t index = next.fetch_add(1, std::memory_order_relaxed);
                        if (index >= starts.size()) break;
                        const Start& start = starts[index];
                        const unsigned seed = opening_seed(start, options.seed);
                        PairResult pair;
                        const int first_side = (seed & 1u) ? 1 : 2;
                        for (const int b_side : {first_side, 3 - first_side}) {
                            (b_side == 1 ? pair.b_x : pair.b_o) = play_game(options, start, seed, b_side, pair);
                        }
                        const auto line = pair_json(start, pair, options);
                        {
                            const std::lock_guard lock(output_mutex);
                            out << line << std::flush;
                        }
                        results[index] = std::move(pair);
                    }
                } catch (...) {
                    stop.store(true, std::memory_order_relaxed);
                    const std::lock_guard lock(output_mutex);
                    if (!failure) failure = std::current_exception();
                }
            });
        }
    }
    if (failure) std::rethrow_exception(failure);
    return results;
}

void write_summary(const Options& options, std::size_t worker_count, double seconds,
                   const std::vector<PairResult>& results) {
    std::size_t wins = 0, draws = 0, same_paths = 0;
    Stats a, b;
    for (const PairResult& pair : results) {
        wins += (pair.b_x.winner == 1) + (pair.b_o.winner == 2);
        draws += (pair.b_x.winner == virus_war::draw) + (pair.b_o.winner == virus_war::draw);
        same_paths += pair.b_x.actions == pair.b_o.actions;
        a.merge(pair.a);
        b.merge(pair.b);
    }
    const auto games = 2 * results.size();
    std::cout << std::setprecision(9) << std::boolalpha << "{\"pairs\":" << results.size() << ",\"games\":" << games
              << ",\"b_wins\":" << wins << ",\"b_draws\":" << draws << ",\"b_losses\":" << (games - wins - draws)
              << ",\"same_paths\":" << same_paths << ",\"budget_ms\":" << options.budget_ms
              << ",\"budget_b_ms\":" << (options.budget_b_ms ? options.budget_b_ms : options.budget_ms)
              << ",\"workers\":" << worker_count << ",\"seed\":" << options.seed << ",\"identical\":" << options.identical;
    if (options.experiment_a) {
        std::cout << ",\"experiment_a\":" << std::quoted(options.experiment_a->name)
                  << ",\"experiment_b\":" << std::quoted(options.experiment_b->name);
    }
    if (options.alpha_beta) {
        std::cout << ",\"alpha_beta\":true,\"depth_b\":" << options.depth_b << ",\"width_b\":" << options.width_b;
        if (options.depth_a) std::cout << ",\"depth_a\":" << options.depth_a;
    }
    if (options.hybrid) std::cout << ",\"hybrid\":true,\"depth_b\":" << options.depth_b;
    if (options.resilient_eval) {
        std::cout << ",\"resilient_eval\":true,\"depth_a\":" << options.depth_b << ",\"depth_b\":" << options.depth_b;
    }
    if (options.resilient_depth) {
        std::cout << ",\"resilient_depth\":true,\"depth_a\":4,\"depth_b\":" << options.depth_b;
    }
    if (options.resilient_width) {
        std::cout << ",\"resilient_width\":true,\"depth_a\":" << options.depth_b << ",\"depth_b\":" << options.depth_b
                  << ",\"reply_width_b\":" << wider_reply.reply << ",\"reply_shortlist_b\":" << wider_reply.replies;
    }
    if (options.adaptive_replies) {
        std::cout << ",\"adaptive_replies\":true,\"depth_a\":" << options.depth_b << ",\"depth_b\":" << options.depth_b
                  << ",\"reply_width_a\":" << options.control_widths.reply
                  << ",\"reply_shortlist_a\":" << options.control_widths.replies
                  << ",\"reply_width_b\":" << wider_reply.reply << ",\"reply_shortlist_b\":" << wider_reply.replies;
    }
    std::cout << ",\"seconds\":" << seconds << ",\"a\":";
    write_match_stats(std::cout, a, options, false, false);
    std::cout << ",\"b\":";
    write_match_stats(std::cout, b, options, true, false);
    std::cout << "}\n";
}
} // namespace

int main(int argc, char** argv) {
    try {
        const auto options = parse_options(argc, argv);
        const auto starts = read_starts(options.starts);
        const auto worker_count = std::min<std::size_t>(options.workers, starts.size());
        const auto started = Clock::now();
        const auto results = run(options, starts, worker_count);
        const double seconds = std::chrono::duration<double>(Clock::now() - started).count();
        write_summary(options, worker_count, seconds, results);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

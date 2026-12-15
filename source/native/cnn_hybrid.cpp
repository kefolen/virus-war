#include "cnn_candidates.hpp"
#include "hybrid_search.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <new>

namespace {
using namespace virus_war;
using namespace virus_war::cnn;
using pilot::hybrid_detail::cached_reach_options;
using pilot::hybrid_detail::opening_adaptive_replies_options;
using pilot::hybrid_detail::opening_exact_capture_options;
using pilot::hybrid_detail::opening_wide_combined_options;
using pilot::hybrid_detail::phased_depth;
using pilot::hybrid_detail::phased_widths;
using training::Record;

enum class SearchProfile { hybrid, alpha_beta, opening_wide_combined, opening_wide_combined_adaptive, opening_exact_captures };

int play_search_turn(Match* match, unsigned budget_ms, unsigned seed, SearchProfile profile) {
    if (!match || match->offer_count || match->position.outcome() || !budget_ms) return 0;
    try {
        const int actor = match->position.turn();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(budget_ms);
        const auto* options = &cached_reach_options;
        if (profile == SearchProfile::opening_wide_combined) options = &opening_wide_combined_options;
        else if (profile == SearchProfile::opening_wide_combined_adaptive) options = &opening_adaptive_replies_options;
        else if (profile == SearchProfile::opening_exact_captures) options = &opening_exact_capture_options;
        const auto result = profile == SearchProfile::hybrid
            ? pilot::choose_hybrid(match->position, deadline, seed)
            : pilot::choose_hybrid(match->position, deadline, seed, phased_depth, true, phased_widths, false, *options);
        if (result.size < 1 || result.size > static_cast<int>(result.actions.size()) ||
            match->action_count + result.size > max_actions) return 0;

        Game after = match->position;
        for (int i = 0; i < result.size; ++i) {
            if (after.turn() != actor || !after.play(result.actions[i])) return 0;
        }
        if (!after.outcome() && after.turn() == actor) return 0;
        match->position = after;
        std::copy_n(result.actions.begin(), result.size, match->history.begin() + match->action_count);
        match->action_count += result.size;
        return 1;
    } catch (...) {
        return 0;
    }
}
} // namespace

extern "C" __declspec(dllexport) Match* duel_create(const std::int8_t* board, const std::uint8_t* context) {
    Match match;
    if (!reset_position(match.position, board, context)) return nullptr;
    return new (std::nothrow) Match(match);
}

extern "C" __declspec(dllexport) void duel_destroy(Match* match) { delete match; }

extern "C" __declspec(dllexport) int duel_turn(const Match* match) {
    return match ? match->position.turn() : -1;
}

extern "C" __declspec(dllexport) int duel_outcome(const Match* match) {
    return match ? match->position.outcome() : -1;
}

extern "C" __declspec(dllexport) int duel_hybrid(Match* match, unsigned budget_ms, unsigned seed) {
    return play_search_turn(match, budget_ms, seed, SearchProfile::hybrid);
}

extern "C" __declspec(dllexport) int duel_alpha_beta(Match* match, unsigned budget_ms, unsigned seed) {
    return play_search_turn(match, budget_ms, seed, SearchProfile::alpha_beta);
}

extern "C" __declspec(dllexport) int duel_opening_wide_combined(Match* match, unsigned budget_ms, unsigned seed) {
    return play_search_turn(match, budget_ms, seed, SearchProfile::opening_wide_combined);
}

extern "C" __declspec(dllexport) int duel_opening_wide_combined_adaptive(Match* match, unsigned budget_ms, unsigned seed) {
    return play_search_turn(match, budget_ms, seed, SearchProfile::opening_wide_combined_adaptive);
}

extern "C" __declspec(dllexport) int duel_opening_exact_captures(Match* match, unsigned budget_ms, unsigned seed) {
    return play_search_turn(match, budget_ms, seed, SearchProfile::opening_exact_captures);
}

extern "C" __declspec(dllexport) int duel_prepare(Match* match, Record* records, int* actions,
    float* signs, float* exact, int shortlist) {
    if (!match || !records || !actions || !signs || !exact || shortlist < 1 || shortlist > max_shortlist ||
        match->offer_count || match->position.outcome()) return -1;

    const int actor = match->position.turn();
    std::array<Candidate, max_shortlist> candidates;
    const int count = make_shortlist(match->position, shortlist, candidates);
    if (!count) return -1;
    if (can_skip_prediction(candidates[0], count, actor)) return match->play(candidates[0].action) ? 0 : -1;

    for (int i = 0; i < count; ++i) {
        const auto& move = candidates[i];
        match->offered[i] = actions[i] = move.action;
        encode_candidate(move, actor, records[i], signs[i], exact[i]);
    }
    match->offer_count = count;
    return count;
}

extern "C" __declspec(dllexport) int duel_apply(Match* match, int action) {
    if (!match || !match->offer_count) return 0;
    const auto end = match->offered.begin() + match->offer_count;
    if (std::find(match->offered.begin(), end, action) == end || !match->play(action)) return 0;
    match->offer_count = 0;
    return 1;
}

extern "C" __declspec(dllexport) int duel_history(const Match* match, std::int16_t* actions, int stride) {
    if (!match || !actions || stride < match->action_count) return -1;
    std::copy_n(match->history.begin(), match->action_count, actions);
    std::fill(actions + match->action_count, actions + stride, padding);
    return match->action_count;
}

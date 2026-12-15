#pragma once

#include "training_record.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>

namespace virus_war::cnn {

inline constexpr int max_shortlist = 16;
inline constexpr int max_actions = 4 * cell_count + 2;
inline constexpr std::int16_t padding = -2;

struct Match {
    Game position;
    std::array<std::int16_t, max_actions> history{};
    std::array<int, max_shortlist> offered{};
    int action_count = 0;
    int offer_count = 0;

    bool play(int action) {
        if (action_count == max_actions || !position.play(action)) return false;
        history[action_count++] = static_cast<std::int16_t>(action);
        return true;
    }
};

inline bool reset_position(Game& position, const std::int8_t* cells, const std::uint8_t* context) {
    if (!cells || !context || context[1] > 2 || context[2] > 1 || (context[1] && context[2])) return false;
    std::array<int, cell_count> board;
    std::copy_n(cells, cell_count, board.begin());
    return position.reset(board.data(), context[0], context[1], context[2] != 0, 0);
}

struct Candidate {
    Game position;
    int action;
    double score;
};

inline int make_shortlist(const Game& position, int limit, std::array<Candidate, max_shortlist>& candidates) {
    const int actor = position.turn();
    const int first = position.steps() == 0 ? -1 : 0;
    const int count = position.legal_count();
    int saved = 0;
    for (int rank = first; rank < count; ++rank) {
        const int action = rank < 0 ? pass : position.action_at(rank);
        Game after = position;
        if (!after.play(action)) continue;
        const double score = tuning::detail_eval::evaluate(after, actor, tuning::Weights{});
        if (saved == limit && score <= candidates[limit - 1].score) continue;
        int insert = std::min(saved, limit - 1);
        while (insert > 0 && score > candidates[insert - 1].score) {
            candidates[insert] = candidates[insert - 1];
            --insert;
        }
        candidates[insert] = {after, action, score};
        saved = std::min(saved + 1, limit);
    }
    return saved;
}

inline bool can_skip_prediction(const Candidate& best, int count, int actor) {
    return count == 1 || best.position.outcome() == actor;
}

inline void encode_candidate(const Candidate& move, int actor, training::Record& record,
                             float& sign, float& exact) {
    sign = move.position.turn() == actor ? 1.0f : -1.0f;
    const int outcome = move.position.outcome();
    if (outcome) {
        exact = outcome == draw ? 0.0f : outcome == actor ? 1.0f : -1.0f;
        record = {};
    } else {
        exact = std::numeric_limits<float>::quiet_NaN();
        record = training::make_record(move.position);
    }
}

} // namespace virus_war::cnn

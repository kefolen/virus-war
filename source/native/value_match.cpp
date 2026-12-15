#include "training_record.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstddef>
#include <limits>
#include <utility>
#include <vector>

namespace {
using namespace virus_war;
using training::Record;
using tuning::detail_eval::evaluate;
using tuning::detail_eval::next_random;

constexpr int max_shortlist = 16;
constexpr int no_action = -2;
constexpr int max_actions = 2 * (2 * cell_count) + 2;

struct Match {
    Game position;
    int model_side;
    int actions = 0;
    bool awaiting = false;
};

struct Session {
    std::vector<Match> matches;
    int shortlist;
    std::array<int, 3> result{};
};

unsigned random_rank(unsigned& rng, int count) {
    return static_cast<unsigned>((static_cast<std::uint64_t>(next_random(rng)) * count) >> 32);
}

Game make_opening(unsigned seed) {
    Game position;
    const unsigned turns = 2 + random_rank(seed, 7);
    for (unsigned turn = 0; turn < turns; ++turn) {
        const Game previous = position;
        do {
            const int count = position.legal_count();
            const int action = count ? position.action_at(random_rank(seed, count)) : pass;
            position.play(action);
            if (position.outcome()) return previous;
        } while (position.turn() == previous.turn());
    }
    return position;
}

struct Candidate {
    Game position;
    int action = pass;
    double score = -std::numeric_limits<double>::infinity();
};

int make_shortlist(const Game& position, int limit, std::array<Candidate, max_shortlist>& candidates) {
    const int side = position.turn();
    const int first = position.steps() == 0 ? -1 : 0;
    const int count = position.legal_count();
    const tuning::Weights weights;
    int saved = 0;
    for (int rank = first; rank < count; ++rank) {
        const int action = rank < 0 ? pass : position.action_at(rank);
        Game after = position;
        if (!after.play(action)) continue;
        const double score = evaluate(after, side, weights);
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

bool commit(Session& session, Match& match, int action) {
    if (++match.actions > max_actions || !match.position.play(action)) return false;
    const int result = match.position.outcome();
    if (result) {
        const int wdl = result == draw ? 1 : result == match.model_side ? 2 : 0;
        ++session.result[wdl];
    }
    return true;
}

} // namespace

extern "C" __declspec(dllexport) Session* value_match_create(int pairs, unsigned seed, int shortlist) {
    if (pairs < 1 || pairs > 32768 || shortlist < 1 || shortlist > max_shortlist) return nullptr;
    try {
        auto session = Session{{}, shortlist};
        session.matches.reserve(2 * pairs);
        for (int i = 0; i < pairs; ++i) {
            const Game start = make_opening(next_random(seed));
            session.matches.push_back({start, 1});
            session.matches.push_back({start, 2});
        }
        return new Session(std::move(session));
    } catch (...) {
        return nullptr;
    }
}

extern "C" __declspec(dllexport) void value_match_destroy(Session* session) { delete session; }

// For each game, run the manual player and forced actions until a model choice or a result.
// Rows for the same game are contiguous and in decreasing manual-score order.
extern "C" __declspec(dllexport) int value_match_prepare(Session* session, Record* records,
    int* games, int* actions, float* signs, float* exact, int capacity) {
    int rows = 0;
    std::array<Candidate, max_shortlist> candidates;
    for (std::size_t index = 0; index < session->matches.size(); ++index) {
        auto& match = session->matches[index];
        match.awaiting = false;
        while (!match.position.outcome()) {
            const bool model = match.position.turn() == match.model_side;
            const int count = make_shortlist(match.position, model ? session->shortlist : 1, candidates);
            if (!count) return -1;
            if (!model || count == 1 || candidates[0].position.outcome() == match.model_side) {
                if (!commit(*session, match, candidates[0].action)) return -1;
                continue;
            }
            if (rows + count > capacity) return -1;
            for (int candidate = 0; candidate < count; ++candidate, ++rows) {
                const auto& move = candidates[candidate];
                games[rows] = static_cast<int>(index);
                actions[rows] = move.action;
                signs[rows] = move.position.turn() == match.model_side ? 1.0f : -1.0f;
                if (const int outcome = move.position.outcome()) {
                    exact[rows] = outcome == draw ? 0.0f : outcome == match.model_side ? 1.0f : -1.0f;
                } else {
                    records[rows] = training::make_record(move.position);
                    exact[rows] = std::numeric_limits<float>::quiet_NaN();
                }
            }
            match.awaiting = true;
            break;
        }
    }
    return rows;
}

extern "C" __declspec(dllexport) int value_match_apply(Session* session, const int* choices) {
    for (std::size_t i = 0; i < session->matches.size(); ++i) {
        auto& match = session->matches[i];
        if (match.awaiting && (choices[i] == no_action || !commit(*session, match, choices[i]))) return 0;
        match.awaiting = false;
    }
    return 1;
}

extern "C" __declspec(dllexport) void value_match_result(const Session* session, int* result) {
    std::copy(session->result.begin(), session->result.end(), result);
}

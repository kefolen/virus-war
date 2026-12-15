#include "cnn_candidates.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>
#include <vector>

namespace {
using namespace virus_war;
using namespace virus_war::cnn;
using training::Record;

struct Session {
    std::vector<Match> matches;
    int shortlist;
};

} // namespace

extern "C" __declspec(dllexport) Session* mirror_create(int count, int shortlist,
    const std::int8_t* boards, const std::uint8_t* context) {
    if (count < 1 || count > 32768 || shortlist < 1 || shortlist > max_shortlist || !boards || !context) {
        return nullptr;
    }
    try {
        Session session{{}, shortlist};
        session.matches.reserve(count);
        for (int i = 0; i < count; ++i) {
            Match match;
            if (!reset_position(match.position, boards + i * cell_count, context + 3 * i)) {
                return nullptr;
            }
            session.matches.push_back(std::move(match));
        }
        return new Session(std::move(session));
    } catch (...) {
        return nullptr;
    }
}

extern "C" __declspec(dllexport) void mirror_destroy(Session* session) { delete session; }

extern "C" __declspec(dllexport) int mirror_prepare(Session* session, Record* records,
    int* games, int* actions, float* signs, float* exact, int capacity) {
    if (!session || !records || !games || !actions || !signs || !exact || capacity < 0 ||
        static_cast<std::size_t>(capacity) < session->matches.size() * session->shortlist) {
        return -1;
    }
    if (std::any_of(session->matches.begin(), session->matches.end(),
            [](const Match& match) { return match.offer_count != 0; })) return -1;

    int row = 0;
    std::array<Candidate, max_shortlist> candidates;
    for (std::size_t i = 0; i < session->matches.size(); ++i) {
        auto& match = session->matches[i];
        while (!match.position.outcome()) {
            const int actor = match.position.turn();
            const int count = make_shortlist(match.position, session->shortlist, candidates);
            if (!count) return -1;
            if (can_skip_prediction(candidates[0], count, actor)) {
                if (!match.play(candidates[0].action)) return -1;
                continue;
            }
            for (int j = 0; j < count; ++j, ++row) {
                const auto& move = candidates[j];
                match.offered[j] = actions[row] = move.action;
                games[row] = static_cast<int>(i);
                encode_candidate(move, actor, records[row], signs[row], exact[row]);
            }
            match.offer_count = count;
            break;
        }
    }
    return row;
}

extern "C" __declspec(dllexport) int mirror_apply(Session* session, const int* choices) {
    if (!session || !choices) return 0;
    for (std::size_t i = 0; i < session->matches.size(); ++i) {
        const auto& match = session->matches[i];
        const auto end = match.offered.begin() + match.offer_count;
        if (match.offer_count && std::find(match.offered.begin(), end, choices[i]) == end) return 0;
    }
    for (std::size_t i = 0; i < session->matches.size(); ++i) {
        auto& match = session->matches[i];
        if (match.offer_count && !match.play(choices[i])) return 0;
        match.offer_count = 0;
    }
    return 1;
}

extern "C" __declspec(dllexport) int mirror_history(const Session* session, std::int16_t* actions,
    int* counts, int* outcomes, int stride) {
    if (!session || !actions || !counts || !outcomes || stride < 0) return 0;
    for (const auto& match : session->matches) {
        if (match.action_count > stride) return 0;
    }
    for (std::size_t i = 0; i < session->matches.size(); ++i) {
        const auto& match = session->matches[i];
        auto* trace = actions + i * stride;
        counts[i] = match.action_count;
        outcomes[i] = match.position.outcome();
        std::copy_n(match.history.begin(), match.action_count, trace);
        std::fill(trace + match.action_count, trace + stride, padding);
    }
    return 1;
}

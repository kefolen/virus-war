#pragma once

#include <tuple>

#include "adaptive_replies.hpp"
#include "turn_capture_count.hpp"

namespace virus_war::pilot::hybrid_detail {
namespace quiet_threat_detail {

struct Prospect {
    const Plan* plan;
    detail::Bits area;
    int threatened;
    int near_targets;
    int exposed;
    int near_exposure;
};

inline detail::Bits targets_in_steps(detail::Bits sources, detail::Bits available, unsigned steps) {
    for (unsigned i = 0; i < steps; ++i) sources |= detail::vicinity(sources) & available;
    return sources;
}

inline std::vector<Prospect> prospects(const std::vector<Plan>& pool) {
    std::vector<Prospect> result;
    for (const auto& plan : pool) {
        const auto& after = plan.position;
        if (plan.size != 3 || after.outcome() || after.captured_cells(1) || after.captured_cells(2)) continue;
        const auto defender = after.turn();
        const auto hostile = after.live_cells(defender);
        const auto own = after.live_cells(3 - defender);
        const auto empty = after.empty_cells();
        // Offers that can already be taken normally belong in the ordinary tactical pool.
        if (detail::vicinity(own) & hostile) continue;
        const auto closing = targets_in_steps(own, empty | hostile, 2);
        const int threatened = detail::count(detail::vicinity(closing) & hostile);
        if (threatened < 2) continue;
        const auto contest = targets_in_steps(hostile, empty | own, 2);
        const int near_exposure = detail::count(contest & own);
        if (near_exposure > 2) continue;
        result.push_back({&plan, reply_area(plan), threatened, detail::count(closing & hostile),
                          detail::count(detail::vicinity(contest) & own), near_exposure});
    }
    return result;
}

inline bool distinct(const Prospect& prospect, const std::vector<Prospect>& checked) {
    return std::ranges::none_of(checked, [&](const Prospect& prior) {
        const auto difference = (prior.area & ~prospect.area) | (prospect.area & ~prior.area);
        return detail::count(difference) < 4;
    });
}

struct Verified {
    const Plan* plan;
    int net;
    unsigned captures;
};

inline std::optional<Verified> verify(Search& probe, const Plan& plan) {
    const auto& after = plan.position;
    const auto defender = after.turn();
    const auto defenses = beam_turn(probe, after, 8, 4).plans;
    if (probe.cutoff || defenses.empty()) return std::nullopt;
    Verified threat{&plan, 3, 3};
    for (const auto& defense : defenses) {
        const auto takes = maximum_turn_captures(defense.position, probe.deadline);
        if (!takes || *takes < 2) return std::nullopt;
        const int conceded = detail::count(defense.position.captured_cells(defender));
        threat.net = std::min(threat.net, static_cast<int>(*takes) - conceded);
        threat.captures = std::min(threat.captures, *takes);
        if (threat.net < 0) return std::nullopt;
    }
    return threat;
}

} // namespace quiet_threat_detail

// This is a small candidate generator. Admission is based on the sampled
// defenses and the returned plans still receive the ordinary search scores.
inline std::vector<Plan> quiet_threat_replies(Search& search, const Game& position,
                                            Clock::time_point limit = Clock::time_point::max()) {
    using namespace quiet_threat_detail;
    using namespace std::chrono_literals;
    if (search.cutoff || position.outcome() || position.steps() || position.passed() || position.capture_count() ||
        position.captured_cells(1) || position.captured_cells(2) || detail::count(position.empty_cells()) < 72) return {};
    const auto side = position.turn();
    const auto own = position.live_cells(side);
    const auto enemy = position.live_cells(3 - side);
    if (detail::count(own) < 5 || detail::count(enemy) < 5 ||
        detail::count(targets_in_steps(own, position.empty_cells() | enemy, 6) & enemy) < 2) return {};

    auto probe = search;
    const auto now = Clock::now();
    probe.deadline = std::min({search.deadline, limit, now + 6ms});
    if (now >= probe.deadline) return {};
    probe.nodes = 0;
    const auto pool = beam_turn(probe, position, 64, 224).plans;
    auto candidates = prospects(pool);

    std::vector<Verified> verified;
    std::vector<Prospect> checked;
    std::optional<Verified> support_variant;
    const auto test = [&](const Plan& plan) -> std::optional<Verified> {
        if (probe.expired()) return std::nullopt;
        auto defense = probe;
        defense.deadline = std::min(probe.deadline, Clock::now() + 900us);
        defense.nodes = 0;
        auto threat = verify(defense, plan);
        probe.nodes += defense.nodes;
        return threat;
    };
    const auto vary_support = [&](const Plan& plan) -> std::optional<Verified> {
        // Preserve the two further placements and try one different enabling
        // placement. A small change to the connection can change the exchange.
        const auto tip = detail::square(plan.actions[1]) | detail::square(plan.actions[2]);
        const auto alternate = std::ranges::find_if(candidates, [&](const Prospect& prospect) {
            return prospect.plan != &plan && !(tip & ~prospect.plan->position.live_cells(side));
        });
        return alternate == candidates.end() ? std::nullopt : test(*alternate->plan);
    };
    // Cover a narrow threat at distance two, a quieter approach, and a broad
    // attack. Reserve a local allowance for each sampled defense.
    const auto sample = [&](auto better_prospect, unsigned count) {
        if (support_variant || probe.expired()) return;
        std::ranges::stable_sort(candidates, better_prospect);
        const auto stop_after = checked.size() + count;
        for (const auto& candidate : candidates) {
            if (checked.size() == stop_after || probe.expired()) break;
            if (!distinct(candidate, checked)) continue;
            checked.push_back(candidate);
            if (const auto threat = test(*candidate.plan)) {
                verified.push_back(*threat);
                support_variant = vary_support(*candidate.plan);
                if (support_variant) break;
            }
        }
    };
    sample([](const Prospect& a, const Prospect& b) {
        return std::tuple(a.near_targets == 0, a.threatened, a.near_exposure, a.exposed) <
            std::tuple(b.near_targets == 0, b.threatened, b.near_exposure, b.exposed);
    }, 5);
    sample([](const Prospect& a, const Prospect& b) {
        return std::tuple(a.near_exposure, a.exposed, -a.threatened) <
            std::tuple(b.near_exposure, b.exposed, -b.threatened);
    }, 5);
    sample([](const Prospect& a, const Prospect& b) {
        return std::tuple(-a.near_targets, a.near_exposure, a.exposed) <
            std::tuple(-b.near_targets, b.near_exposure, b.exposed);
    }, 2);
    search.nodes += probe.nodes;
    if (verified.empty()) return {};
    std::ranges::stable_sort(verified, [](const Verified& a, const Verified& b) {
        if (a.net != b.net) return a.net > b.net;
        if (a.captures != b.captures) return a.captures > b.captures;
        return better(*a.plan, *b.plan);
    });
    std::vector<Plan> result{*verified.front().plan};
    if (support_variant && support_variant->plan != verified.front().plan) {
        result.push_back(*support_variant->plan);
    } else if (verified.size() > 1) {
        result.push_back(*verified[1].plan);
    }
    return result;
}

} // namespace virus_war::pilot::hybrid_detail

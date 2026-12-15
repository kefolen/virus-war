#pragma once

#include <cstdlib>

#include "reply_search.hpp"

namespace virus_war::pilot::hybrid_detail {

namespace quiet_spread_detail {

using namespace search_detail;

struct Choice {
    Plan plan;
    int rank = 0;
    std::uint64_t tie = 0;
};

class Placements {
public:
    Placements(const Game& position, unsigned seed, Clock::time_point deadline)
        : side_(position.turn()), seed_(seed), deadline_(deadline), initial_targets_(position.legal_targets()) {
        auto own = position.live_cells(side_);
        const auto enemy = position.live_cells(3 - side_);
        auto reach = own;
        int distance = 0;
        while (!(reach & enemy)) {
            reach |= detail::vicinity(reach);
            ++distance;
        }
        const auto closest = reach & enemy;
        if (distance < 5 || detail::count(closest) != 1) return;
        threat_ = detail::select(closest, 0);
        int nearest = 2 * cell_count * cell_count;
        while (own) {
            const int origin = detail::select(own, 0);
            own &= ~detail::square(origin);
            const int dx = std::abs(coordinate(origin, 0) - coordinate(threat_, 0));
            const int dy = std::abs(coordinate(origin, 1) - coordinate(threat_, 1));
            const int rank = (dx * dx + dy * dy) * cell_count + oriented(origin);
            if (rank >= nearest) continue;
            nearest = rank;
            lateral_axis_ = dx > dy ? 1 : 0;
        }
        unsafe_ = enemy;
        for (int step = 0; step < 3; ++step) unsafe_ |= detail::vicinity(unsafe_);
    }

    // A complete enumeration avoids promoting the branches that happened to be
    // visited first when either of the local limits interrupts the probe.
    bool enumerate(const Plan& prefix, detail::Bits skipped = {}) {
        if (Clock::now() >= deadline_) return false;
        if (complete(prefix.position, side_)) {
            if (prefix.size == 3 && !prefix.position.outcome()) consider(prefix);
            return true;
        }
        const auto& board = prefix.position;
        auto targets = board.legal_targets() & board.empty_cells() & ~skipped;
        while (targets) {
            if (nodes == action_limit) return false;
            const int action = detail::select(targets, 0);
            const auto cell = detail::square(action);
            targets &= ~cell;
            ++nodes;
            if (!enumerate(extend(prefix, action), skipped)) return false;
            // This action was already legal. If a later branch included it,
            // the same final board would be reached by playing it first.
            skipped |= cell;
        }
        return true;
    }

    unsigned nodes = 0;
    std::array<Choice, 5> choices{};

private:
    static constexpr unsigned action_limit = 9'000;

    static int coordinate(int action, int axis) {
        return axis == 0 ? action % width : action / width;
    }

    int oriented(int action) const {
        return side_ == 1 ? action : cell_count - 1 - action;
    }

    std::uint64_t turn_tie(const Plan& plan) const {
        std::array actions{oriented(plan.actions[0]), oriented(plan.actions[1]), oriented(plan.actions[2])};
        std::ranges::sort(actions);
        const auto [first, second, third] = actions;
        return mix(static_cast<std::uint64_t>(first + cell_count * (second + cell_count * third)) ^ seed_);
    }

    void consider_flank(const Plan& plan, int growth, std::uint64_t tie) {
        if (threat_ < 0) return;
        const auto [base, first, second] = plan.actions;
        const auto first_cell = detail::square(first);
        const auto second_cell = detail::square(second);
        if ((initial_targets_ & (first_cell | second_cell)) ||
            (unsafe_ & (detail::square(base) | first_cell | second_cell)) ||
            !(detail::vicinity(detail::square(base)) & first_cell) ||
            !(detail::vicinity(detail::square(base)) & second_cell)) return;

        // Two new lanes are supported by the same initial placement. Leave
        // enough separation to avoid conceding a capture in the next turn.
        const auto projection = [this](int action) { return coordinate(action, lateral_axis_); };
        const int center = projection(base);
        if ((projection(first) - center) * (projection(second) - center) >= 0) return;
        const int target = projection(threat_);
        const int deviation = std::abs(projection(first) - target) + std::abs(projection(second) - target);
        retain(choices.back(), plan, tie, 4 * (width - deviation) + growth);
    }

    void consider(const Plan& plan) {
        // No captures have happened, so growth is the number of usable empty
        // neighbours of the newly developed side after the whole turn.
        const int growth = detail::count(detail::vicinity(plan.position.live_cells(side_)) & plan.position.empty_cells());
        const auto tie = turn_tie(plan);
        for (int axis = 0; axis < 2; ++axis) {
            const auto project = [axis](int action) {
                return std::clamp(coordinate(action, axis), 1, width - 2);
            };
            const int a = project(plan.actions[0]);
            const int b = project(plan.actions[1]);
            const int c = project(plan.actions[2]);
            const int span = std::max({a, b, c}) - std::min({a, b, c});
            if (span < 4) continue;
            const int gap = std::min({std::abs(a - b), std::abs(a - c), std::abs(b - c)});
            retain(choices[2 * axis], plan, tie, 3 * span + 3 * gap + growth);
            retain(choices[2 * axis + 1], plan, tie, 2 * span + gap + 2 * growth);
        }
        consider_flank(plan, growth, tie);
    }

    static void retain(Choice& best, const Plan& plan, std::uint64_t tie, int rank) {
        if (!best.plan.size || rank > best.rank || (rank == best.rank && tie > best.tie)) {
            best = {plan, rank, tie};
        }
    }

    int side_;
    unsigned seed_;
    Clock::time_point deadline_;
    detail::Bits initial_targets_;
    detail::Bits unsafe_;
    int threat_ = -1;
    int lateral_axis_ = 0;
};

} // namespace quiet_spread_detail

inline std::vector<search_detail::Plan> quiet_spread_plans(
    search_detail::Search& search, const Game& position,
    search_detail::Clock::time_point limit = search_detail::Clock::time_point::max()) {
    using namespace search_detail;
    const int side = position.turn();
    if (position.outcome() || position.steps() != 0 || position.passed() || position.capture_count() ||
        position.captured_cells(1) || position.captured_cells(2) || detail::count(position.empty_cells()) < 72 ||
        detail::count(position.live_cells(side)) < 5 || detail::count(position.live_cells(3 - side)) < 5 ||
        search.cutoff) return {};

    const auto now = Clock::now();
    const auto slice = std::min(Clock::duration(std::chrono::milliseconds(8)), (search.deadline - now) / 8);
    if (slice <= Clock::duration::zero()) return {};
    const auto deadline = std::min(now + slice, limit);
    if (deadline <= now) return {};
    quiet_spread_detail::Placements placements(position, search.seed, deadline);
    const bool completed = placements.enumerate(Plan{position});
    search.nodes += placements.nodes;
    if (!completed) return {};

    std::vector<Plan> result;
    for (auto& choice : placements.choices) {
        if (!choice.plan.size) continue;
        const auto identity = key(choice.plan.position);
        if (std::ranges::any_of(result, [&](const Plan& picked) { return key(picked.position) == identity; })) continue;
        if (Clock::now() >= deadline) return {};
        search.score(choice.plan, side, identity);
        result.push_back(std::move(choice.plan));
    }
    return result;
}

} // namespace virus_war::pilot::hybrid_detail

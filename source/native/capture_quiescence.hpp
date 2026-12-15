#pragma once

#include "reply_search.hpp"

namespace virus_war::pilot::alpha_beta_detail {

inline unsigned capture_quiescence_threshold(const Game& position) {
    using tuning::detail_eval::active;
    using tuning::detail_eval::reachable_in_turn;
    if (position.outcome() || position.steps() || !position.legal_count()) return 0;
    const int side = position.turn();
    const auto live = position.live_cells(side);
    const auto enemy = position.live_cells(3 - side);
    if (!live || !enemy) return 0;
    const auto walls = position.captured_cells(side);
    const int threshold = std::min(2, detail::count(enemy));
    if (position.capture_count() >= threshold) return static_cast<unsigned>(threshold);
    const auto reachable = reachable_in_turn(active(live, walls), walls, position.empty_cells() | enemy);
    return detail::count(reachable & enemy) >= threshold ? static_cast<unsigned>(threshold) : 0;
}

// Examine a few complete attacking turns. The node and result limits are
// deterministic so a transposition always receives the same leaf evaluation.
class CaptureQuiescence {
public:
    CaptureQuiescence(search_detail::Search& search, int side) : search_(search), side_(side) {}

    search_detail::Plan best_reply(const Game& position, unsigned needed) {
        probe(search_detail::Plan{position}, needed);
        return best_;
    }

private:
    void score_reply(search_detail::Plan plan) {
        const auto identity = search_detail::key(plan.position);
        const auto end = seen_.begin() + size_;
        if (std::find(seen_.begin(), end, identity) != end) return;
        seen_[size_++] = identity;
        search_.score(plan, side_, identity);
        if (search_detail::better(plan, best_)) best_ = plan;
    }

    bool available() const {
        return nodes_left_ && size_ < seen_.size() && !search_.cutoff && best_.position.outcome() != side_;
    }

    void choices(const search_detail::Plan& prefix, detail::Bits actions, unsigned needed, bool capture) {
        while (actions && available()) {
            const int action = detail::select(actions, side_ == 1 ? 0 : detail::count(actions) - 1);
            actions &= ~detail::square(action);
            --nodes_left_;
            if (!search_.visit()) return;
            probe(search_detail::extend(prefix, action), needed - static_cast<unsigned>(capture && needed));
        }
    }

    void probe(const search_detail::Plan& prefix, unsigned needed) {
        using tuning::detail_eval::active;
        const auto& position = prefix.position;
        if (search_detail::complete(position, side_)) {
            if (!needed) score_reply(prefix);
            return;
        }
        const auto remaining = static_cast<unsigned>(3 - position.steps());
        if (needed > remaining) return;
        const auto own = position.live_cells(side_);
        const auto enemy = position.live_cells(3 - side_);
        const auto walls = position.captured_cells(side_);
        const auto empty = position.empty_cells();
        const auto front = detail::vicinity(active(own, walls));
        choices(prefix, front & enemy, needed, true);
        if (!available() || needed == remaining) return;

        // Work backwards from enemy marks to select useful preparations.
        // Traversing our existing captured chain costs no placement.
        auto placements = front & empty;
        if (needed) {
            auto approaches = enemy;
            for (unsigned spare = remaining - needed; spare; --spare) {
                approaches = detail::vicinity(active(approaches, walls)) & (empty | enemy);
            }
            placements &= approaches;
        }
        choices(prefix, placements, needed, false);
    }

    search_detail::Search& search_;
    int side_;
    unsigned nodes_left_ = 24;
    std::array<search_detail::Key, 4> seen_{};
    std::size_t size_ = 0;
    search_detail::Plan best_;
};

} // namespace virus_war::pilot::alpha_beta_detail

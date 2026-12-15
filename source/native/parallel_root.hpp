#pragma once

#include <atomic>
#include <exception>
#include <thread>

#include "hybrid_search.hpp"

namespace virus_war::pilot::hybrid_detail {

inline std::vector<Candidate> rank_candidates_parallel(Search& search, const std::vector<Plan>& turns,
                                                       Widths widths, unsigned workers) {
    if (turns.empty()) return {};
    const auto worker_count = std::clamp<std::size_t>(workers, 1, turns.size());
    std::vector<std::optional<Candidate>> slots(turns.size());
    std::vector<Search> searches(worker_count, search);
    std::vector<std::exception_ptr> errors(worker_count);
    std::atomic_size_t next{0};

    const auto rank = [&](std::size_t worker) {
        auto local = search;
        local.nodes = 0;
        local.tactical_replies = 0;
        local.diverse_replies = 0;
        try {
            while (true) {
                const auto index = next.fetch_add(1, std::memory_order_relaxed);
                if (index >= turns.size() || local.expired()) break;
                auto candidate = rank_candidate(local, turns[index], widths);
                if (!candidate) break;
                slots[index] = std::move(candidate);
            }
        } catch (...) {
            errors[worker] = std::current_exception();
            next.store(turns.size(), std::memory_order_relaxed);
        }
        searches[worker] = local;
    };

    std::vector<std::jthread> threads;
    threads.reserve(worker_count - 1);
    for (std::size_t worker = 1; worker < worker_count; ++worker) threads.emplace_back(rank, worker);
    rank(0);
    for (auto& thread : threads) thread.join();

    for (std::size_t worker = 0; worker < worker_count; ++worker) {
        if (errors[worker]) std::rethrow_exception(errors[worker]);
        const auto& local = searches[worker];
        search.nodes += local.nodes;
        search.cutoff |= local.cutoff;
        search.tactical_replies += local.tactical_replies;
        search.diverse_replies += local.diverse_replies;
    }

    // Preserve input order for equal scores and use the same all-or-nothing
    // comparison as serial ranking when the shared deadline interrupts a reply.
    std::vector<Candidate> ranked;
    ranked.reserve(turns.size());
    for (auto& slot : slots) {
        if (!slot) return {};
        ranked.push_back(std::move(*slot));
    }
    return ranked;
}

} // namespace virus_war::pilot::hybrid_detail

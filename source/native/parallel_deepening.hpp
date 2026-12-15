#pragma once

#include <atomic>
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>

#include "hybrid_search.hpp"

namespace virus_war::pilot::hybrid_detail {

namespace parallel_deepening_detail {

inline bool worth_parallelizing(const Search& search, const Plan& shallow,
                                 const std::vector<Candidate>& choices) {
    // The shallow result has already placed up to three viruses this turn.
    if (detail::count(shallow.position.empty_cells()) < 49 ||
        search.deadline - Clock::now() < std::chrono::milliseconds(25)) return false;

    return std::ranges::count_if(choices, [](const Candidate& candidate) {
        return candidate.replies.plans.size() >= 6;
    }) >= 4;
}

struct Worker {
    Worker(const Search& base, const DeepeningOptions& options)
        : search(base), tree(search, options.inner_width, options.tactical_inner, options.check_leaf_win,
                            options.cache_bounds, options.capture_quiescence) {
        search.nodes = 0;
        search.tactical_replies = 0;
        search.diverse_replies = 0;
    }

    double value(Candidate& candidate, unsigned depth, double incumbent) {
        if (candidate.replies.plans.empty()) return candidate.shallow_score;
        const auto reply_bound = -incumbent - candidate.opening_risk;
        const auto reply = tree.value(candidate.replies, depth - 1, -infinity, reply_bound);
        const auto score = -reply - candidate.opening_risk;
        // A fail-high reply only proves this candidate cannot beat the incumbent.
        return reply >= reply_bound ? std::min(score, incumbent) : score;
    }

    Search search;
    alpha_beta_detail::Tree tree;
    std::exception_ptr error;
};

} // namespace parallel_deepening_detail

inline Plan deepen_parallel(Search& search, std::vector<Candidate> choices, unsigned max_depth,
                            const Plan& shallow, const Plan& draw_plan, unsigned& completed,
                            DeepeningOptions options) {
    using parallel_deepening_detail::Worker;
    if (max_depth < 3 || search.expired()) return shallow;
    if (choices.size() < 3 || options.root_workers < 2 ||
        search.deadline - Clock::now() < std::chrono::milliseconds(2)) {
        return deepen(search, std::move(choices), max_depth, shallow, draw_plan, completed, options);
    }

    const auto worker_count = std::min<std::size_t>(options.root_workers, choices.size() - 1);
    std::vector<std::unique_ptr<Worker>> workers;
    workers.reserve(worker_count);
    for (std::size_t slot = 0; slot < worker_count; ++slot) {
        workers.push_back(std::make_unique<Worker>(search, options));
    }

    std::vector<double> scores(choices.size());
    std::atomic_size_t next{1};
    std::mutex mutex;
    std::condition_variable_any start_depth;
    std::condition_variable finish_depth;
    unsigned published_depth = 0;
    double published_incumbent = -infinity;
    std::size_t pending = 0;

    const auto evaluate_remaining = [&](Worker& worker, unsigned depth, double incumbent) {
        try {
            while (!worker.search.expired()) {
                const auto index = next.fetch_add(1, std::memory_order_relaxed);
                if (index >= choices.size()) break;
                scores[index] = worker.value(choices[index], depth, incumbent);
            }
        } catch (...) {
            worker.error = std::current_exception();
            next.store(choices.size(), std::memory_order_relaxed);
        }
    };

    const auto run_worker = [&](std::stop_token stop, std::size_t slot) {
        unsigned last_depth = 0;
        std::unique_lock lock(mutex);
        while (start_depth.wait(lock, stop, [&] { return published_depth != last_depth; })) {
            last_depth = published_depth;
            const double incumbent = published_incumbent;
            lock.unlock();
            evaluate_remaining(*workers[slot], last_depth, incumbent);
            lock.lock();
            if (--pending == 0) finish_depth.notify_one();
        }
    };

    Plan best = shallow;
    {
        // The same worker and tree survive all completed depths of this turn.
        // Stop-aware waits also let already-created workers exit on startup failure.
        std::vector<std::jthread> threads;
        threads.reserve(worker_count - 1);
        for (std::size_t slot = 1; slot < worker_count; ++slot) threads.emplace_back(run_worker, slot);

        const double draw_score = draw_plan.size ? 0 : -infinity;
        auto& main = *workers.front();
        for (unsigned depth = 3; depth <= max_depth && !search.expired(); ++depth) {
            scores.front() = main.value(choices.front(), depth, draw_score);
            if (main.search.expired()) break;
            const double incumbent = std::max(draw_score, scores.front());
            {
                std::lock_guard lock(mutex);
                published_depth = depth;
                published_incumbent = incumbent;
                pending = threads.size();
                next.store(1, std::memory_order_relaxed);
            }
            start_depth.notify_all();
            evaluate_remaining(main, depth, incumbent);
            {
                std::unique_lock lock(mutex);
                finish_depth.wait(lock, [&] { return pending == 0; });
            }
            for (const auto& worker : workers) {
                if (worker->error) std::rethrow_exception(worker->error);
                search.cutoff |= worker->search.cutoff;
            }
            if (search.expired()) break;

            // Only candidates exceeding the common incumbent have exact scores
            // relevant here. Reduce in the serial order to preserve tie-breaking.
            const auto winner = std::ranges::max_element(scores);
            if (*winner <= draw_score) {
                best = draw_plan;
            } else {
                const auto index = static_cast<std::size_t>(winner - scores.begin());
                std::swap(choices.front(), choices[index]);
                best = choices.front().turn;
            }
            completed = depth;
        }
    }

    for (const auto& worker : workers) {
        search.nodes += worker->search.nodes;
        search.cutoff |= worker->search.cutoff;
        search.tactical_replies += worker->search.tactical_replies;
        search.diverse_replies += worker->search.diverse_replies;
    }
    return best;
}

inline Plan deepen_parallel_gated(Search& search, std::vector<Candidate> choices, unsigned max_depth,
                                  const Plan& shallow, const Plan& draw_plan, unsigned& completed,
                                  DeepeningOptions options) {
    if (!parallel_deepening_detail::worth_parallelizing(search, shallow, choices)) {
        return deepen(search, std::move(choices), max_depth, shallow, draw_plan, completed, options);
    }
    return deepen_parallel(search, std::move(choices), max_depth, shallow, draw_plan, completed, options);
}

} // namespace virus_war::pilot::hybrid_detail

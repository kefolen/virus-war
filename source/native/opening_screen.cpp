// Reuse the arena's validated start-file parser for this standalone analysis tool.
#define main paired_arena_main
#include "reply_pilot.cpp"
#undef main

#include <future>

namespace {
using virus_war::pilot::search_detail::Plan;
using virus_war::pilot::search_detail::Search;

struct ScreenOptions {
    std::filesystem::path starts;
    std::filesystem::path out;
    unsigned workers = 4;
    unsigned beam = 8;
    unsigned rollouts = 0;
    unsigned seed = 42;
};

ScreenOptions parse_screen_options(int argc, char** argv) {
    ScreenOptions options;
    for (int index = 1; index < argc; ++index) {
        const std::string_view name = argv[index];
        if (name == "--rollouts") {
            options.rollouts = 4;
            if (index + 1 < argc && !std::string_view(argv[index + 1]).starts_with("--")) {
                options.rollouts = parse_range(name, argv[++index], 1, 64);
            }
            continue;
        }
        if (++index == argc) throw std::invalid_argument("Missing value for " + std::string(name));
        const std::string_view value = argv[index];
        if (name == "--starts") options.starts = value;
        else if (name == "--out") options.out = value;
        else if (name == "--workers") options.workers = parse_range(name, value, 1, 64);
        else if (name == "--beam") options.beam = parse_range(name, value, 1, 128);
        else if (name == "--seed") options.seed = parse_unsigned(value);
        else throw std::invalid_argument("Unknown option: " + std::string(name));
    }
    if (options.starts.empty() || options.out.empty()) {
        throw std::invalid_argument("Use --starts <TSV> --out <JSONL> [--workers N] [--beam N] [--rollouts [N]] [--seed N]");
    }
    if (std::filesystem::exists(options.out) && std::filesystem::equivalent(options.starts, options.out)) {
        throw std::invalid_argument("--out must differ from --starts");
    }
    return options;
}

struct ScreenResult {
    double score_x;
    double static_x;
    std::array<int, 3> reply;
    int reply_size;
    int outcome;
    std::array<unsigned, 4> rollout_outcomes{};
};

int rollout_winner(Game position, unsigned seed) {
    unsigned turns = 0;
    while (!position.outcome()) {
        if (++turns > 4 * virus_war::cell_count + 2) throw std::runtime_error("Rollout turn bound exceeded");
        if (position.steps() == 0 && virus_war::pilot::mutual_fortress(position)) {
            position.play(virus_war::pass);
            continue;
        }
        seed = mixed_seed(seed + 1u);
        Search search{Clock::time_point::max(), seed};
        search.weights.early_tempo = phased_options.early_tempo_weight;
        search.flat_seen = phased_options.flat_seen;
        const auto turn = virus_war::pilot::search_detail::beam_turn(search, position, 2, 1);
        if (turn.plans.empty()) throw std::runtime_error("No complete turn in rollout");
        position = turn.plans.front().position;
    }
    return position.outcome();
}

ScreenResult score_position(const Start& start, const ScreenOptions& options) {
    const auto& position = start.position;
    Search search{Clock::time_point::max(), options.seed};
    search.weights.cut_penalty = 0.65;
    search.weights.durable_access = phased_options.durable_access_weight;
    search.weights.durable_access_late = phased_options.durable_access_late_weight;
    search.weights.early_tempo = phased_options.early_tempo_weight;
    search.flat_seen = phased_options.flat_seen;

    const auto static_x = virus_war::tuning::detail_eval::evaluate(position, 1, search.weights);
    const auto turn = virus_war::pilot::search_detail::beam_turn(search, position, options.beam, 1);
    if (turn.plans.empty()) throw std::runtime_error("No complete reply for " + start.id);
    const Plan& plan = turn.plans.front();
    // The beam maximizes for the actor. Opening scores use X's perspective.
    const double score_x = position.turn() == 1 ? plan.score : -plan.score;
    ScreenResult result{score_x, static_x, plan.actions, plan.size, plan.position.outcome()};
    const auto start_seed = opening_seed(start, options.seed);
    for (unsigned sample = 0; sample < options.rollouts; ++sample) {
        ++result.rollout_outcomes[rollout_winner(position, mixed_seed(start_seed + sample))];
    }
    return result;
}

std::vector<ScreenResult> score_all(const std::vector<Start>& starts, const ScreenOptions& options,
                                   std::size_t worker_count) {
    std::vector<ScreenResult> results(starts.size());
    std::atomic_size_t next{0};
    std::vector<std::future<void>> workers;
    workers.reserve(worker_count);
    for (std::size_t worker = 0; worker < worker_count; ++worker) {
        workers.push_back(std::async(std::launch::async, [&] {
            while (true) {
                const auto index = next.fetch_add(1, std::memory_order_relaxed);
                if (index >= starts.size()) return;
                results[index] = score_position(starts[index], options);
            }
        }));
    }
    for (auto& worker : workers) worker.get();
    return results;
}

void write_screen_results(const std::filesystem::path& path, const std::vector<Start>& starts,
                          const std::vector<ScreenResult>& results, unsigned rollouts) {
    std::ofstream out(path);
    if (!out) throw std::runtime_error("Cannot open output: " + path.string());
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out << std::setprecision(9);
    for (std::size_t index = 0; index < starts.size(); ++index) {
        const auto& start = starts[index];
        const auto& result = results[index];
        out << "{\"id\":" << std::quoted(start.id) << ",\"score_x\":" << result.score_x
            << ",\"static_x\":" << result.static_x << ",\"actor\":" << start.position.turn()
            << ",\"outcome\":" << result.outcome << ",\"reply\":[";
        for (int action = 0; action < result.reply_size; ++action) {
            if (action) out << ',';
            out << result.reply[action];
        }
        out << ']';
        if (rollouts) {
            out << ",\"rollout_x\":" << result.rollout_outcomes[1]
                << ",\"rollout_draw\":" << result.rollout_outcomes[virus_war::draw]
                << ",\"rollout_o\":" << result.rollout_outcomes[2];
        }
        out << "}\n";
    }
    out.close();
}
} // namespace

int main(int argc, char** argv) {
    try {
        const auto options = parse_screen_options(argc, argv);
        const auto started = Clock::now();
        const auto starts = read_starts(options.starts);
        const auto workers = std::min<std::size_t>(options.workers, starts.size());
        const auto results = score_all(starts, options, workers);
        write_screen_results(options.out, starts, results, options.rollouts);
        const double seconds = std::chrono::duration<double>(Clock::now() - started).count();
        std::cout << "{\"positions\":" << starts.size() << ",\"workers\":" << workers
                  << ",\"beam\":" << options.beam << ",\"seed\":" << options.seed
                  << ",\"rollouts\":" << options.rollouts;
        if (options.rollouts) std::cout << ",\"rollout_policy\":\"beam-2-mobility-tempo\"";
        std::cout << ",\"seconds\":" << seconds << "}\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

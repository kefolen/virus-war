#include "tuning_bot.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using virus_war::Game;
using virus_war::tuning::Weights;

enum class Policy { beam, capture, random };

struct Bot {
    Policy policy = Policy::beam;
    Weights weights;
};

struct Options {
    unsigned int pairs = 32;
    unsigned int seed = 42;
    unsigned int workers = 1;
    unsigned int beam = 3;
    Bot a;
    Bot b{Policy::capture, {}};
};

struct Results {
    std::uint64_t wins = 0;
    std::uint64_t draws = 0;
    std::uint64_t losses = 0;
};

unsigned int parse_uint(std::string_view text) {
    unsigned int value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) {
        throw std::invalid_argument("Expected an unsigned 32-bit integer");
    }
    return value;
}

Bot parse_bot(std::string_view text) {
    if (text == "capture") return {Policy::capture, {}};
    if (text == "random") return {Policy::random, {}};
    Bot bot;
    const auto end = text.data() + text.size();
    auto current = text.data();
    for (auto* field : {&bot.weights.capture, &bot.weights.material, &bot.weights.space}) {
        const auto [next, error] = std::from_chars(current, end, *field);
        if (error != std::errc{} || !std::isfinite(*field) || std::abs(*field) > 1000) {
            throw std::invalid_argument("Expected capture,material,space, capture or random");
        }
        current = next;
        if (field == &bot.weights.space) {
            if (current == end) return bot;
        } else if (current != end && *current == ',') {
            ++current;
            continue;
        }
        break;
    }
    throw std::invalid_argument("Expected exactly three comma-separated weights");
}

Options parse_options(int count, char** args) {
    Options options;
    for (int i = 1; i < count; i += 2) {
        if (i + 1 == count) throw std::invalid_argument("Option requires a value");
        const std::string_view key(args[i]), value(args[i + 1]);
        if (key == "--pairs") options.pairs = parse_uint(value);
        else if (key == "--seed") options.seed = parse_uint(value);
        else if (key == "--workers") options.workers = parse_uint(value);
        else if (key == "--beam") options.beam = parse_uint(value);
        else if (key == "--a") options.a = parse_bot(value);
        else if (key == "--b") options.b = parse_bot(value);
        else throw std::invalid_argument("Unknown option");
    }
    if (!options.pairs || !options.workers || !options.beam || options.beam > 16) {
        throw std::invalid_argument("Use positive pairs and workers and a beam width between 1 and 16");
    }
    options.workers = std::min(options.workers, options.pairs);
    return options;
}

unsigned int mixed_seed(unsigned int value) {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
}

int random_rank(unsigned int& rng, int count) {
    rng = rng * 1664525u + 1013904223u;
    return static_cast<int>((static_cast<std::uint64_t>(rng) * count) >> 32);
}

int random_action(const Game& position, unsigned int& rng, bool prefer_capture) {
    const int captures = prefer_capture ? position.capture_count() : 0;
    if (captures) return position.capture_at(random_rank(rng, captures));
    const int moves = position.legal_count();
    return moves ? position.action_at(random_rank(rng, moves)) : virus_war::pass;
}

Game opening(unsigned int seed) {
    auto rng = mixed_seed(seed ^ 0xa511e9b3u);
    const int turns = 2 + random_rank(rng, 7);
    Game position;
    for (int round = 0; round < turns; ++round) {
        const Game previous = position;
        do {
            position.play(random_action(position, rng, false));
            if (position.outcome()) return previous;
        } while (position.turn() == previous.turn());
    }
    return position;
}

int bot_action(const Bot& bot, const Game& position, int beam, unsigned int& rng) {
    if (bot.policy == Policy::beam) return virus_war::tuning::beam_action(position, bot.weights, rng, beam);
    return random_action(position, rng, bot.policy == Policy::capture);
}

bool play_game(const Options& options, Game position, unsigned int seed, int a_side, Results& results) {
    unsigned int rng[] = {mixed_seed(seed ^ 0x38ef49ebu), mixed_seed(seed ^ 0x94d049bbu)};
    // Each cell changes at most twice, and two consecutive passes terminate.
    for (int actions = 0; !position.outcome() && actions <= 2 * (2 * virus_war::cell_count) + 2; ++actions) {
        const int side = position.turn();
        const Bot& bot = side == a_side ? options.a : options.b;
        const int action = bot_action(bot, position, static_cast<int>(options.beam), rng[side - 1]);
        if (!position.play(action)) return false;
    }
    const int outcome = position.outcome();
    if (!outcome) return false;
    if (outcome == virus_war::draw) ++results.draws;
    else if (outcome == a_side) ++results.wins;
    else ++results.losses;
    return true;
}

Results run(const Options& options) {
    std::atomic<std::uint64_t> next{0};
    std::atomic<bool> invalid{false};
    std::vector<Results> partial(options.workers);
    {
        std::vector<std::jthread> workers;
        workers.reserve(options.workers);
        for (unsigned int worker = 0; worker < options.workers; ++worker) {
            workers.emplace_back([&, worker] {
                Results local;
                while (!invalid.load(std::memory_order_relaxed)) {
                    const auto pair = next.fetch_add(1, std::memory_order_relaxed);
                    if (pair >= options.pairs) break;
                    const auto seed = mixed_seed(options.seed ^ (static_cast<unsigned int>(pair + 1) * 0x9e3779b9u));
                    const Game start = opening(seed);
                    if (!play_game(options, start, seed, 1, local) || !play_game(options, start, seed, 2, local)) {
                        invalid.store(true, std::memory_order_relaxed);
                        break;
                    }
                }
                partial[worker] = local;
            });
        }
    }
    if (invalid) throw std::runtime_error("Bot returned an illegal action or the game exceeded its legal action bound");
    Results total;
    for (const auto& result : partial) {
        total.wins += result.wins;
        total.draws += result.draws;
        total.losses += result.losses;
    }
    return total;
}
} // namespace

int main(int argc, char** argv) {
    try {
        const Options options = parse_options(argc, argv);
        const auto started = std::chrono::steady_clock::now();
        const Results results = run(options);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        std::cout << "{\"wins\":" << results.wins << ",\"draws\":" << results.draws
                  << ",\"losses\":" << results.losses << ",\"games\":" << (results.wins + results.draws + results.losses)
                  << ",\"seconds\":" << std::setprecision(9) << seconds << "}\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

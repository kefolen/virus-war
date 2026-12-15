#include "training_record.hpp"

#include <atomic>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using virus_war::Game;
using virus_war::pass;
using virus_war::training::Record;
using virus_war::tuning::Weights;
namespace fs = std::filesystem;

constexpr unsigned max_actions = 4 * virus_war::cell_count + 2;

struct Options {
    unsigned pairs = 1000;
    unsigned offset = 0;
    unsigned seed = 42;
    unsigned workers = 1;
    unsigned beam = 3;
    unsigned samples = 16;
    fs::path output;
};

unsigned parse_unsigned(std::string_view text) {
    unsigned value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) {
        throw std::invalid_argument("Expected an unsigned 32-bit integer");
    }
    return value;
}

Options parse_options(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; i += 2) {
        if (i + 1 == argc) throw std::invalid_argument("Option requires a value");
        const std::string_view key(argv[i]), value(argv[i + 1]);
        if (key == "--pairs") options.pairs = parse_unsigned(value);
        else if (key == "--offset") options.offset = parse_unsigned(value);
        else if (key == "--seed") options.seed = parse_unsigned(value);
        else if (key == "--workers") options.workers = parse_unsigned(value);
        else if (key == "--beam") options.beam = parse_unsigned(value);
        else if (key == "--samples") options.samples = parse_unsigned(value);
        else if (key == "--output") options.output = argv[i + 1];
        else throw std::invalid_argument("Unknown option");
    }
    const auto last_group = static_cast<std::uint64_t>(options.offset) + options.pairs;
    if (!options.pairs || !options.workers || !options.beam || options.beam > 16 ||
        !options.samples || options.samples > max_actions || options.output.empty() ||
        last_group > std::uint64_t{std::numeric_limits<unsigned>::max()} + 1) {
        throw std::invalid_argument("Invalid pairs, workers, beam, samples, group range or output path");
    }
    options.workers = std::min(options.workers, options.pairs);
    return options;
}

unsigned mix(unsigned value) {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
}

unsigned rank(unsigned& rng, unsigned count) {
    const auto draw = virus_war::tuning::detail_eval::next_random(rng);
    return static_cast<unsigned>((static_cast<std::uint64_t>(draw) * count) >> 32);
}

int random_action(const Game& position, unsigned& rng, bool prefer_capture) {
    const int captures = prefer_capture ? position.capture_count() : 0;
    if (captures) return position.capture_at(rank(rng, captures));
    const int choices = position.legal_count();
    return choices ? position.action_at(rank(rng, choices)) : pass;
}

Game opening(unsigned seed) {
    unsigned rng = mix(seed ^ 0x9f1e3667u);
    const unsigned turns = 2 + rank(rng, 7);
    Game position;
    for (unsigned turn = 0; turn < turns; ++turn) {
        const Game previous = position;
        do {
            if (!position.play(random_action(position, rng, false))) throw std::logic_error("Illegal opening action");
            if (position.outcome()) return previous;
        } while (position.turn() == previous.turn());
    }
    return position;
}

enum class Policy { beam, capture, random };

struct Teacher {
    Policy policy;
    Weights weights{};
};

std::array<Teacher, 2> teachers(unsigned seed) {
    constexpr std::array<Weights, 6> choices{{
        {1.2, 0, 0}, {1.8, 1.4, 0.45}, {2, 1, 0.25}, {3.0, 2.4, 0.65}, {0.7, 0.35, 1.1}, {2.4, 3.5, 0},
    }};
    unsigned rng = mix(seed ^ 0xe684ad51u);
    const Teacher first{Policy::beam, choices[rank(rng, static_cast<unsigned>(choices.size()))]};
    const unsigned kind = rank(rng, 16);
    if (kind == 0) return {first, {Policy::random}};
    if (kind < 6) return {first, {Policy::capture}};
    return {first, {Policy::beam, choices[rank(rng, static_cast<unsigned>(choices.size()))]}};
}

int choose_action(Teacher teacher, const Game& position, unsigned& rng, unsigned beam) {
    if (teacher.policy == Policy::beam) {
        return virus_war::tuning::beam_action(position, teacher.weights, rng, beam);
    }
    return random_action(position, rng, teacher.policy == Policy::capture);
}

std::uint64_t play_game(const Options& options, Game position, unsigned seed, unsigned group,
                        const std::array<Teacher, 2>& policies, bool swapped, std::ostream& output) {
    unsigned rng[] = {mix(seed ^ 0xf7188be7u), mix(seed ^ 0x84625ee3u)};
    unsigned sampling = mix(seed ^ (swapped ? 0x1e813f1bu : 0x4d8ae39bu));
    std::vector<Game> sampled;
    sampled.reserve(options.samples);
    for (unsigned actions = 0; !position.outcome(); ++actions) {
        if (actions >= max_actions) throw std::logic_error("Game exceeded its legal action bound");
        if (sampled.size() < options.samples) sampled.push_back(position);
        else {
            const unsigned index = rank(sampling, actions + 1);
            if (index < options.samples) sampled[index] = position;
        }
        const int side = position.turn() - 1;
        const int action = choose_action(policies[side ^ static_cast<int>(swapped)], position, rng[side], options.beam);
        if (!position.play(action)) throw std::logic_error("Teacher returned an illegal action");
    }

    const int outcome = position.outcome();
    for (const auto& sample : sampled) {
        Record record = virus_war::training::make_record(sample, group);
        record.label = outcome == virus_war::draw ? 1 : outcome == sample.turn() ? 2 : 0;
        output.write(reinterpret_cast<const char*>(&record), sizeof(record));
    }
    return sampled.size();
}

struct Staging {
    explicit Staging(const fs::path& output, unsigned workers) {
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned i = 0; i < workers; ++i) {
            fs::path part = output;
            part += ".part-" + std::to_string(nonce) + "-" + std::to_string(i);
            parts.push_back(std::move(part));
        }
        merged = output;
        merged += ".merge-" + std::to_string(nonce);
    }

    ~Staging() {
        std::error_code ignored;
        for (const auto& part : parts) fs::remove(part, ignored);
        fs::remove(merged, ignored);
    }

    std::vector<fs::path> parts;
    fs::path merged;
};

std::uint64_t generate(const Options& options) {
    if (fs::exists(options.output)) throw std::invalid_argument("Output already exists");
    const Staging staging(options.output, options.workers);
    std::vector<std::uint64_t> totals(options.workers);
    std::vector<std::exception_ptr> errors(options.workers);
    std::atomic<bool> cancel = false;
    {
        std::vector<std::jthread> workers;
        workers.reserve(options.workers);
        for (unsigned index = 0; index < options.workers; ++index) {
            workers.emplace_back([&, index] {
                try {
                    const auto begin = static_cast<std::uint64_t>(options.pairs) * index / options.workers;
                    const auto end = static_cast<std::uint64_t>(options.pairs) * (index + 1) / options.workers;
                    std::ofstream output;
                    output.exceptions(std::ios::badbit | std::ios::failbit);
                    output.open(staging.parts[index], std::ios::binary);
                    std::uint64_t count = 0;
                    for (auto i = begin; i < end && !cancel.load(std::memory_order_relaxed); ++i) {
                        const unsigned group = options.offset + static_cast<unsigned>(i);
                        const unsigned seed = mix(options.seed ^ ((group + 1) * 0x9e3779b9u));
                        const Game start = opening(seed);
                        const auto policies = teachers(seed);
                        count += play_game(options, start, seed, group, policies, false, output);
                        count += play_game(options, start, seed, group, policies, true, output);
                    }
                    output.close();
                    totals[index] = count;
                } catch (...) {
                    errors[index] = std::current_exception();
                    cancel.store(true, std::memory_order_relaxed);
                }
            });
        }
    }
    for (const auto& error : errors) if (error) std::rethrow_exception(error);

    std::ofstream output;
    output.exceptions(std::ios::badbit | std::ios::failbit);
    output.open(staging.merged, std::ios::binary);
    std::uint64_t total = 0;
    for (unsigned i = 0; i < options.workers; ++i) {
        std::ifstream part(staging.parts[i], std::ios::binary);
        if (!part) throw std::runtime_error("Could not read a staging file");
        if (totals[i]) output << part.rdbuf();
        total += totals[i];
    }
    output.close();
    if (fs::file_size(staging.merged) != total * sizeof(Record)) throw std::runtime_error("Incomplete merged dataset");
    fs::rename(staging.merged, options.output);
    return total;
}

} // namespace

int main(int argc, char** argv) {
    try {
        const Options options = parse_options(argc, argv);
        const auto started = std::chrono::steady_clock::now();
        const auto records = generate(options);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        std::cout << "{\"games\":" << std::uint64_t{options.pairs} * 2 << ",\"records\":" << records
                  << ",\"seconds\":" << seconds << "}\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

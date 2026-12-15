#include "tuning_bot.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace virus_war;

constexpr int max_width = 32;
constexpr double mate_score = 1e9;

struct Options {
    std::string starts;
    std::string out;
    int workers = 4;
    std::uint64_t seed = 42;
    int width = 16;
    int finishes = 8;
};

struct Start {
    std::string id;
    std::string family;
    Game position;
};

double evaluate(const Game& position, int side) {
    return tuning::detail_eval::evaluate(position, side, tuning::Weights{});
}

template<class Number>
Number read_number(std::string_view value) {
    Number number{};
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), number);
    if (error != std::errc{} || end != value.data() + value.size()) {
        throw std::runtime_error("Invalid numeric argument: " + std::string(value));
    }
    return number;
}

Options parse_options(int argc, char** argv) {
    Options options;
    if (argc % 2 == 0) throw std::runtime_error("Each option needs a value");
    for (int i = 1; i < argc; i += 2) {
        const std::string_view flag = argv[i];
        const std::string_view value = argv[i + 1];
        if (flag == "--starts") options.starts = value;
        else if (flag == "--out") options.out = value;
        else if (flag == "--workers") options.workers = read_number<int>(value);
        else if (flag == "--seed") options.seed = read_number<std::uint64_t>(value);
        else if (flag == "--width") options.width = read_number<int>(value);
        else if (flag == "--finishes") options.finishes = read_number<int>(value);
        else throw std::runtime_error("Unknown option: " + std::string(flag));
    }
    if (options.starts.empty() || options.out.empty()) throw std::runtime_error("--starts and --out are required");
    if (options.starts == options.out) throw std::runtime_error("Input and output must use different files");
    if (options.workers < 1 || options.workers > 64 || options.width < 1 || options.width > max_width ||
        options.finishes < 1 || options.finishes > max_width) {
        throw std::runtime_error("Expected 1–64 workers and 1–32 for --width and --finishes");
    }
    return options;
}

std::vector<Start> read_starts(const std::string& path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("Could not read starts: " + path);
    std::vector<Start> starts;
    int line_number = 0;
    for (std::string line; std::getline(input, line);) {
        ++line_number;
        if (line.find_first_not_of(" \r\t") == std::string::npos) continue;
        const std::string invalid = "Invalid start at line " + std::to_string(line_number);
        std::istringstream row(line);
        Start start;
        int turn, steps, passed;
        std::array<int, cell_count> board;
        if (!(row >> start.id >> start.family >> turn >> steps >> passed)) throw std::runtime_error(invalid);
        for (int& value : board) {
            if (!(row >> value)) throw std::runtime_error(invalid);
        }
        std::string extra;
        if (row >> extra || steps > 2 || passed < 0 || passed > 1 || (steps && passed) ||
            !start.position.reset(board.data(), turn, steps, passed != 0, 0) ||
            (steps && !start.position.legal_count())) {
            throw std::runtime_error(invalid);
        }
        starts.push_back(std::move(start));
    }
    if (!input.eof()) throw std::runtime_error("Failed while reading starts: " + path);
    if (starts.empty()) throw std::runtime_error("No starts in " + path);
    return starts;
}

std::uint64_t mix(std::uint64_t value) {
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

std::uint64_t position_key(const Game& position, std::uint64_t seed) {
    const auto first = position.live_cells(1);
    const auto second = position.live_cells(2);
    const auto first_walls = position.captured_cells(1);
    const auto second_walls = position.captured_cells(2);
    seed ^= position.turn() | (position.steps() << 2) | (position.passed() << 4) | (position.outcome() << 5);
    return mix(seed ^ first.low ^ std::rotl(first.high, 8) ^ std::rotl(second.low, 16) ^
        std::rotl(second.high, 24) ^ std::rotl(first_walls.low, 32) ^ std::rotl(first_walls.high, 40) ^
        std::rotl(second_walls.low, 48) ^ std::rotl(second_walls.high, 56));
}

bool equal(detail::Bits a, detail::Bits b) {
    return a.low == b.low && a.high == b.high;
}

bool same_position(const Game& a, const Game& b) {
    return a.turn() == b.turn() && a.steps() == b.steps() && a.passed() == b.passed() &&
        a.outcome() == b.outcome() && equal(a.live_cells(1), b.live_cells(1)) &&
        equal(a.live_cells(2), b.live_cells(2)) && equal(a.captured_cells(1), b.captured_cells(1)) &&
        equal(a.captured_cells(2), b.captured_cells(2));
}

struct RankedPosition {
    Game position;
    double score;
    std::uint64_t key;
};

struct Beam {
    std::array<RankedPosition, max_width> positions;
    int count = 0;
    int capacity = 1;

    void reset(int limit) {
        count = 0;
        capacity = limit;
    }

    void keep(const Game& position, double score, std::uint64_t seed) {
        if (count == capacity && score < positions[count - 1].score) return;
        const auto key = position_key(position, seed);
        int index = 0;
        for (; index < count; ++index) {
            const auto& other = positions[index];
            if (score > other.score || (score == other.score && key > other.key)) break;
            if (score == other.score && key == other.key && same_position(position, other.position)) return;
        }
        if (index == capacity) return;
        count = std::min(count + 1, capacity);
        for (int slot = count - 1; slot > index; --slot) positions[slot] = positions[slot - 1];
        positions[index] = {position, score, key};
    }
};

struct TurnScratch {
    Beam partial[2];
    Beam finished;

    const Beam& collect(const Game& start, int side, int width_limit, int finish_limit, std::uint64_t seed) {
        finished.reset(finish_limit);
        if (start.outcome() || start.turn() != side) {
            finished.keep(start, evaluate(start, side), seed);
            return finished;
        }

        auto* current = &partial[0];
        auto* next = &partial[1];
        current->reset(width_limit);
        current->keep(start, evaluate(start, side), seed);
        while (current->count) {
            next->reset(width_limit);
            for (int index = 0; index < current->count; ++index) {
                const auto& position = current->positions[index].position;
                const int first = position.steps() == 0 ? -1 : 0;
                const int count = position.legal_count();
                for (int rank = first; rank < count; ++rank) {
                    Game after = position;
                    const int action = rank < 0 ? pass : position.action_at(rank);
                    if (!after.play(action)) continue;
                    if (after.outcome() == side) {
                        finished.reset(finish_limit);
                        finished.keep(after, mate_score, seed);
                        return finished;
                    }
                    auto& destination = after.outcome() || after.turn() != side ? finished : *next;
                    destination.keep(after, evaluate(after, side), seed);
                }
            }
            std::swap(current, next);
        }
        return finished;
    }
};

// No beam pruning. If every remaining action must be a capture, skip placements.
bool exact_winning_turn(const Game& position, int side) {
    if (position.outcome()) return position.outcome() == side;
    if (position.turn() != side) return false;
    const int marks = detail::count(position.live_cells(3 - side));
    const int remaining = 3 - position.steps();
    if (!marks || marks > remaining) return false;
    const int captures = position.capture_count();
    if (marks == 1 && captures) return true;
    for (int rank = 0; rank < captures; ++rank) {
        Game after = position;
        after.play(position.capture_at(rank));
        if (exact_winning_turn(after, side)) return true;
    }
    if (marks == remaining) return false;
    const auto enemy = position.live_cells(3 - side);
    const int count = position.legal_count();
    for (int rank = 0; rank < count; ++rank) {
        const int action = position.action_at(rank);
        if (enemy & detail::square(action)) continue;
        Game after = position;
        after.play(action);
        if (exact_winning_turn(after, side)) return true;
    }
    return false;
}

// Does any completion of the actor's turn survive every immediate reply?
bool exact_surviving_turn(const Game& position, int side) {
    if (position.outcome()) return position.outcome() != 3 - side;
    if (position.turn() != side) return !exact_winning_turn(position, 3 - side);
    if (detail::count(position.live_cells(side)) > 3) return true;
    const int count = position.legal_count();
    for (int rank = 0; rank < count; ++rank) {
        Game after = position;
        after.play(position.action_at(rank));
        if (exact_surviving_turn(after, side)) return true;
    }
    return false;
}

struct Candidate {
    Game after;
    int action;
    double static_score;
    double reference_score = -mate_score;
    bool exact_win = false;
    bool exact_safe = false;
};

double reference_score(const Game& after, int side, const Options& options,
    TurnScratch& own, TurnScratch& reply) {
    const auto& finishes = own.collect(after, side, options.width, options.finishes, options.seed);
    double best = -mate_score;
    for (int index = 0; index < finishes.count; ++index) {
        const auto& position = finishes.positions[index].position;
        if (position.outcome()) {
            best = std::max(best, finishes.positions[index].score);
            if (best == mate_score) break;
            continue;
        }
        const auto& answers = reply.collect(position, 3 - side, options.width, 1, options.seed);
        if (answers.count) best = std::max(best, -answers.positions[0].score);
    }
    return best;
}

void write_string(std::ostream& output, std::string_view value) {
    output << '"';
    constexpr std::string_view hex = "0123456789abcdef";
    for (const unsigned char character : value) {
        if (character == '"' || character == '\\') output << '\\' << character;
        else if (character < 32) output << "\\u00" << hex[character >> 4] << hex[character & 15];
        else output << character;
    }
    output << '"';
}

const Candidate& best_reference(std::span<const Candidate> candidates) {
    return *std::max_element(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        return a.reference_score < b.reference_score;
    });
}

void write_shortlist(std::ostream& output, std::span<const Candidate> shortlist, double best, bool safety_checked) {
    const auto& top = best_reference(shortlist);
    const double regret = best - top.reference_score;
    output << "{\"best_action\":" << top.action << ",\"best_ref\":" << top.reference_score
        << ",\"within_one\":" << (regret <= 1.0 + 1e-9) << ",\"regret\":";
    if (std::abs(best) == mate_score || std::abs(top.reference_score) == mate_score) output << "null";
    else output << regret;
    output << ",\"has_exact_win\":" << std::ranges::any_of(shortlist, &Candidate::exact_win)
        << ",\"has_exact_safe\":";
    if (safety_checked) output << std::ranges::any_of(shortlist, &Candidate::exact_safe);
    else output << "null";
    output << '}';
}

std::string audit(const Start& start, const Options& options, TurnScratch& own, TurnScratch& reply) {
    const auto& position = start.position;
    const int side = position.turn();
    const int marks = detail::count(position.live_cells(side));
    const bool safety_checked = marks >= 1 && marks <= 3;
    const int count = position.legal_count();
    const int first = position.steps() == 0 ? -1 : 0;
    std::vector<Candidate> candidates;
    candidates.reserve(count - first);
    for (int rank = first; rank < count; ++rank) {
        const int action = rank < 0 ? pass : position.action_at(rank);
        Game after = position;
        if (!after.play(action)) continue;
        auto& candidate = candidates.emplace_back(Candidate{after, action, evaluate(after, side)});
        candidate.reference_score = reference_score(after, side, options, own, reply);
        candidate.exact_win = exact_winning_turn(after, side);
        if (safety_checked) candidate.exact_safe = exact_surviving_turn(after, side);
    }
    std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        return a.static_score > b.static_score;
    });

    const std::span<const Candidate> ranked(candidates);
    const auto& best = best_reference(ranked);
    std::ostringstream output;
    output << std::boolalpha << std::setprecision(12) << "{\"id\":";
    write_string(output, start.id);
    output << ",\"family\":";
    write_string(output, start.family);
    output << ",\"turn\":" << side << ",\"steps\":" << position.steps() << ",\"passed\":" << position.passed()
        << ",\"legal\":" << ranked.size() << ",\"legal_cells\":" << count << ",\"bypass\":";
    if (ranked.front().after.outcome() == side) output << "\"immediate_win\"";
    else if (ranked.size() == 1) output << "\"single_action\"";
    else output << "null";
    output << ",\"best_action\":" << best.action << ",\"best_ref\":" << best.reference_score
        << ",\"exact_win_count\":" << std::ranges::count_if(ranked, &Candidate::exact_win)
        << ",\"exact_safe_count\":";
    if (safety_checked) output << std::ranges::count_if(ranked, &Candidate::exact_safe);
    else output << "null";
    output << ",\"top4\":";
    write_shortlist(output, ranked.first(std::min<std::size_t>(ranked.size(), 4)), best.reference_score, safety_checked);
    output << ",\"top8\":";
    write_shortlist(output, ranked.first(std::min<std::size_t>(ranked.size(), 8)), best.reference_score, safety_checked);
    output << ",\"candidates\":[";
    for (std::size_t index = 0; index < ranked.size(); ++index) {
        const auto& candidate = ranked[index];
        if (index) output << ',';
        output << "{\"action\":" << candidate.action << ",\"static\":" << candidate.static_score
            << ",\"ref\":" << candidate.reference_score << ",\"exact_win\":" << candidate.exact_win
            << ",\"exact_safe\":";
        if (safety_checked) output << candidate.exact_safe;
        else output << "null";
        output << '}';
    }
    output << "]}";
    return std::move(output).str();
}

int run(const Options& options) {
    const auto starts = read_starts(options.starts);
    std::ofstream output(options.out);
    if (!output) throw std::runtime_error("Could not open output: " + options.out);
    std::vector<std::string> records(starts.size());
    std::atomic<std::size_t> next = 0;
    const auto count = std::min<std::size_t>(starts.size(), options.workers);
    std::vector<std::jthread> workers;
    workers.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        workers.emplace_back([&] {
            TurnScratch own, reply;
            for (auto index = next.fetch_add(1); index < starts.size(); index = next.fetch_add(1)) {
                records[index] = audit(starts[index], options, own, reply);
            }
        });
    }
    for (auto& worker : workers) worker.join();
    for (const auto& record : records) output << record << '\n';
    output.close();
    if (!output) throw std::runtime_error("Could not finish writing output: " + options.out);
    std::cout << "Audited " << starts.size() << " positions using " << count << " workers.\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    try {
        return run(parse_options(argc, argv));
    } catch (const std::exception& error) {
        std::cerr << "reply_audit: " << error.what() << '\n';
        return 1;
    }
}

#include "training_record.hpp"

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using virus_war::cell_count;
using virus_war::training::Record;

constexpr unsigned bucket_count = 32768;
struct Position {
    std::string id;
    int steps;
    int passed;
    std::array<std::int8_t, cell_count> board;
    std::array<std::int8_t, cell_count> transposed;
    bool matched = false;
};

unsigned hash(const std::int8_t* board, int steps, int passed) {
    auto value = static_cast<unsigned long long>(steps + 3 * passed);
    for (const int offset : {0, 17, 39, 63, 82, 92}) {
        unsigned long long block;
        std::memcpy(&block, board + offset, sizeof(block));
#ifdef VIRUS_WAR_BMI2
        value = _mm_crc32_u64(value, block);
#else
        value = (value ^ block) * 1099511628211ull;
#endif
    }
    return static_cast<unsigned>((value ^ (value >> 32)) & (bucket_count - 1));
}

std::vector<Position> load(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("Could not open candidate positions");
    std::vector<Position> result;
    std::string id, family;
    int side, steps, passed;
    while (input >> id >> family >> side >> steps >> passed) {
        Position p{id, steps, passed, {}, {}};
        if (side < 1 || side > 2 || steps < 0 || steps > 2 || passed < 0 || passed > 1) {
            throw std::runtime_error("Invalid candidate context");
        }
        for (int i = 0; i < cell_count; ++i) {
            int mark;
            if (!(input >> mark) || mark < -2 || mark > 2) throw std::runtime_error("Invalid candidate board");
            const int cell = side == 1 ? i : cell_count - 1 - i;
            const int owner = mark < 0 ? -mark : mark;
            const int relative = owner == 0 ? 0 : owner == side ? 1 : 2;
            p.board[cell] = static_cast<std::int8_t>(mark < 0 ? -relative : relative);
            p.transposed[(cell % 10) * 10 + cell / 10] = p.board[cell];
        }
        result.push_back(p);
    }
    if (!input.eof() || result.empty()) throw std::runtime_error("Invalid or empty candidate file");
    return result;
}
}

int main(int argc, char** argv) {
    try {
        if (argc != 4) throw std::invalid_argument("Usage: filter-training-positions candidates.tsv data-dir hits.txt");
        auto positions = load(argv[1]);
        std::vector<std::vector<unsigned>> buckets(bucket_count);
        for (unsigned i = 0; i < positions.size(); ++i) {
            const auto& p = positions[i];
            const unsigned a = hash(p.board.data(), p.steps, p.passed);
            const unsigned b = hash(p.transposed.data(), p.steps, p.passed);
            buckets[a].push_back(i);
            if (a != b) buckets[b].push_back(i);
        }

        std::uint64_t scanned = 0;
        std::vector<Record> rows(65536);
        for (const auto& entry : std::filesystem::directory_iterator(argv[2])) {
            if (entry.path().extension() != ".bin") continue;
            std::ifstream shard(entry.path(), std::ios::binary);
            if (!shard) throw std::runtime_error("Could not open a training shard");
            while (shard.read(reinterpret_cast<char*>(rows.data()), rows.size() * sizeof(Record)) || shard.gcount()) {
                if (shard.gcount() % sizeof(Record)) throw std::runtime_error("Truncated training row");
                const auto count = static_cast<std::size_t>(shard.gcount()) / sizeof(Record);
                scanned += count;
                for (std::size_t i = 0; i < count; ++i) {
                    const auto& row = rows[i];
                    for (unsigned j : buckets[hash(row.board, row.steps_used, row.passed)]) {
                        auto& p = positions[j];
                        if (!p.matched && p.steps == row.steps_used && p.passed == row.passed &&
                            (!std::memcmp(p.board.data(), row.board, cell_count) ||
                             !std::memcmp(p.transposed.data(), row.board, cell_count))) p.matched = true;
                    }
                }
            }
            if (!shard.eof()) throw std::runtime_error("Could not scan a training shard");
        }
        if (!scanned) throw std::runtime_error("No training data found");

        std::ofstream output(argv[3]);
        if (!output) throw std::runtime_error("Could not write matching ids");
        unsigned hits = 0;
        for (const auto& p : positions) if (p.matched) {
            output << p.id << '\n';
            ++hits;
        }
        output.close();
        if (!output) throw std::runtime_error("Could not finish writing matches");
        std::cout << "{\"scanned\":" << scanned << ",\"candidates\":" << positions.size()
                  << ",\"excluded\":" << hits << "}\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

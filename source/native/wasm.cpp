#include "game.hpp"

namespace {

using UInt32 = unsigned int;
using UInt64 = unsigned long long;
static_assert(sizeof(UInt32) == 4 && sizeof(UInt64) == 8);

virus_war::Game game;
int input_cells[virus_war::cell_count];
UInt64 batch_stats[5];

int random_rank(UInt32& random, int count) {
    random = random * 1664525u + 1013904223u;
    return static_cast<int>((static_cast<UInt64>(random) * count) >> 32);
}

} // namespace

extern "C" {

void reset_game() { game.reset(); }
int* position_cells() { return input_cells; }

bool load_game(int turn, int steps, bool passed, int outcome) {
    return game.reset(input_cells, turn, steps, passed, outcome);
}

int turn() { return game.turn(); }
int steps() { return game.steps(); }
bool passed() { return game.passed(); }
int outcome() { return game.outcome(); }
int cell_at(int cell) { return game.cell_at(cell); }
int legal_count() { return game.legal_count(); }
int legal_at(int rank) { return game.action_at(rank); }
bool play(int action) { return game.play(action); }

const UInt64* stats() { return batch_stats; }

void run_batch(UInt32 start, UInt32 count, UInt32 seed, bool capture) {
    UInt64 results[3]{};
    UInt64 actions = 0;
    UInt64 passes = 0;
    for (UInt32 game_index = 0; game_index < count; ++game_index) {
        // Derive each match seed from its index so worker partitioning has no effect.
        UInt32 random = seed ^ ((start + game_index + 1u) * 0x9e3779b9u);
        virus_war::Game match;
        while (!match.outcome()) {
            ++actions;
            const int move_count = match.legal_count();
            if (move_count == 0) {
                match.play(virus_war::pass);
                ++passes;
                continue;
            }

            const int capture_count = capture ? match.capture_count() : 0;
            const int action = capture_count
                ? match.capture_at(random_rank(random, capture_count))
                : match.action_at(random_rank(random, move_count));
            match.play(action);
        }
        ++results[match.outcome() - 1];
    }

    for (int index = 0; index < 3; ++index) batch_stats[index] = results[index];
    batch_stats[3] = actions;
    batch_stats[4] = passes;
}

} // extern "C"

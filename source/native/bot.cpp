#include "hybrid_search.hpp"

#include <array>
#include <chrono>
#include <iostream>
#include <string_view>

namespace {

using namespace virus_war;

bool read_position(char* const inputs[], Game& position) {
    const std::string_view board = inputs[0];
    const std::string_view turn = inputs[1];
    const std::string_view steps = inputs[2];
    const std::string_view passed = inputs[3];
    if (board.size() != cell_count || (turn != "1" && turn != "2") ||
        (steps != "0" && steps != "1" && steps != "2") ||
        (passed != "0" && (passed != "1" || steps != "0"))) {
        return false;
    }

    std::array<int, cell_count> cells;
    for (int index = 0; index < cell_count; ++index) {
        const char digit = board[index];
        if (digit < '0' || digit > '4') return false;
        cells[index] = digit - '2';
    }
    return position.reset(cells.data(), turn.front() - '0', steps.front() - '0', passed == "1", 0);
}

} // namespace

int main(int argc, char* argv[]) {
    using namespace virus_war;
    using namespace pilot::hybrid_detail;

    Game position;
    if (argc != 5 || !read_position(argv + 1, position)) {
        std::cerr << "Expected a board of 100 digits (cell + 2), turn, steps and passed flag.\n";
        return 2;
    }

    constexpr unsigned seed = 42;
    constexpr auto budget = std::chrono::milliseconds(500);
    const auto deadline = std::chrono::steady_clock::now() + budget;
    const auto decision = pilot::choose_hybrid(position, deadline, seed, phased_depth, true, phased_widths,
                                               false, cached_reach_options);
    if (decision.size < 1 || decision.size > 3 - position.steps()) {
        std::cerr << "Search did not return a complete turn.\n";
        return 1;
    }

    std::cout << '[';
    for (int index = 0; index < decision.size; ++index) {
        if (index != 0) std::cout << ',';
        std::cout << decision.actions[index];
    }
    std::cout << "]\n";
}

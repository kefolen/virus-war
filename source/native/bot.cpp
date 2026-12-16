#include "graph_mcts.hpp"
#include "hybrid_search.hpp"

#include <array>
#include <chrono>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>

namespace {

using namespace virus_war;
namespace mcts = pilot::full_turn_mcts;
constexpr unsigned seed = 42;

bool read_position(std::string_view board, int turn, int steps, int passed, int outcome, Game& position) {
    if (board.size() != cell_count || turn < 1 || turn > 2 || steps < 0 || steps > 3 ||
        outcome < 0 || outcome > draw || (!outcome && steps == 3) ||
        (passed != 0 && (passed != 1 || steps != 0))) {
        return false;
    }
    std::array<int, cell_count> cells;
    for (int index = 0; index < cell_count; ++index) {
        const char digit = board[index];
        if (digit < '0' || digit > '4') return false;
        cells[index] = digit - '2';
    }
    return position.reset(cells.data(), turn, steps, passed == 1, outcome) &&
        (!steps || outcome || position.legal_count());
}

bool read_position(char* const inputs[], Game& position) {
    const std::string_view turn = inputs[1];
    const std::string_view steps = inputs[2];
    const std::string_view passed = inputs[3];
    if ((turn != "1" && turn != "2") ||
        (steps != "0" && steps != "1" && steps != "2") ||
        (passed != "0" && (passed != "1" || steps != "0"))) {
        return false;
    }

    return read_position(inputs[0], turn.front() - '0', steps.front() - '0', passed.front() - '0', 0, position);
}

bool read_position(std::istream& input, Game& position, bool read_outcome = false) {
    std::string board;
    int turn, steps, passed, outcome = 0;
    return (input >> board >> turn >> steps >> passed) && (!read_outcome || (input >> outcome)) &&
        read_position(board, turn, steps, passed, outcome, position);
}

void write_actions(const pilot::Decision& decision) {
    std::cout << '[';
    for (int index = 0; index < decision.size; ++index) {
        if (index != 0) std::cout << ',';
        std::cout << decision.actions[index];
    }
    std::cout << ']';
}

bool handle_command(mcts::Session& session, std::istream& input) {
    std::string command;
    if (!(input >> command)) return false;
    if (command == "reset") {
        if (!(input >> std::ws).eof()) return false;
        session.reset();
        std::cout << "{\"ok\":true}";
        return true;
    }

    Game position;
    if (command == "commit") {
        if (!read_position(input, position, true) || (!position.outcome() && position.steps()) ||
            !(input >> std::ws).eof()) return false;
        const auto pruned = session.commit(position);
        std::cout << "{\"ok\":true,\"pruned\":" << pruned << ",\"storedNodes\":" << session.stored_nodes() << '}';
        return true;
    }

    if (command != "choose" && command != "ponder" && command != "prefix") return false;
    unsigned budget_ms;
    if (!(input >> budget_ms) || !budget_ms || budget_ms > 5000 || !read_position(input, position)) return false;
    const auto deadline = mcts::Clock::now() + std::chrono::milliseconds(budget_ms);
    mcts::Metrics metrics;
    if (command == "prefix") {
        std::array<int, 2> actions;
        std::size_t size = 0;
        int action;
        while (input >> action) {
            if (size == actions.size() || action < 0 || action >= cell_count) return false;
            actions[size++] = action;
        }
        if (!input.eof() || !size) return false;
        const auto prefix = mcts::PackedTurn::pack(std::span(actions).first(size));
        try {
            session.ponder(position, prefix, deadline, seed, metrics);
        } catch (const std::invalid_argument&) {
            return false;
        }
    } else {
        if (!(input >> std::ws).eof()) return false;
        if (command == "choose") {
            const auto decision = session.choose(position, deadline, seed, metrics);
            if (decision.size < 1 || decision.size > 3 - position.steps()) return false;
            write_actions(decision);
            return true;
        }
        session.ponder(position, deadline, seed, metrics);
    }
    std::cout << "{\"ok\":true,\"reusedRoot\":" << (metrics.reused_root ? "true" : "false")
              << ",\"simulations\":" << metrics.simulations << ",\"storedNodes\":" << session.stored_nodes() << '}';
    return true;
}

int run_mcts_session() {
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);
    mcts::Session session(true, true);
    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream input(line);
        if (!handle_command(session, input)) std::cout << "{\"error\":\"Invalid MCTS command\"}";
        std::cout << std::endl;
    }
    return 0;
}

} // namespace

int main(int argc, char* argv[]) {
    using namespace virus_war;
    using namespace pilot::hybrid_detail;

    if (argc == 2 && std::string_view(argv[1]) == "--mcts-session") return run_mcts_session();

    Game position;
    if (argc != 5 || !read_position(argv + 1, position)) {
        std::cerr << "Expected a board of 100 digits (cell + 2), turn, steps and passed flag.\n";
        return 2;
    }

    constexpr auto budget = std::chrono::milliseconds(500);
    const auto deadline = std::chrono::steady_clock::now() + budget;
    const auto decision = pilot::choose_hybrid(position, deadline, seed, phased_depth, true, phased_widths,
                                               false, cached_reach_options);
    if (decision.size < 1 || decision.size > 3 - position.steps()) {
        std::cerr << "Search did not return a complete turn.\n";
        return 1;
    }

    write_actions(decision);
    std::cout << '\n';
}

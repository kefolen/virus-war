#pragma once

#include <cassert>
#include <cstdint>
#include <span>

namespace virus_war::pilot::full_turn_mcts {

struct PackedTurn {
    static constexpr std::uint32_t first_mask = 0x7f;
    static constexpr std::uint32_t second_mask = 0x3fff;

    constexpr PackedTurn() = default;

    static constexpr PackedTurn pack(std::span<const int> actions) {
        assert(actions.size() <= max_actions);
        if (actions.size() > max_actions) return {};

        std::uint32_t bits = 0;
        for (unsigned index = 0; index < actions.size(); ++index) {
            const int action = actions[index];
            assert(action >= -1 && action < cell_count);
            if (action < -1 || action >= cell_count) return {};
            const auto code = action == -1 ? pass_code : static_cast<std::uint32_t>(action + 1);
            bits |= code << (bits_per_action * index);
        }
        return PackedTurn(bits);
    }

    constexpr unsigned size() const {
        if (bits_ > second_mask) return 3;
        if (bits_ > first_mask) return 2;
        return bits_ != 0;
    }

    constexpr int action(unsigned index) const {
        const auto length = size();
        assert(index < length);
        if (index >= length) return -1;
        const auto code = (bits_ >> (bits_per_action * index)) & first_mask;
        return code == pass_code ? -1 : static_cast<int>(code) - 1;
    }

    constexpr std::uint32_t bits() const { return bits_; }

    constexpr bool starts_with(PackedTurn prefix) const {
        const auto mask = (std::uint32_t{1} << (bits_per_action * prefix.size())) - 1;
        return (bits_ & mask) == prefix.bits_;
    }

    // Return the final count actions in their original order.
    constexpr PackedTurn suffix(unsigned count) const {
        const auto length = size();
        assert(count <= length);
        if (count > length) return {};
        return PackedTurn(bits_ >> (bits_per_action * (length - count)));
    }

private:
    static constexpr unsigned max_actions = 3;
    static constexpr unsigned bits_per_action = 7;
    static constexpr int cell_count = 100;
    static constexpr std::uint32_t pass_code = 101;

    constexpr explicit PackedTurn(std::uint32_t bits) : bits_(bits) {}

    std::uint32_t bits_ = 0;
};

static_assert(sizeof(PackedTurn) == 4);

} // namespace virus_war::pilot::full_turn_mcts

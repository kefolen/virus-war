#pragma once

#include <array>
#include <bit>
#include <cstdint>

#include "tuning_bot.hpp"

namespace virus_war::training {

#pragma pack(push, 1)
struct Record {
    std::uint32_t group;
    std::uint8_t label;
    std::uint8_t steps_used;
    std::uint8_t passed;
    std::uint8_t reserved;
    std::int8_t board[cell_count];
    std::uint8_t own_targets[13];
    std::uint8_t enemy_targets[13];
    float features[16];
};
#pragma pack(pop)

static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(float) == 4 && sizeof(Record) == 198);

using detail::Bits;
using detail::count;
using detail::full;
using detail::square;
using detail::vicinity;
using tuning::detail_eval::active;
using tuning::detail_eval::opening_corner;

inline Bits reachable(Bits seeds, Bits passable) {
    Bits reached = seeds;
    while (seeds) {
        seeds = vicinity(seeds) & passable & ~reached;
        reached |= seeds;
    }
    return reached;
}

inline std::array<int, 2> nearer_empty(Bits own, Bits enemy, Bits empty, Bits own_corner, Bits enemy_corner) {
    Bits unseen_own = empty, unseen_enemy = empty, unclaimed = empty;
    std::array<int, 2> result{};
    while (unclaimed && (own || enemy || own_corner || enemy_corner)) {
        own = (vicinity(own) | own_corner) & unseen_own;
        enemy = (vicinity(enemy) | enemy_corner) & unseen_enemy;
        own_corner = {};
        enemy_corner = {};
        result[0] += count(own & ~enemy & unclaimed);
        result[1] += count(enemy & ~own & unclaimed);
        unclaimed &= ~(own | enemy);
        unseen_own &= ~own;
        unseen_enemy &= ~enemy;
    }
    return result;
}

inline int threatened_anchors(Bits own, Bits captured, Bits enemy_targets) {
    const Bits threatened = own & enemy_targets;
    if (!threatened) return 0;
    Bits touched = vicinity(threatened) & captured;
    Bits vulnerable;
    while (touched) {
        const Bits start = square(detail::select(touched, 0));
        const Bits component = reachable(start, captured);
        const Bits anchors = vicinity(component) & own;
        if ((anchors & threatened) && count(anchors) == 1) vulnerable |= anchors;
        touched &= ~component;
    }
    return count(vulnerable);
}

inline Record make_record(const Game& position, std::uint32_t group = 0) {
    Record record{};
    record.group = group;
    record.steps_used = static_cast<std::uint8_t>(position.steps());
    record.passed = static_cast<std::uint8_t>(position.passed());
    const int actor = position.turn(), enemy = 3 - actor;
    const Bits empty = position.empty_cells();
    const Bits live[] = {position.live_cells(actor), position.live_cells(enemy)};
    const Bits captured[] = {position.captured_cells(actor), position.captured_cells(enemy)};
    const Bits fronts[] = {active(live[0], captured[0]), active(live[1], captured[1])};
    const Bits corners[] = {opening_corner(live[0], captured[1], empty, actor),
                            opening_corner(live[1], captured[0], empty, enemy)};
    const Bits targets[] = {(vicinity(fronts[0]) | corners[0]) & (empty | live[1]),
                            (vicinity(fronts[1]) | corners[1]) & (empty | live[0])};
    const auto territory = nearer_empty(fronts[0], fronts[1], empty, corners[0], corners[1]);
    for (int side = 0; side < 2; ++side) {
        const int other = 1 - side;
        const Bits invasion = reachable(live[other] | corners[other], full & ~captured[side]);
        const int values[] = {count(live[side]), count(fronts[side] & captured[side]),
                              count(targets[side] & empty), count(targets[side] & live[other]),
                              territory[side], count(live[side] & ~invasion),
                              threatened_anchors(live[side], captured[side], targets[other])};
        for (int i = 0; i < 7; ++i) record.features[7 * side + i] = values[i] / 100.0f;
    }
    record.features[14] = (3 - position.steps()) / 3.0f;
    record.features[15] = static_cast<float>(position.passed());

    for (int cell = 0; cell < cell_count; ++cell) {
        const Bits bit = square(actor == 1 ? cell : cell_count - 1 - cell);
        if (bit & live[0]) record.board[cell] = 1;
        else if (bit & live[1]) record.board[cell] = 2;
        else if (bit & captured[0]) record.board[cell] = -1;
        else if (bit & captured[1]) record.board[cell] = -2;
        const auto mask = static_cast<std::uint8_t>(1u << (cell % 8));
        if (bit & targets[0]) record.own_targets[cell / 8] |= mask;
        if (bit & targets[1]) record.enemy_targets[cell / 8] |= mask;
    }
    return record;
}

} // namespace virus_war::training

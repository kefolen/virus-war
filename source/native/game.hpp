#pragma once

#ifndef __wasm__
#include <bit>
#endif

#ifdef VIRUS_WAR_BMI2
#include <immintrin.h>
#endif

namespace virus_war {

inline constexpr int width = 10;
inline constexpr int cell_count = width * width;
inline constexpr int pass = -1;
inline constexpr int draw = 3;

namespace detail {

using Word = unsigned long long;
static_assert(sizeof(Word) == 8);

#ifndef __wasm__
inline constexpr int position_hash_words = 8;
inline constexpr int position_hash_rotation = 13;

constexpr Word position_hash_mix(Word value) {
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

constexpr Word position_hash_word(Word mixed, int index) {
    return std::rotl(mixed, position_hash_rotation * (position_hash_words - 1 - index));
}
#endif

struct Bits {
    Word low = 0;
    Word high = 0;

    constexpr explicit operator bool() const { return low != 0 || high != 0; }
};

constexpr Bits operator|(Bits a, Bits b) { return {a.low | b.low, a.high | b.high}; }
constexpr Bits operator&(Bits a, Bits b) { return {a.low & b.low, a.high & b.high}; }
constexpr Bits operator~(Bits a) { return {~a.low, ~a.high}; }
constexpr void operator|=(Bits& a, Bits b) { a = a | b; }
constexpr void operator&=(Bits& a, Bits b) { a = a & b; }

template<int amount>
constexpr Bits shift_down(Bits bits) {
    return {bits.low << amount, (bits.high << amount) | (bits.low >> (64 - amount))};
}

template<int amount>
constexpr Bits shift_up(Bits bits) {
    return {(bits.low >> amount) | (bits.high << (64 - amount)), bits.high >> amount};
}

constexpr Bits square(int cell) {
    if (cell < 64) return {Word{1} << cell, 0};
    return {0, Word{1} << (cell - 64)};
}

constexpr Bits column(int file) {
    Bits bits;
    for (int cell = file; cell < cell_count; cell += width) bits |= square(cell);
    return bits;
}

inline constexpr Bits full = {~Word{0}, (Word{1} << (cell_count - 64)) - 1};
inline constexpr Bits can_go_left = ~column(0);
inline constexpr Bits can_go_right = ~column(width - 1);

// Include the input cells. The caller masks them out with the available cells
// or with the captured cells it has yet to visit.
constexpr Bits vicinity(Bits source) {
    const Bits wide = source | shift_up<1>(source & can_go_left) | shift_down<1>(source & can_go_right);
    return wide | shift_up<width>(wide) | shift_down<width>(wide);
}

inline int count(Word bits) {
#ifdef __wasm__
    return __builtin_popcountll(bits);
#else
    return std::popcount(bits);
#endif
}

inline int first(Word bits) {
#ifdef __wasm__
    return __builtin_ctzll(bits);
#else
    return std::countr_zero(bits);
#endif
}

inline int count(Bits bits) { return count(bits.low) + count(bits.high); }

inline int select(Word bits, int rank) {
    if (rank < 0 || rank >= 64) return pass;
#ifdef VIRUS_WAR_BMI2
    bits = _pdep_u64(Word{1} << rank, bits);
#else
    while (rank-- > 0) bits &= bits - 1;
#endif
    if (!bits) return pass;
    return first(bits);
}

inline int select(Bits bits, int rank) {
    const int low_count = count(bits.low);
    if (rank < low_count) return select(bits.low, rank);
    const int high_bit = select(bits.high, rank - low_count);
    return high_bit == pass ? pass : high_bit + 64;
}

} // namespace detail

// A copyable position for untimed games. Cells have the same indices and
// values as in lib/game.ts. Draw is encoded as 3.
class Game {
public:
    void reset() { *this = Game{}; }

    bool reset(const int* board, int turn, int steps, bool passed, int outcome) {
        if (!board || turn < 1 || turn > 2 || steps < 0 || steps > 3 || outcome < 0 || outcome > draw) return false;

        Game next;
        next.side_ = turn - 1;
        next.steps_ = steps;
        next.passed_ = passed;
        next.outcome_ = outcome;
        for (int cell = 0; cell < cell_count; ++cell) {
            const int value = board[cell];
            if (value < -2 || value > 2) return false;
            if (!value) continue;
            const detail::Bits bit = detail::square(cell);
            next.empty_ &= ~bit;
            if (value > 0) next.live_[value - 1] |= bit;
            else next.captured_[-value - 1] |= bit;
        }
#ifndef __wasm__
        next.rebuild_board_hash();
#endif
        next.rebuild_targets();
        *this = next;
        return true;
    }

    int turn() const { return side_ + 1; }
    int steps() const { return steps_; }
    bool passed() const { return passed_; }
    int outcome() const { return outcome_; }
    detail::Bits live_cells(int side) const { return live_[side - 1]; }
    detail::Bits captured_cells(int side) const { return captured_[side - 1]; }
    detail::Bits empty_cells() const { return empty_; }
    // These caches describe the current player's reach and legal actions.
    detail::Bits reached_cells() const { return reached_; }
    detail::Bits legal_targets() const { return targets_; }

#ifndef __wasm__
    unsigned position_state() const {
        return static_cast<unsigned>(turn() + 4 * steps() + 16 * outcome() + 64 * passed());
    }

    detail::Word position_hash() const {
        using namespace detail;
        const auto state = std::rotl(position_hash_mix(position_state()), position_hash_rotation * position_hash_words);
        return position_hash_mix(state ^ board_hash_);
    }
#endif

    int cell_at(int cell) const {
        if (cell < 0 || cell >= cell_count) return 0;
        const detail::Bits bit = detail::square(cell);
        if (live_[0] & bit) return 1;
        if (live_[1] & bit) return 2;
        if (captured_[0] & bit) return -1;
        if (captured_[1] & bit) return -2;
        return 0;
    }

    int legal_count() const { return detail::count(targets_); }
    int action_at(int rank) const { return detail::select(targets_, rank); }
    int capture_count() const { return detail::count(targets_ & live_[1 - side_]); }
    int capture_at(int rank) const { return detail::select(targets_ & live_[1 - side_], rank); }

    bool play(int action) {
        if (outcome_) return false;
        if (action == pass) {
            if (steps_) return false;
            if (passed_) finish(draw);
            else {
                passed_ = true;
                handoff();
            }
            return true;
        }
        if (action < 0 || action >= cell_count) return false;
        const detail::Bits bit = detail::square(action);
        if (!(targets_ & bit)) return false;

        const int opponent = 1 - side_;
        const bool captured = bool(live_[opponent] & bit);
        if (captured) {
#ifndef __wasm__
            update_board_hash(live_[opponent], bit, 2 * opponent);
            update_board_hash(captured_[side_], bit, 4 + 2 * side_);
#endif
            live_[opponent] &= ~bit;
            captured_[side_] |= bit;
        } else {
#ifndef __wasm__
            update_board_hash(live_[side_], bit, 2 * side_);
#endif
            empty_ &= ~bit;
            live_[side_] |= bit;
        }
        ++steps_;
        passed_ = false;
        if (captured && !live_[opponent]) finish(turn());
        else if (steps_ == 3) handoff();
        else {
            // The available targets can only grow after the selected cell is
            // removed. Previously reached sources stay connected this turn.
            targets_ &= ~bit;
            expand(bit);
            if (!targets_) handoff();
        }
        return true;
    }

private:
    detail::Bits live_[2]{};
    detail::Bits captured_[2]{};
    detail::Bits empty_ = detail::full;
    detail::Bits reached_{};
    detail::Bits targets_ = detail::square(0);
    int side_ = 0;
    int steps_ = 0;
    bool passed_ = false;
    int outcome_ = 0;

#ifndef __wasm__
    // XOR of the eight board-word contributions in the position key's order.
    // State (turn, steps, outcome and pass) is applied when the key is read.
    detail::Word board_hash_ = 0;

    void rebuild_board_hash() {
        using namespace detail;
        board_hash_ = 0;
        for (int side = 0; side < 2; ++side) {
            board_hash_ ^= position_hash_word(position_hash_mix(live_[side].low), 2 * side);
            board_hash_ ^= position_hash_word(position_hash_mix(live_[side].high), 2 * side + 1);
            board_hash_ ^= position_hash_word(position_hash_mix(captured_[side].low), 4 + 2 * side);
            board_hash_ ^= position_hash_word(position_hash_mix(captured_[side].high), 5 + 2 * side);
        }
    }

    void update_board_hash(detail::Bits before, detail::Bits bit, int low_word) {
        using namespace detail;
        // A legal action toggles one bit in each changed field. Mixing the
        // old/new word difference removes its old contribution and adds the new.
        const int index = low_word + (bit.low == 0);
        const auto word = bit.low ? before.low : before.high;
        const auto mask = bit.low ? bit.low : bit.high;
        board_hash_ ^= position_hash_word(position_hash_mix(word) ^ position_hash_mix(word ^ mask), index);
    }
#endif

    void finish(int outcome) {
        outcome_ = outcome;
        reached_ = {};
        targets_ = {};
    }

    void handoff() {
        side_ = 1 - side_;
        steps_ = 0;
        rebuild_targets();
    }

    void rebuild_targets() {
        reached_ = {};
        targets_ = {};
        if (outcome_) return;
        if (live_[side_]) expand(live_[side_]);
        else if (!captured_[1 - side_]) {
            targets_ = detail::square(side_ == 0 ? 0 : cell_count - 1) & empty_;
        }
    }

    void expand(detail::Bits frontier) {
        const detail::Bits available = empty_ | live_[1 - side_];
        const detail::Bits own_captured = captured_[side_];
        do {
            reached_ |= frontier;
            const detail::Bits neighboring = detail::vicinity(frontier);
            targets_ |= neighboring & available;
            frontier = neighboring & own_captured & ~reached_;
        } while (frontier);
    }
};

} // namespace virus_war

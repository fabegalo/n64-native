#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#define N64_RSP_SSE2 1
#endif
#if defined(_MSC_VER)
#define N64_RSP_INLINE __forceinline
#else
#define N64_RSP_INLINE inline __attribute__((always_inline))
#endif

namespace n64 {
struct Rsp {
    bool halted = true, broken = false, interrupt = false, single = false, on_break = false;
    bool semaphore = false;
    bool bubble = false;
    uint64_t ticks = 0, last_load = 0, retired = 0;
    std::array<uint64_t, 32> scalar_ready{}, vector_ready{};
    uint32_t pc = 0, next = 4, signals = 0, phase = 0;
    struct Dma {
        uint32_t local = 0, dram = 0, length = 0, remaining = 0;
        uint32_t rows = 0, skip = 0, load_start = 0;
        bool to_ram = false;
    } dma, queued;
    uint32_t transfers = 0;
    // IMEM can hold a task loader and a separately replaced payload.
    std::array<uint16_t, 1024> image_base{}, image_end{};
    std::array<uint8_t, 1024> variant{};
    uint64_t task_instructions = 0;
    uint32_t image_matches = 0;
    void start_dma() {
        dma = queued;
        queued.remaining = 0;
    }
    std::array<uint32_t, 32> r{};
    uint32_t known = 1;
    using Vector = std::array<uint16_t, 8>;
    std::array<Vector, 32> v{};
    std::array<int64_t, 8> accumulator{};
    uint16_t carry = 0;
    uint16_t comparisons = 0, divisor_hi = 0, result_hi = 0;
    uint8_t clip_equal = 0;
    bool double_precision = false;

    [[noreturn]] static void unknown_register();
    N64_RSP_INLINE uint32_t get(unsigned i) const {
        if (!(known & (1u << i))) [[unlikely]] unknown_register();
        return r[i];
    }
    void or_immediate(unsigned target, unsigned source, uint16_t bits) {
        if (known & (1u << source)) put(target, r[source] | bits);
        else if (target) known &= ~(1u << target);
    }
    void put(unsigned i, uint32_t value) {
        if (i) {
            r[i] = value;
            known |= 1u << i;
        }
    }
    static unsigned lane_index(unsigned i, unsigned e) {
        return e >= 8 ? e & 7 : e >= 4 ? (i & 4) | (e & 3) : e >= 2 ? (i & 6) | (e & 1) : i;
    }

    uint32_t vector_word(unsigned reg, unsigned element) const {
        const auto a = v[reg][element/2];
        if (!(element & 1)) return uint32_t(int16_t(a));
        const auto b = v[reg][(element/2+1) & 7];
        return uint32_t(int16_t((a << 8) | (b >> 8)));
    }

    void vector_move(unsigned d, unsigned dest, unsigned t, unsigned e) {
        for (unsigned i = 0; i < 8; ++i)
            accumulator[i] = (accumulator[i] & ~0xffffll) | v[t][lane_index(i, e)];
        v[d][dest] = uint16_t(accumulator[dest]);
    }

    void read_accumulator(unsigned d, unsigned shift) {
        for (unsigned i = 0; i < 8; ++i) v[d][i] = uint16_t(accumulator[i] >> shift);
    }

    // Reconstruct the 17-bit hardware estimates from the normalized
    // mantissa, including the alternating exponent of reciprocal square root.
    static uint32_t estimate(int32_t input, bool root) {
        if (!input) return 0x7fffffffu;
        if (input == -32768) return 0xffff0000u;
        const uint32_t magnitude = input >= 0 ? uint32_t(input) :
                                   input < -32768 ? ~uint32_t(input) : uint32_t(-input);
        const unsigned exponent = 31 - std::countl_zero(magnitude);
        const auto mantissa = (magnitude << (31-exponent)) >> 22;
        uint32_t fraction;
        if (root) {
            const auto divisor = (mantissa >> 1) << (exponent & 1);
            fraction = uint32_t(std::sqrt(double(((1ull << 42) - 1) / divisor)));
        } else {
            fraction = std::min(131071u, uint32_t((((1ull << 34) / mantissa) + 1) >> 8));
        }
        const auto result = (fraction << 14) >> (root ? exponent/2 : exponent);
        return input < 0 ? ~result : result;
    }

    template<unsigned op> void reciprocal(unsigned d, unsigned dest, unsigned t, unsigned e) {
        const uint16_t source = v[t][e & 7];
        for (unsigned i = 0; i < 8; ++i)
            accumulator[i] = (accumulator[i] & ~0xffffll) | v[t][lane_index(i, e)];
        if constexpr ((op & 3) == 2) {
            v[d][dest] = result_hi;
            divisor_hi = source;
            double_precision = true;
        } else {
            const int32_t input = (op & 1) && double_precision ?
                int32_t((uint32_t(divisor_hi) << 16) | source) : int16_t(source);
            const auto result = estimate(input, op & 4);
            double_precision = false;
            result_hi = uint16_t(result >> 16);
            v[d][dest] = uint16_t(result);
        }
    }

    // Lanes whose bit is set in mask: all ones, others zero.
#ifdef N64_RSP_SSE2
    static __m128i lanes(unsigned mask) {
        const auto bit = _mm_setr_epi16(1, 2, 4, 8, 16, 32, 64, 128);
        return _mm_cmpeq_epi16(_mm_and_si128(_mm_set1_epi16(short(mask & 255)), bit), bit);
    }
    void accumulate_low(__m128i result) {
        const auto zero = _mm_setzero_si128(), keep = _mm_set1_epi64x(~0xffffll);
        const auto low = _mm_unpacklo_epi16(result, zero), high = _mm_unpackhi_epi16(result, zero);
        const __m128i parts[]{_mm_unpacklo_epi32(low, zero), _mm_unpackhi_epi32(low, zero),
                              _mm_unpacklo_epi32(high, zero), _mm_unpackhi_epi32(high, zero)};
        for (unsigned i = 0; i < 4; ++i) {
            auto* pair = reinterpret_cast<__m128i*>(accumulator.data()+2*i);
            _mm_storeu_si128(pair, _mm_or_si128(_mm_and_si128(_mm_loadu_si128(pair), keep), parts[i]));
        }
    }
    // Lanes of v[t] selected by an element known at compile time.
    template<unsigned e> __m128i broadcast(unsigned t) const {
        if constexpr (e >= 8) return _mm_set1_epi16(short(v[t][e-8]));
        const auto y = _mm_loadu_si128(reinterpret_cast<const __m128i*>(v[t].data()));
        if constexpr (e >= 2) {
            constexpr int mask = e < 4 ? (e == 2 ? 0xa0 : 0xf5) : (e & 3)*0x55;
            return _mm_shufflehi_epi16(_mm_shufflelo_epi16(y, mask), mask);
        } else return y;
    }
#endif
    template<unsigned op> static constexpr bool simd_form =
        op == 0x10 || op == 0x11 || (op >= 0x20 && op <= 0x23) || (op >= 0x27 && op <= 0x2d);

    // simd selects the SSE2 form of add, subtract, select and logic ops;
    // tests compare it with the per-lane definition below.
#ifdef N64_RSP_SSE2
    // y holds the broadcast lanes of the second source.
    template<unsigned op> void simd_vector(unsigned d, unsigned s, __m128i y) {
        static_assert(simd_form<op>);
        {
            const auto x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(v[s].data()));
            __m128i result;
            if constexpr (op == 0x10 || op == 0x11) {
                // The exact 17-bit sum saturates to 16 bits; the accumulator
                // keeps its wrapped low half.
                const auto c = _mm_srli_epi16(lanes(carry), 15);
                const auto widen_lo = [](__m128i a) { return _mm_srai_epi32(_mm_unpacklo_epi16(a, a), 16); };
                const auto widen_hi = [](__m128i a) { return _mm_srai_epi32(_mm_unpackhi_epi16(a, a), 16); };
                const auto addend_lo = _mm_add_epi32(widen_lo(y), _mm_unpacklo_epi16(c, _mm_setzero_si128()));
                const auto addend_hi = _mm_add_epi32(widen_hi(y), _mm_unpackhi_epi16(c, _mm_setzero_si128()));
                __m128i sum_lo, sum_hi, low;
                if constexpr (op == 0x10) {
                    sum_lo = _mm_add_epi32(widen_lo(x), addend_lo);
                    sum_hi = _mm_add_epi32(widen_hi(x), addend_hi);
                    low = _mm_add_epi16(_mm_add_epi16(x, y), c);
                } else {
                    sum_lo = _mm_sub_epi32(widen_lo(x), addend_lo);
                    sum_hi = _mm_sub_epi32(widen_hi(x), addend_hi);
                    low = _mm_sub_epi16(_mm_sub_epi16(x, y), c);
                }
                result = _mm_packs_epi32(sum_lo, sum_hi);
                accumulate_low(low);
                carry = 0;
            } else if constexpr (op <= 0x27) {
                const auto equal = _mm_cmpeq_epi16(x, y);
                const auto ne = lanes(carry >> 8);
                const auto lt = _mm_or_si128(_mm_cmplt_epi16(x, y),
                    _mm_and_si128(_mm_and_si128(equal, ne), lanes(carry)));
                __m128i take;
                if constexpr (op == 0x20) take = lt;
                else if constexpr (op == 0x21) take = _mm_andnot_si128(ne, equal);
                else if constexpr (op == 0x22) take = _mm_or_si128(_mm_xor_si128(equal, _mm_set1_epi16(-1)), ne);
                else if constexpr (op == 0x23) take = _mm_xor_si128(lt, _mm_set1_epi16(-1));
                else take = lanes(comparisons);
                result = _mm_or_si128(_mm_and_si128(take, x), _mm_andnot_si128(take, y));
                accumulate_low(result);
                carry = 0;
                if constexpr (op != 0x27)
                    comparisons = uint16_t(_mm_movemask_epi8(_mm_packs_epi16(take, _mm_setzero_si128())) & 255);
            } else {
                static_assert(op >= 0x28 && op <= 0x2d);
                if constexpr (op < 0x2a) result = _mm_and_si128(x, y);
                else if constexpr (op < 0x2c) result = _mm_or_si128(x, y);
                else result = _mm_xor_si128(x, y);
                if constexpr (op & 1) result = _mm_xor_si128(result, _mm_set1_epi16(-1));
                accumulate_low(result);
            }
            _mm_storeu_si128(reinterpret_cast<__m128i*>(v[d].data()), result);
        }
    }
#endif

    // The element selector is an immediate in the original instruction.
    template<unsigned op, unsigned e> void vector_imm(unsigned d, unsigned s, unsigned t) {
#ifdef N64_RSP_SSE2
        if constexpr (simd_form<op>) return simd_vector<op>(d, s, broadcast<e>(t));
#endif
        vector_op<op>(d, s, t, e);
    }

    template<unsigned op, bool simd = true> void vector_op(unsigned d, unsigned s, unsigned t, unsigned e) {
#ifdef N64_RSP_SSE2
        if constexpr (simd && simd_form<op>) {
            alignas(16) uint16_t lanes[8];
            for (unsigned i = 0; i < 8; ++i) lanes[i] = v[t][lane_index(i, e)];
            return simd_vector<op>(d, s, _mm_load_si128(reinterpret_cast<const __m128i*>(lanes)));
        }
#endif
        const auto source = v[t]; // Broadcast may reuse an overwritten lane.
        uint16_t flags = 0;
        uint16_t tests = 0;
        uint8_t equal = 0;
        for (unsigned i = 0; i < 8; ++i) {
            const auto lane = lane_index(i, e);
            const auto x = v[s][i], y = source[lane];
            if constexpr (op < 0x10) {
                // The four integer products occupy different slices of the
                // signed 48-bit accumulator. Only VMAD* preserves its input.
                constexpr auto kind = op & 3;
                int64_t product;
                if constexpr (!(op & 4))
                    product = 2ll * int16_t(x) * int16_t(y) + (op & 8 ? 0 : 32768);
                else if constexpr (kind == 0) product = (uint32_t(x) * y) >> 16;
                else if constexpr (kind == 1) product = int64_t(int16_t(x)) * y;
                else if constexpr (kind == 2) product = int64_t(x) * int16_t(y);
                else product = int64_t(int16_t(x)) * int16_t(y) * 65536;
                constexpr int64_t sign = 1ll << 47;
                const auto sum = (op & 8 ? accumulator[i] : 0) + product;
                const int64_t value = ((sum + sign) & (2*sign - 1)) - sign;
                accumulator[i] = value;
                if constexpr (!(op & 4) && (op & 1))
                    v[d][i] = value < 0 ? 0 : value > INT32_MAX ? 65535 : uint16_t(value >> 16);
                else if constexpr (!(op & 4) || kind == 1 || kind == 3)
                    v[d][i] = uint16_t(std::clamp<int64_t>(value >> 16, -32768, 32767));
                else
                    v[d][i] = value < INT32_MIN ? 0 : value > INT32_MAX ? 65535 : uint16_t(value);
                continue;
            } else if constexpr (op == 0x10 || op == 0x11) {
                const int addend = int16_t(y) + ((carry >> i) & 1);
                const int result = int16_t(x) + (op == 0x10 ? addend : -addend);
                accumulator[i] = (accumulator[i] & ~0xffffll) | uint16_t(result);
                v[d][i] = uint16_t(std::clamp(result, -32768, 32767));
            } else if constexpr (op == 0x13) {
                const int value = !x ? 0 : int16_t(x) < 0 ? -int16_t(y) : int16_t(y);
                accumulator[i] = (accumulator[i] & ~0xffffll) | uint16_t(value);
                v[d][i] = uint16_t(std::min(value, 32767));
            } else if constexpr (op == 0x14 || op == 0x15) {
                if constexpr (op == 0x14) {
                    flags |= uint16_t(((x + y) >> 16) << i);
                    v[d][i] = uint16_t(x + y);
                } else {
                    flags |= uint16_t(((x < y) | ((x != y) << 8)) << i);
                    v[d][i] = uint16_t(x - y);
                }
                accumulator[i] = (accumulator[i] & ~0xffffll) | v[d][i];
            } else if constexpr (op >= 0x24 && op <= 0x26) {
                const unsigned bit = 1u << i;
                bool opposite, low, high;
                if constexpr (op == 0x24) {
                    opposite = carry & bit;
                    low = comparisons & bit;
                    high = comparisons & (bit << 8);
                    if (!(carry & (bit << 8))) {
                        if (opposite) low = (clip_equal & bit) ? x+y <= 65536 : x+y == 0;
                        else high = x >= y;
                    }
                } else {
                    const int a = int16_t(x), b = int16_t(y);
                    opposite = (a < 0) != (b < 0);
                    low = opposite ? a+b <= (op == 0x26 ? -1 : 0) : b < 0;
                    high = opposite ? b < 0 : a >= b;
                    if constexpr (op == 0x25) {
                        if (opposite) flags |= uint16_t(bit);
                        if (opposite && a+b == -1) equal |= uint8_t(bit);
                        else if (opposite ? a+b != 0 : a != b) flags |= uint16_t(bit << 8);
                    }
                }
                tests |= uint16_t(((high << 8) | low) << i);
                const auto bound = opposite ? uint16_t(op == 0x26 ? ~y : -y) : y;
                v[d][i] = (opposite ? low : high) ? bound : x;
                accumulator[i] = (accumulator[i] & ~0xffffll) | v[d][i];
            } else if constexpr (op >= 0x20 && op <= 0x27) {
                const bool ne = (carry >> (8+i)) & 1;
                const bool lt = int16_t(x) < int16_t(y) || (x == y && ne && ((carry >> i) & 1));
                const bool take = op == 0x27 ? (comparisons >> i) & 1 : op == 0x20 ? lt :
                                  op == 0x21 ? x == y && !ne : op == 0x22 ? x != y || ne : !lt;
                flags |= uint16_t(take << i);
                v[d][i] = take ? x : y;
                accumulator[i] = (accumulator[i] & ~0xffffll) | v[d][i];
            } else {
                static_assert(op >= 0x28 && op <= 0x2d);
                const auto result = op < 0x2a ? x & y : op < 0x2c ? x | y : x ^ y;
                v[d][i] = uint16_t(result ^ (op & 1 ? 0xffff : 0));
                accumulator[i] = (accumulator[i] & ~0xffffll) | v[d][i];
            }
        }
        if constexpr (op == 0x10 || op == 0x11 || op == 0x14 || op == 0x15) carry = flags;
        if constexpr (op >= 0x24 && op <= 0x26) {
            carry = flags;
            comparisons = tests;
            clip_equal = equal;
        } else if constexpr (op >= 0x20 && op <= 0x27) {
            carry = 0;
            if constexpr (op != 0x27) comparisons = flags;
        }
    }
    void control(uint32_t value) {
        const auto pair = [value](bool& target, unsigned shift) {
            const unsigned cmd = (value >> shift) & 3;
            if (cmd == 1 || cmd == 2) target = cmd == 2;
        };
        pair(halted, 0);
        if (value & 4) broken = false;
        pair(interrupt, 3);
        pair(single, 5);
        pair(on_break, 7);
        for (unsigned i = 0; i < 8; ++i) {
            bool bit = (signals >> i) & 1;
            pair(bit, 9 + 2*i);
            signals = (signals & ~(1u << i)) | (uint32_t(bit) << i);
        }
    }
};
#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
inline void Rsp::unknown_register() { throw std::runtime_error("unknown RSP register"); }
} // namespace n64

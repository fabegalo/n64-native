#pragma once

#include "rsp.hpp"
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace n64 {
// A verified VMULF/VMACF or VMUDH/VMADH reduction with one destination.
// No intermediate result is consumed. Keep a single wide sum per lane,
// then apply the hardware's 48-bit wrap and signed output saturation once.
struct DotTerm { unsigned left, right, element; };

template<bool fractional, size_t N>
bool rsp_dot(Rsp& sp, unsigned image, unsigned pc, uint64_t limit, unsigned dest,
             const std::array<DotTerm, N>& terms) {
    static_assert(N >= 3 && N <= 16);
    if (!image || sp.pc != pc || sp.next != ((pc+4)&4095) || sp.bubble ||
        sp.single || sp.halted || sp.dma.remaining || pc > 4096-4*N ||
        limit < sp.ticks || limit-sp.ticks < N-1) return false;
    for (unsigned i = 0; i < N; ++i) {
        const auto [s,t,e] = terms[i];
        if (sp.variant[pc/4+i] != image || (i && (s == dest || t == dest)) ||
            sp.vector_ready[s] > sp.ticks+i || sp.vector_ready[t] > sp.ticks+i)
            return false;
    }
    std::array<int64_t, 8> sum{};
    for (auto [s,t,e] : terms)
        for (unsigned i = 0; i < 8; ++i)
            sum[i] += int64_t(int16_t(sp.v[s][i])) * int16_t(sp.v[t][Rsp::lane_index(i,e)]);
    constexpr int64_t sign = 1ll << 47;
    for (unsigned i = 0; i < 8; ++i) {
        const auto value = fractional ? sum[i]*2 + 32768 : sum[i]*65536;
        const int64_t acc = ((value+sign) & (2*sign-1)) - sign;
        sp.accumulator[i] = acc;
        sp.v[dest][i] = uint16_t(std::clamp<int64_t>(acc >> 16, -32768, 32767));
    }
    // The caller charged the first tick before entering the task page.
    sp.ticks += N-1;
    sp.vector_ready[dest] = sp.ticks+4;
    sp.retired += N;
    sp.task_instructions += N;
    sp.pc = (pc+4*N)&4095;
    sp.next = (sp.pc+4)&4095;
    return true;
}

// The element selector is an immediate in the original instruction.
template<unsigned op, unsigned e>
void rsp_multiply(Rsp& sp, unsigned d, unsigned s, unsigned t) {
    static_assert(op < 16 && ((op & 4) || !(op & 2)));
#if defined(_M_X64) || defined(__SSE2__)
    const auto x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(sp.v[s].data()));
    auto y = _mm_loadu_si128(reinterpret_cast<const __m128i*>(sp.v[t].data()));
    if constexpr (e >= 8) y = _mm_set1_epi16(short(sp.v[t][e-8]));
    else if constexpr (e >= 2) {
        constexpr int mask = e < 4 ? (e == 2 ? 0xa0 : 0xf5) : (e & 3)*0x55;
        y = _mm_shufflehi_epi16(_mm_shufflelo_epi16(y, mask), mask);
    }
    constexpr unsigned kind = op & 3;
    auto hi = _mm_mulhi_epu16(x, y);
    auto lo = _mm_mullo_epi16(x, y);
    if constexpr (!(op & 4)) hi = _mm_mulhi_epi16(x, y);
    else if constexpr (kind == 0) {
        lo = hi;
        hi = _mm_setzero_si128();
    } else if constexpr (kind == 1)
        hi = _mm_sub_epi16(hi, _mm_and_si128(_mm_srai_epi16(x, 15), y));
    else if constexpr (kind == 2)
        hi = _mm_sub_epi16(hi, _mm_and_si128(_mm_srai_epi16(y, 15), x));
    else hi = _mm_mulhi_epi16(x, y);

    auto pair = [&](unsigned lane, __m128i value) {
        auto* dest = reinterpret_cast<__m128i*>(sp.accumulator.data()+lane);
        if constexpr (!(op & 4)) {
            // Double after widening: -32768 * -32768 needs a 33rd bit.
            value = _mm_slli_epi64(value, 1);
            if constexpr (!(op & 8)) value = _mm_add_epi64(value, _mm_set1_epi64x(32768));
        } else if constexpr (kind == 3) value = _mm_slli_epi64(value, 16);
        if constexpr (op & 8) {
            value = _mm_add_epi64(value, _mm_loadu_si128(dest));
            // Only accumulation can overflow 48 bits. VMUDH starts with a
            // sign-extended 32-bit product shifted left by exactly 16.
            const auto sign = _mm_set1_epi64x(1ll << 47);
            value = _mm_sub_epi64(_mm_xor_si128(_mm_and_si128(value,
                _mm_set1_epi64x((1ll << 48)-1)), sign), sign);
        }
        _mm_storeu_si128(dest, value);
        return value;
    };
    auto four = [&](unsigned lane, __m128i product) {
        const auto sign = _mm_srai_epi32(product, 31);
        const auto a = pair(lane, _mm_unpacklo_epi32(product, sign));
        const auto b = pair(lane+2, _mm_unpackhi_epi32(product, sign));
        auto gather = [](__m128i p, __m128i q) {
            // Select dwords 0 and 2 from both inputs without converting
            // any bits to floating point.
            return _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(p), _mm_castsi128_ps(q), 0x88));
        };
        const auto middle = gather(_mm_srli_epi64(a, 16), _mm_srli_epi64(b, 16));
        if constexpr (!(op & 4)) {
            if constexpr (!(op & 1)) return middle;
            const auto over = _mm_cmpgt_epi32(middle, _mm_set1_epi32(32767));
            return _mm_or_si128(over, _mm_andnot_si128(_mm_srai_epi32(middle, 31), middle));
        } else if constexpr (kind & 1) return middle;
        const auto low = _mm_srai_epi32(_mm_slli_epi32(gather(a, b), 16), 16);
        const auto under = _mm_cmpgt_epi32(_mm_set1_epi32(-32768), middle);
        const auto over = _mm_cmpgt_epi32(middle, _mm_set1_epi32(32767));
        return _mm_or_si128(over, _mm_andnot_si128(under, low));
    };
    const auto first = four(0, _mm_unpacklo_epi16(lo, hi));
    const auto last = four(4, _mm_unpackhi_epi16(lo, hi));
    // VMUDL already selected the unsigned high half into lo. Both mixed
    // products fit signed 32 bits, so VMUDM and VMUDN never saturate.
    auto* result = reinterpret_cast<__m128i*>(sp.v[d].data());
    if constexpr (op == 4 || op == 6) _mm_storeu_si128(result, lo);
    else if constexpr (op == 5) _mm_storeu_si128(result, hi);
    else _mm_storeu_si128(result, _mm_packs_epi32(first, last));
#else
    sp.vector_op<op>(d, s, t, e);
#endif
}
} // namespace n64

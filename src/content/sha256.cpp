#include "sha256.hpp"

#include <algorithm>
#include <bit>

namespace n64 {
// SHA-256, FIPS 180-4 sections 4.2.2, 5 and 6.2.
void Sha256::compress() {
    static constexpr std::uint32_t k[] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    using std::rotr;
    std::uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = 0;
        for (int j = 0; j < 4; ++j)
            w[i] = (w[i] << 8) | block_[4 * i + j];
    }
    for (int i = 16; i < 64; ++i) {
        const auto x = w[i - 15], y = w[i - 2];
        const auto s0 = rotr(x, 7) ^ rotr(x, 18) ^ (x >> 3);
        const auto s1 = rotr(y, 17) ^ rotr(y, 19) ^ (y >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    auto [a, b, c, d, e, f, g, h] = state_;
    for (int i = 0; i < 64; ++i) {
        const auto sum1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const auto sum0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const auto t1 = h + sum1 + ((e & f) ^ (~e & g)) + k[i] + w[i];
        const auto t2 = sum0 + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    const std::uint32_t result[]{a, b, c, d, e, f, g, h};
    for (int i = 0; i < 8; ++i)
        state_[i] += result[i];
}

void Sha256::update(std::span<const std::uint8_t> bytes) {
    while (!bytes.empty()) {
        const auto offset = static_cast<std::size_t>(size_ % block_.size());
        const auto n = std::min(bytes.size(), block_.size() - offset);
        std::copy_n(bytes.data(), n, block_.data() + offset);
        bytes = bytes.subspan(n);
        size_ += n;
        if (offset + n == block_.size())
            compress();
    }
}

std::string Sha256::finish() {
    const auto bits = size_ * 8;
    std::array<std::uint8_t, 128> tail{0x80};
    const auto used = static_cast<std::size_t>(size_ % 64);
    const auto length = (used < 56 ? 64 : 128) - used;
    for (int i = 0; i < 8; ++i)
        tail[length - 1 - i] = static_cast<std::uint8_t>(bits >> (8 * i));
    update(std::span(tail).first(length));
    std::string hex;
    for (const auto word : state_)
        for (int shift = 28; shift >= 0; shift -= 4)
            hex += "0123456789abcdef"[(word >> shift) & 15];
    return hex;
}
} // namespace n64

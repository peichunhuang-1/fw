#include "crc32.hpp"

#include <mcap/crc32.hpp>

#if defined(__x86_64__)
#include <immintrin.h>
#elif defined(__aarch64__) && defined(__linux__)
#include <arm_acle.h>
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif

#include <cstring>

namespace fw::internal {
namespace {

// Everywhere below, crc is the state between two bytes: the CRC with all its bits turned
std::uint32_t by_tables(std::uint32_t crc, const std::uint8_t* p, std::size_t n) {
    return mcap::internal::crc32Update(crc, reinterpret_cast<const std::byte*>(p), n);
}

#if defined(__x86_64__)
#define FW_CARRYLESS __attribute__((target("pclmul")))

FW_CARRYLESS inline __m128i load(const std::uint8_t* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }

// The remainder x moved on by the bytes that `by` stands for, and what follows there added
FW_CARRYLESS inline __m128i fold(__m128i x, __m128i by, __m128i next) {
    const __m128i low = _mm_clmulepi64_si128(x, by, 0x00), high = _mm_clmulepi64_si128(x, by, 0x11);
    return _mm_xor_si128(_mm_xor_si128(low, high), next);
}

// Four remainders of 16 bytes side by side, folded into one, whose own 16 bytes the tables finish (Intel, "Fast CRC
// Computation for Generic Polynomials Using PCLMULQDQ Instruction"). n: 64 or more
FW_CARRYLESS std::uint32_t by_carryless(std::uint32_t crc, const std::uint8_t* p, std::size_t n) {
    // x^(d + 32) and x^(d - 32) modulo the polynomial, bits reversed, for a distance of d = 512 and 128 bits
    const __m128i by64 = _mm_set_epi64x(0x1c6e41596, 0x154442bd4), by16 = _mm_set_epi64x(0x0ccaa009e, 0x1751997d0);
    __m128i a = _mm_xor_si128(load(p), _mm_cvtsi32_si128(static_cast<int>(crc)));
    __m128i b = load(p + 16), c = load(p + 32), d = load(p + 48);
    for (p += 64, n -= 64; n >= 64; p += 64, n -= 64) {
        a = fold(a, by64, load(p));
        b = fold(b, by64, load(p + 16));
        c = fold(c, by64, load(p + 32));
        d = fold(d, by64, load(p + 48));
    }
    a = fold(fold(fold(a, by16, b), by16, c), by16, d);
    for (; n >= 16; p += 16, n -= 16) a = fold(a, by16, load(p));
    std::uint8_t rest[16];
    _mm_storeu_si128(reinterpret_cast<__m128i*>(rest), a);
    return by_tables(by_tables(0, rest, sizeof rest), p, n);
}
#undef FW_CARRYLESS

std::uint32_t update(std::uint32_t crc, const std::uint8_t* p, std::size_t n) {
    static const bool can = __builtin_cpu_supports("pclmul");
    return can && n >= 64 ? by_carryless(crc, p, n) : by_tables(crc, p, n);
}

#elif defined(__aarch64__) && defined(__linux__)
__attribute__((target("+crc"))) std::uint32_t by_instruction(std::uint32_t crc, const std::uint8_t* p, std::size_t n) {
    for (; n >= 8; p += 8, n -= 8) {
        std::uint64_t v;
        std::memcpy(&v, p, sizeof v);
        crc = __crc32d(crc, v);
    }
    for (; n > 0; ++p, --n) crc = __crc32b(crc, *p);
    return crc;
}

std::uint32_t update(std::uint32_t crc, const std::uint8_t* p, std::size_t n) {
    static const bool can = (getauxval(AT_HWCAP) & HWCAP_CRC32) != 0;
    return can ? by_instruction(crc, p, n) : by_tables(crc, p, n);
}

#else
std::uint32_t update(std::uint32_t crc, const std::uint8_t* p, std::size_t n) { return by_tables(crc, p, n); }
#endif

}  // namespace

std::uint32_t crc32(const void* data, std::size_t size, std::uint32_t crc) {
    return ~update(~crc, static_cast<const std::uint8_t*>(data), size);
}

}  // namespace fw::internal

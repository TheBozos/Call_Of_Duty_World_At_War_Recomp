// Breath of Fire: Dragon Quarter's VU1: its microprograms translated to C++ (tools/cod5_vu1_gen.py, from
// Onimusha_Recomp's oni_vu1_gen.py) and what runs them natively (runtime/bofdq_vu1.cpp): VIF1's commands in the chains
// the game sends (its unpacks into VU1's data memory, MPG uploads, MSCAL / MSCNT), the programs, and the GIF packets
// they kick handed to the GS reader (runtime/bofdq_gs.cpp) as PATH1.
#pragma once
#include "bozo/context.h"
#include "bozo/ops_vu0.h"
#include "bozo/state.h"

#include <emmintrin.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace cod5::vu1
{
    using bozo::vu0::Vec;

    // What a translated program sees besides its registers: VU1's data memory (16 KB), VIF1's TOP / ITOP, and where
    // its XGKICKs go.
    struct Vu1Io
    {
        uint8_t *mem = nullptr;
        uint32_t top = 0, itop = 0;
        void (*kick)(Vu1Io &, uint32_t qword) = nullptr;
        uint64_t cycles = 0;
        uint32_t fault = ~0u; // a pc the translation does not have
        bool trace = false; // COD5_VU1_TRACE_CALL: this call's pairs are traced (vu1TracePair)
        // A start or computed jump the program's tight translation does not list: it went on in the full one
        // (tools/cod5_vu1_gen.py, FAST).
        uint32_t slow = ~0u;
    };
    // Each pair of a traced call: its pc, cycle, Q, and the registers changed since the last pair (cod5_vu1.cpp).
    void vu1TracePair(Vu1Io &io, R5900Context *ctx, uint32_t pc, uint32_t cycle, uint32_t q);

    inline uint8_t *quad(Vu1Io &io, uint32_t index) { return io.mem + ((index & 0x3FFu) << 4); }
    // The fields of `dest` (x is bit 3) as a lane mask.
    inline __m128i fieldMask(uint32_t dest)
    {
        return _mm_set_epi32(dest & 1 ? -1 : 0, dest & 2 ? -1 : 0, dest & 4 ? -1 : 0, dest & 8 ? -1 : 0);
    }
    // `to` with the fields of `dest` taken from `from`, as one 128-bit value: written a field at a time, the register
    // or the quadword was read whole right after (the next FMAC operation, the GS packet), a store-forwarding stall.
    inline __m128i fieldBlend(__m128i to, __m128i from, uint32_t dest)
    {
        if (dest == 15)
            return from;
        const __m128i on = fieldMask(dest);
        return _mm_or_si128(_mm_and_si128(on, from), _mm_andnot_si128(on, to));
    }
    inline void vu1Lq(Vu1Io &io, Vec &d, uint32_t index, uint32_t dest)
    {
        const __m128i s = _mm_loadu_si128(reinterpret_cast<const __m128i *>(quad(io, index)));
        __m128i *to = reinterpret_cast<__m128i *>(d.u);
        _mm_storeu_si128(to, fieldBlend(_mm_loadu_si128(to), s, dest));
    }
    inline void vu1Sq(Vu1Io &io, const Vec &v, uint32_t index, uint32_t dest)
    {
        __m128i *to = reinterpret_cast<__m128i *>(quad(io, index));
        _mm_storeu_si128(to, fieldBlend(_mm_loadu_si128(to), _mm_loadu_si128(reinterpret_cast<const __m128i *>(v.u)), dest));
    }
    // MOVE (bozo::vu0::move copies a field at a time).
    inline void fastMove(Vec &d, const Vec &s, uint32_t dest)
    {
        __m128i *to = reinterpret_cast<__m128i *>(d.u);
        _mm_storeu_si128(to, fieldBlend(_mm_loadu_si128(to), _mm_loadu_si128(reinterpret_cast<const __m128i *>(s.u)), dest));
    }
    inline uint32_t vu1Ilw(Vu1Io &io, uint32_t index, uint32_t dest)
    {
        const uint8_t *s = quad(io, index);
        for (int k = 0; k < 4; ++k)
            if (bozo::vu0::fieldOn(dest, k))
            {
                uint32_t w;
                std::memcpy(&w, s + 4 * k, 4);
                return w & 0xFFFFu;
            }
        return 0;
    }
    inline void vu1Isw(Vu1Io &io, uint32_t value, uint32_t index, uint32_t dest)
    {
        uint8_t *d = quad(io, index);
        const uint32_t w = value & 0xFFFFu;
        for (int k = 0; k < 4; ++k)
            if (bozo::vu0::fieldOn(dest, k))
                std::memcpy(d + 4 * k, &w, 4);
    }

    // The flag-free arithmetic for programs that never read the MAC flags (Onimusha_Recomp's oni_vu1.h): four fields at
    // once in the host's floats, the result held to the PS2's range (no infinity, no NaN: the largest magnitude).
    inline __m128 fastLoad(const Vec &v) { return _mm_loadu_ps(reinterpret_cast<const float *>(v.u)); }
    // A broadcast operand (one field, Q or I) kept in a register: bozo::vu0's bc / broadcast build a Vec in memory a
    // 64-bit half at a time and the operation reads it whole, a store-forwarding stall at nearly every FMAC operation.
    struct Bc
    {
        __m128 v;
    };
    template <int Field> inline Bc fastBc(const Vec &t)
    {
        const __m128 l = fastLoad(t);
        return {_mm_shuffle_ps(l, l, Field * 0x55)};
    }
    inline Bc fastBroadcast(uint32_t bits) { return {_mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(bits)))}; }
    inline __m128 fastLoad(const Bc &b) { return b.v; }
    inline __m128 fastRange(__m128 r)
    {
        const __m128 most = _mm_castsi128_ps(_mm_set1_epi32(0x7F7FFFFF));
        r = _mm_min_ps(r, most); // a NaN becomes the largest value (min returns its second operand)
        return _mm_max_ps(r, _mm_xor_ps(most, _mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(0x80000000u)))));
    }
    inline void fastStore(Vec &d, __m128 r, uint32_t dest)
    {
        if (dest == 15)
        {
            _mm_storeu_ps(reinterpret_cast<float *>(d.u), r);
            return;
        }
        const __m128 on = _mm_castsi128_ps(_mm_set_epi32(dest & 1 ? -1 : 0, dest & 2 ? -1 : 0, dest & 4 ? -1 : 0, dest & 8 ? -1 : 0));
        _mm_storeu_ps(reinterpret_cast<float *>(d.u), _mm_or_ps(_mm_and_ps(on, r), _mm_andnot_ps(on, fastLoad(d))));
    }
    template <class T> inline void fast_add(Vec &d, const Vec &s, const T &t, uint32_t dest) { fastStore(d, fastRange(_mm_add_ps(fastLoad(s), fastLoad(t))), dest); }
    template <class T> inline void fast_sub(Vec &d, const Vec &s, const T &t, uint32_t dest) { fastStore(d, fastRange(_mm_sub_ps(fastLoad(s), fastLoad(t))), dest); }
    template <class T> inline void fast_mul(Vec &d, const Vec &s, const T &t, uint32_t dest) { fastStore(d, fastRange(_mm_mul_ps(fastLoad(s), fastLoad(t))), dest); }
    template <class T> inline void fast_madd(Vec &d, const Vec &a, const Vec &s, const T &t, uint32_t dest)
    {
        fastStore(d, fastRange(_mm_add_ps(fastLoad(a), fastRange(_mm_mul_ps(fastLoad(s), fastLoad(t))))), dest);
    }
    template <class T> inline void fast_msub(Vec &d, const Vec &a, const Vec &s, const T &t, uint32_t dest)
    {
        fastStore(d, fastRange(_mm_sub_ps(fastLoad(a), fastRange(_mm_mul_ps(fastLoad(s), fastLoad(t))))), dest);
    }

    // ITOF / FTOI in the host's arithmetic for the fast path: fixed point with `frac` fraction bits to float; float to
    // fixed point, truncated toward zero and held to the int32 range as the PS2's FTOI saturates.
    // The flags of a fast FMAC result, as bozo/ops_vu0.h's setFlags sets them but for underflow and overflow (clear): the
    // MAC's Z (bits 0-3, x = bit 3) and S (4-7) of the fields written, the status's Z / S (bits 0, 1) and their sticky
    // copies (6, 7). What Asura's programs read (FMAND, FSAND 0x2: clip and facing tests).
    // DIV's Q (bozo::vu0::div) inline, from the host's divide when it gives the same bits: both operands normal and the
    // quotient well inside the normal range. ps2f::div rounds the exact quotient to nearest even, as the host does;
    // zeros, denormals, exponent 255 (a number on the PS2, not on the host) and quotients near either end of the range
    // (the PS2 saturates and flushes) take the exact path. No I or D flag is set there: the status keeps the others.
    inline uint32_t fastDiv(R5900Context *ctx, uint32_t a, uint32_t b)
    {
        if (bozo::ps2f::normal(a) && bozo::ps2f::normal(b))
        {
            const uint32_t r = bozo::ps2f::hostBits(bozo::ps2f::hostFloat(a) / bozo::ps2f::hostFloat(b));
            if (bozo::ps2f::expOf(r) - 2u < 252u)
            {
                ctx->vu0_status &= ~0x30u;
                return r;
            }
        }
        return bozo::vu0::div(ctx, a, b);
    }
    inline void fastFlags(R5900Context *ctx, const Vec &v, uint32_t dest)
    {
        uint32_t mac = 0;
        for (int k = 0; k < 4; ++k)
            if (bozo::vu0::fieldOn(dest, k))
            {
                const uint32_t bit = 3u - static_cast<uint32_t>(k);
                if ((v.u[k] & 0x7FFFFFFFu) == 0)
                    mac |= 1u << bit;
                if (v.u[k] >> 31)
                    mac |= 1u << (bit + 4);
            }
        ctx->vu0_mac = mac;
        const uint32_t st = (mac & 0xFu ? 1u : 0u) | (mac & 0xF0u ? 2u : 0u);
        ctx->vu0_status = (ctx->vu0_status & ~0xFu) | st | (st << 6);
    }
    inline void fast_itof(Vec &d, Vec s, uint32_t dest, int frac)
    {
        const __m128 f = _mm_mul_ps(_mm_cvtepi32_ps(_mm_loadu_si128(reinterpret_cast<const __m128i *>(s.u))),
                                    _mm_set1_ps(1.0f / static_cast<float>(1u << frac)));
        fastStore(d, f, dest);
    }
    inline void fast_ftoi(Vec &d, Vec s, uint32_t dest, int frac)
    {
        const __m128 f = _mm_mul_ps(fastLoad(s), _mm_set1_ps(static_cast<float>(1u << frac)));
        __m128i i = _mm_cvttps_epi32(f); // 0x80000000 for anything out of range
        const __m128i over = _mm_castps_si128(_mm_cmpge_ps(f, _mm_set1_ps(2147483648.0f)));
        i = _mm_or_si128(_mm_andnot_si128(over, i), _mm_and_si128(over, _mm_set1_epi32(0x7FFFFFFF)));
        fastStore(d, _mm_castsi128_ps(i), dest);
    }

    // The EFU (P's results), in the host's floats held to the PS2's range.
    inline float efuF(uint32_t bits)
    {
        float f;
        std::memcpy(&f, &bits, 4);
        return std::isfinite(f) ? f : (std::signbit(f) ? -3.4028235e38f : 3.4028235e38f);
    }
    inline uint32_t efuBits(float f)
    {
        if (!std::isfinite(f))
            f = std::signbit(f) ? -3.4028235e38f : 3.4028235e38f;
        uint32_t b;
        std::memcpy(&b, &f, 4);
        return b;
    }
    inline float efuSq3(const Vec &v) { const float x = efuF(v.u[0]), y = efuF(v.u[1]), z = efuF(v.u[2]); return x * x + y * y + z * z; }
    inline uint32_t efuSadd(const Vec &v) { return efuBits(efuSq3(v)); }
    inline uint32_t efuRsadd(const Vec &v) { return efuBits(1.0f / efuSq3(v)); }
    inline uint32_t efuLeng(const Vec &v) { return efuBits(std::sqrt(efuSq3(v))); }
    inline uint32_t efuRleng(const Vec &v) { return efuBits(1.0f / std::sqrt(efuSq3(v))); }
    inline uint32_t efuSum(const Vec &v) { return efuBits(efuF(v.u[0]) + efuF(v.u[1]) + efuF(v.u[2]) + efuF(v.u[3])); }
    inline uint32_t efuAtanXy(const Vec &v) { return efuBits(std::atan2(efuF(v.u[1]), efuF(v.u[0]))); }
    inline uint32_t efuAtanXz(const Vec &v) { return efuBits(std::atan2(efuF(v.u[2]), efuF(v.u[0]))); }
    inline uint32_t efuSqrt(uint32_t f) { return efuBits(std::sqrt(std::fabs(efuF(f)))); }
    inline uint32_t efuRsqrt(uint32_t f) { return efuBits(1.0f / std::sqrt(std::fabs(efuF(f)))); }
    inline uint32_t efuRcpr(uint32_t f) { return efuBits(1.0f / efuF(f)); }
    inline uint32_t efuSin(uint32_t f) { return efuBits(std::sin(efuF(f))); }
    inline uint32_t efuAtan(uint32_t f) { return efuBits(std::atan(efuF(f))); }
    inline uint32_t efuExp(uint32_t f) { return efuBits(std::exp(-efuF(f))); }

    // One translated image: its pair count and words' hash (how the micro memory is recognised), its function (runs
    // from pc to the pair after the next E bit; returns where an MSCNT goes on).
    struct Program
    {
        uint32_t pairs;
        uint64_t hash;
        const char *name;
        uint32_t (*run)(R5900Context *, Vu1Io &, uint32_t pc);
        const uint32_t *words; // its micro memory image (lower, upper per pair), from micro address 0
    };
    extern const Program kPrograms[];
    extern const size_t kProgramCount;

    // Where VIF1's DIRECT data and VU1's XGKICK packets go (runtime/bofdq_gs.cpp): a GIF stream's qwords, path 1
    // (XGKICK) or 2 (DIRECT).
    // XGKICK: one GIF packet chain (tags and data, qwords in order) to the GS reader as PATH1.
    // An XGKICK's packets: `count` qwords of VU1 memory (`mem`, 1024 qwords) from qword `first`, wrapping at its end.
    using GifSink = void (*)(const uint8_t *mem, uint32_t first, uint32_t count);
    void setGifSink(GifSink sink);
    // The program whose packets are being read (its index << 16 | its entry), and a program's name by that value.
    uint32_t source();
    uint64_t callNumber(); // the running count of VU1 calls (the one being run, or the last)
    const char *programName(uint32_t source);

    // VIF1's command at w[i] (a code, then its data): run, the index past it returned. DIRECT / DIRECTHL are not
    // handled here (the caller's).
    size_t command(const uint32_t *w, size_t i, size_t size);
    // The frame's counts (programs run, unknown programs, kicks), reset by the call.
    void frameStats(uint64_t &calls, uint64_t &kicks, uint64_t &unknown);
    // VU1's and VIF1's state in save states.
    void state(bozo::state::Archive &a);
    // VU1's data memory (16 KB) written to a file (COD5_DUMP_VU1: at the run's end, beside --dump-ram).
    void dumpMemory(const char *path);
} // namespace cod5::vu1

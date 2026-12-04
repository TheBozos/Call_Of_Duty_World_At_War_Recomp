// Call of Duty: World at War's VU1 path, natively (from Breath_Of_Fire_Dragon_Quarter_Recomp's runtime/bofdq_vu1.cpp).
// Asura's deferred renderer sends its blocks to VIF1 (runtime/cod5_gs.cpp reads the chain); its 3D parts are VIF codes for VU1: MPG uploads a microprogram, UNPACK writes the vertices,
// matrices and GIF tags into VU1's data memory, MSCAL / MSCNT start the program on them. Here VIF1's commands are
// followed on a VU1 state kept natively (its 16 KB data memory, the double-buffer registers, the micro memory), the
// program in micro memory is recognised by its words' hash and its translation (tools/cod5_vu1_gen.py) run, and each
// GIF packet it kicks (XGKICK) goes to the GS reader as PATH1.
#include "cod5_vu1.h"
#include "bozo/hash.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <vector>

namespace cod5::vu1
{
    namespace
    {
        bool trace()
        {
            static const bool on = [] { const char *e = std::getenv("COD5_VU1_TRACE"); return e && *e == '1'; }();
            return on;
        }

        // ---- VU1 and VIF1 ----
        struct State
        {
            alignas(16) std::array<uint8_t, 16384> mem{};    // VU1 data memory
            std::array<uint32_t, 4096> micro{};               // VU1 micro memory: 2048 pairs (lower, upper)
            uint32_t microPairs = 0;                          // the highest pair written + 1
            uint64_t microGeneration = 1;                     // bumped by every MPG
            // VIF1's registers.
            uint32_t cl = 1, wl = 1, mode = 0, mask = 0, row[4] = {}, col[4] = {};
            uint32_t base = 0, offset = 0, tops = 0, top = 0, itops = 0, itop = 0, dbf = 0;
            uint32_t pc = 0; // where the next MSCNT goes on
        } g_vu;
        R5900Context g_ctx; // VU1's registers (BozoEngine's VU operations take a context)

        // The program in micro memory, recognised by hash (cached until the next MPG).
        std::set<uint64_t> g_reported;

        GifSink g_sink = nullptr;
        uint32_t g_source = 0xffffffffu; // the running program (index << 16 | entry), for the GS reader's trace
        uint64_t g_calls = 0, g_kicks = 0, g_unknown = 0;
        double traceF(uint32_t bits)
        {
            float f;
            std::memcpy(&f, &bits, 4);
            return f;
        }
        uint64_t g_callNumber = 0; // never reset (COD5_VU1_TRACE_CALL, the draw dump)
        // COD5_VU1_TRACE_CALL=<n>: call n (the draw dump prints each draw's) traced pair by pair, its VU memory dumped.
        const uint64_t kTraceCall = [] { const char *e = std::getenv("COD5_VU1_TRACE_CALL"); return e ? std::strtoull(e, nullptr, 10) : ~0ull; }();
        Vec g_traceVf[32];
        uint32_t g_traceVi[16], g_traceClip = 0, g_traceMac = 0, g_traceQ = 0;

        uint64_t hashPairs(uint32_t pairs)
        {
            uint64_t h = 0xCBF29CE484222325ull;
            for (uint32_t k = 0; k < pairs * 2u && k < g_vu.micro.size(); ++k)
                for (int b = 0; b < 4; ++b)
                    h = (h ^ ((g_vu.micro[k] >> (8 * b)) & 0xffu)) * 0x100000001B3ull;
            return h;
        }

        // The program a call at `from` (a byte address) runs: Asura uploads its images over one another (a 17-pair one over
        // the start of a 2043-pair one), so micro memory as a whole is rarely one image. The program is the image whose
        // words match micro memory from the called pair to the pair after its E bit; cached per micro memory version and
        // entry.
        std::map<uint64_t, const Program *> g_byEntry;
        uint64_t g_byEntryGeneration = 0;

        const Program *program(uint32_t from)
        {
            if (g_byEntryGeneration != g_vu.microGeneration)
            {
                g_byEntry.clear();
                g_byEntryGeneration = g_vu.microGeneration;
            }
            const uint32_t pair = (from / 8u) & 0x7ffu;
            if (const auto found = g_byEntry.find(pair); found != g_byEntry.end())
                return found->second;
            const Program *match = nullptr;
            for (size_t i = 0; i < kProgramCount && !match; ++i)
            {
                const Program &p = kPrograms[i];
                if (p.pairs <= pair || p.pairs > g_vu.microPairs)
                    continue;
                // The run from the called pair to the pair after its E bit (another image may sit further on).
                uint32_t end = pair;
                while (end < p.pairs && !((p.words[2u * end + 1u] >> 30) & 1u))
                    ++end;
                end = std::min(end + 2u, p.pairs);
                if (std::memcmp(&g_vu.micro[2u * pair], &p.words[2u * pair], 8u * (end - pair)) == 0)
                    match = &p;
            }
            if (!match)
            {
                const uint64_t h = hashPairs(g_vu.microPairs) ^ pair;
                if (g_reported.insert(h).second)
                    std::fprintf(stderr, "[cod5:vu1] no translated program matches micro memory from 0x%x (%u pairs)\n", from,
                                 g_vu.microPairs);
            }
            else if (trace())
                std::printf("[cod5:vu1] program %s from 0x%x\n", match->name, from);
            g_byEntry[pair] = match;
            return match;
        }

        // XGKICK: the GIF packets from the qword up to the one with EOP, through the GS reader as PATH1.
        void sendPacket(Vu1Io &io, uint32_t qword)
        {
            if (!g_sink)
                return;
            // The packets follow one another in VU memory: counted here, copied once by the sink (into the GS stage's
            // block), not gathered a qword at a time first.
            const uint32_t first = qword & 0x3ffu;
            uint32_t at = first, count = 0;
            for (int packets = 0; packets < 64; ++packets)
            {
                uint64_t tag[2];
                std::memcpy(tag, io.mem + at * 16u, 16);
                const uint32_t nloop = tag[0] & 0x7fff, flg = (tag[0] >> 58) & 3;
                uint32_t nreg = (tag[0] >> 60) & 15;
                if (!nreg)
                    nreg = 16;
                const uint32_t qwords = flg == 0 ? nloop * nreg : flg == 1 ? (nloop * nreg + 1) / 2 : nloop;
                const uint32_t take = std::min(qwords, 1024u) + 1;
                count += take;
                at = (at + take) & 0x3ffu;
                if ((tag[0] >> 15) & 1) // EOP
                    break;
            }
            static const bool hashing = std::getenv("COD5_VU1_HASH") != nullptr;
            const bool traced = g_callNumber >= kTraceCall && g_callNumber < kTraceCall + 12;
            if (traced || hashing)
            {
                static std::vector<uint8_t> packet;
                packet.resize(16ull * count);
                for (uint32_t k = 0; k < count; ++k)
                    std::memcpy(packet.data() + 16ull * k, io.mem + ((first + k) & 0x3ffu) * 16u, 16);
                if (traced)
                {
                    std::printf("[cod5:vu1k] call %llu send %03x: %zu qwords;", (unsigned long long)g_callNumber,
                                qword & 0x3ffu, packet.size() / 16);
                    for (size_t k = 0; k < packet.size() / 16 && k < 12; ++k)
                    {
                        uint32_t w[4];
                        std::memcpy(w, packet.data() + 16 * k, 16);
                        std::printf(" [%x %x %x %x]", w[0], w[1], w[2], w[3]);
                    }
                    std::printf("%c", 10);
                }
                // COD5_VU1_HASH=1: a running hash of every packet the programs send, every 65536 packets (two builds'
                // VU1 translations compared on the same run).
                if (hashing)
                {
                    static uint64_t h = 0, n = 0;
                    h = bozo::hash::xxh64(packet.data(), packet.size(), h);
                    if ((++n & 0xffffu) == 0)
                        std::printf("[cod5:vu1] hash after %llu packets: %016llx%c", (unsigned long long)n, (unsigned long long)h, 10);
                }
            }
            g_sink(io.mem, first, count);
        }

        // XGKICK starts a GIF transfer that reads VU memory while the program runs on: Asura's programs write the last of
        // a packet after kicking it. So a kick's packet is read when the next XGKICK comes, or when the program stops
        // (its E bit), not at the kick itself (which caught stale vertices: triangles streaking across the screen).
        bool g_kickPending = false;
        uint32_t g_kickQword = 0;
        void kick(Vu1Io &io, uint32_t qword)
        {
            ++g_kicks;
            if (g_callNumber >= kTraceCall && g_callNumber < kTraceCall + 12)
                std::printf("[cod5:vu1k] call %llu XGKICK %03x (pending %s %03x)%c", (unsigned long long)g_callNumber, qword,
                            g_kickPending ? "yes" : "no", g_kickQword, 10);
            if (g_kickPending)
                sendPacket(io, g_kickQword);
            g_kickPending = true;
            g_kickQword = qword;
        }
        void kickEnd(Vu1Io &io)
        {
            if (g_kickPending)
                sendPacket(io, g_kickQword);
            g_kickPending = false;
        }

        // MSCAL / MSCALF (start at imm), MSCNT (go on): TOP and ITOP latched, the double buffer flipped, the program run.
        void start(bool call, uint32_t imm)
        {
            ++g_calls;
            ++g_callNumber;
            g_vu.top = g_vu.tops;
            g_vu.itop = g_vu.itops;
            g_vu.dbf ^= 1u;
            g_vu.tops = g_vu.base + (g_vu.dbf ? g_vu.offset : 0u);
            const uint32_t entry = call ? (imm * 8u) & 0x3fffu : g_vu.pc;
            const Program *p = program(entry);
            g_source = p ? (static_cast<uint32_t>(p - kPrograms) << 16) | (entry & 0xffffu) : 0xffffffffu;
            if (!p)
            {
                ++g_unknown;
                return;
            }
            Vu1Io io;
            io.mem = g_vu.mem.data();
            io.top = g_vu.top;
            io.itop = g_vu.itop;
            io.kick = kick;
            if (g_callNumber == kTraceCall)
            {
                io.trace = true;
                std::memcpy(g_traceVf, g_ctx.vu0_vf, sizeof g_traceVf);
                for (int k = 0; k < 16; ++k)
                    g_traceVi[k] = g_ctx.vi[k];
                std::printf("[cod5:vu1t] call %llu: %s from 0x%x top %x itop %x\n", (unsigned long long)g_callNumber, p->name,
                            call ? (imm * 8u) & 0x3fffu : g_vu.pc, io.top, io.itop);
                for (int k = 0; k < 32; ++k)
                    std::printf("[cod5:vu1t] vf%02d %08x %08x %08x %08x  %g %g %g %g\n", k, g_traceVf[k].u[0], g_traceVf[k].u[1],
                                g_traceVf[k].u[2], g_traceVf[k].u[3], traceF(g_traceVf[k].u[0]), traceF(g_traceVf[k].u[1]), traceF(g_traceVf[k].u[2]),
                                traceF(g_traceVf[k].u[3]));
                for (int k = 0; k < 16; ++k)
                    std::printf("[cod5:vu1t] vi%02d %04x\n", k, g_traceVi[k] & 0xffffu);
                if (FILE *f = std::fopen("cod5_vu1_trace_mem.bin", "wb"))
                {
                    std::fwrite(g_vu.mem.data(), 1, g_vu.mem.size(), f);
                    std::fclose(f);
                }
            }
            const uint32_t from = call ? (imm * 8u) & 0x3fffu : g_vu.pc;
            g_vu.pc = p->run(&g_ctx, io, from);
            kickEnd(io);
            // COD5_VU1_TRACE=1: each call's program, entry, cycles and end (the first 200, and every slow one).
            static int traced = 0;
            if (trace() && (traced++ < 200 || io.cycles > 200000u))
                std::printf("[cod5:vu1] call %llu: %s from 0x%x: %llu cycles, next 0x%x top %x itop %x%s\n", (unsigned long long)g_callNumber, p->name, from,
                            (unsigned long long)io.cycles, g_vu.pc, io.top, io.itop, io.fault != ~0u ? " (stopped)" : "");
            if (io.fault != ~0u && g_reported.insert(0x1000000000000000ull | (uint64_t(io.fault) << 8) | (from & 0xff)).second)
                std::fprintf(stderr, "[cod5:vu1] %s from 0x%x: no translation at 0x%x\n", p->name, from, io.fault);
            if (io.slow != ~0u)
            {
                // A start or computed jump the tight translation lacks (recomp/cod5_vu1_entries.txt takes the starts).
                static std::map<std::pair<const Program *, uint32_t>, uint64_t> slow;
                const uint64_t n = ++slow[{p, io.slow}];
                if (n == 1 || n == 1000 || n == 100000)
                    std::fprintf(stderr, "[cod5:vu1] %s: 0x%x taken by the full translation (%llu times)\n", p->name, io.slow,
                                 (unsigned long long)n);
            }
            g_ctx.vi[0] = 0;
            g_ctx.vu0_vf[0].u[0] = g_ctx.vu0_vf[0].u[1] = g_ctx.vu0_vf[0].u[2] = 0;
            g_ctx.vu0_vf[0].u[3] = 0x3F800000u;
        }

        // The common unpack's vectors (unpack's fast path): VL 0..2 (32, 16, 8-bit fields), VN + 1 fields given (the rest
        // repeated), a skipping write (CL >= WL). Each vector's place counted (no divide per vector, the costliest part of
        // the VIF's time with the unpacks the frame has).
        template <uint32_t VL, uint32_t VN>
        void unpackStraightAs(bool usn, const uint8_t *bytes, uint32_t n, uint32_t addr, uint32_t cl, uint32_t wl)
        {
            constexpr uint32_t fields = VN + 1;
            constexpr uint32_t pick[4] = {VN == 0 ? 0u : 0u, VN == 0 ? 0u : 1u % fields, VN == 0 ? 0u : 2u <= VN ? 2u : 2u % fields,
                                          VN == 0 ? 0u : 3u <= VN ? 3u : 3u % fields};
            uint8_t *mem = g_vu.mem.data();
            uint32_t cycle = 0, qword = addr;
            const uint32_t skip = cl - wl + 1;
            for (uint32_t k = 0; k < n; ++k)
            {
                const size_t first = static_cast<size_t>(k) * fields;
                uint32_t out[4];
                for (uint32_t f = 0; f < 4; ++f)
                {
                    const size_t at = first + pick[f];
                    uint32_t v;
                    if constexpr (VL == 0)
                        std::memcpy(&v, bytes + at * 4, 4);
                    else if constexpr (VL == 1)
                    {
                        uint16_t h;
                        std::memcpy(&h, bytes + at * 2, 2);
                        v = usn ? h : static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(h)));
                    }
                    else
                        v = usn ? bytes[at] : static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(bytes[at])));
                    out[f] = v;
                }
                std::memcpy(mem + (qword & 0x3ffu) * 16u, out, 16);
                if (++cycle == wl)
                {
                    cycle = 0;
                    qword += skip;
                }
                else
                    ++qword;
            }
        }

        void unpackStraight(uint32_t vn, uint32_t vl, bool usn, const uint8_t *bytes, uint32_t n, uint32_t addr, uint32_t cl,
                            uint32_t wl)
        {
            using Fn = void (*)(bool, const uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t);
            static constexpr Fn table[3][4] = {
                {unpackStraightAs<0, 0>, unpackStraightAs<0, 1>, unpackStraightAs<0, 2>, unpackStraightAs<0, 3>},
                {unpackStraightAs<1, 0>, unpackStraightAs<1, 1>, unpackStraightAs<1, 2>, unpackStraightAs<1, 3>},
                {unpackStraightAs<2, 0>, unpackStraightAs<2, 1>, unpackStraightAs<2, 2>, unpackStraightAs<2, 3>}};
            table[vl][vn](usn, bytes, n, addr, cl, wl);
        }

        // UNPACK (cmd 0x60..0x7f): num vectors written from the data at w[i], CYCLE's skipping / filling write, MODE,
        // MASK (the m bit), USN, FLG (TOPS added). Returns the words of data used.
        size_t unpack(uint32_t cmd, uint32_t num, uint32_t imm, const uint32_t *data, size_t words)
        {
            const uint32_t vn = (cmd >> 2) & 3, vl = cmd & 3;
            const bool masked = (cmd >> 4) & 1, usn = (imm >> 14) & 1;
            if (trace())
            {
                static std::set<uint64_t> seen;
                const uint64_t key = uint64_t(cmd) | uint64_t(usn) << 8 | uint64_t(g_vu.mode) << 9 | uint64_t(g_vu.cl) << 16 |
                                     uint64_t(g_vu.wl) << 24 | (masked ? uint64_t(g_vu.mask) << 32 : 0);
                if (seen.insert(key).second)
                    std::printf("[cod5:vu1] UNPACK %02x (V%u-%u%s%s) cl %u wl %u mode %u mask %08x row %08x %08x %08x %08x\n",
                                cmd, vn + 1, vl == 3 ? 5u : 32u >> vl, usn ? " usn" : "", masked ? " masked" : "", g_vu.cl,
                                g_vu.wl, g_vu.mode, masked ? g_vu.mask : 0u, g_vu.row[0], g_vu.row[1], g_vu.row[2], g_vu.row[3]);
            }
            uint32_t addr = imm & 0x3ffu;
            if ((imm >> 15) & 1)
                addr += g_vu.tops;
            const uint32_t n = num ? num : 256u;
            // (CL 0: a filling write of nothing but fill, no data used: the game sets its models' constant colour so,
            // CL 0 WL 48 with every field masked to ROW)
            const uint32_t cl = g_vu.cl, wl = g_vu.wl ? g_vu.wl : 1u;
            const uint32_t bitsPerField = vl == 3 ? 16u : 32u >> vl; // V4-5: one 16-bit word per vector
            const uint32_t fields = vn + 1;
            const uint32_t bitsPerVector = vl == 3 ? 16u : bitsPerField * fields;
            // The data vectors: all of them in a skipping write (CL >= WL); CL of each WL in a filling one.
            uint32_t dataVectors = n;
            if (wl > cl)
                dataVectors = cl * (n / wl) + std::min(n % wl, cl);
            const size_t used = (static_cast<size_t>(bitsPerVector) * dataVectors + 31) / 32;
            // The common form (most of the frame's unpacks): 32-bit fields, no mask, no mode, a skipping write. The
            // fields copied straight, the rest repeated as the general path does.
            if (vl != 3 && !masked && g_vu.mode == 0 && wl <= cl && used <= words)
            {
                unpackStraight(vn, vl, usn, reinterpret_cast<const uint8_t *>(data), n, addr, cl, wl);
                return used;
            }
            uint32_t vector = 0;
            auto field = [&](uint32_t index) -> uint32_t
            {
                const uint64_t bit = static_cast<uint64_t>(vector) * bitsPerVector + static_cast<uint64_t>(index) * bitsPerField;
                const size_t word = static_cast<size_t>(bit / 32);
                if (word >= words)
                    return 0;
                uint32_t v = data[word] >> (bit % 32);
                if (bitsPerField == 32)
                    return v;
                v &= (1u << bitsPerField) - 1u;
                if (!usn && (v >> (bitsPerField - 1)) & 1u)
                    v |= ~((1u << bitsPerField) - 1u);
                return v;
            };
            uint32_t cycle = 0, qword = addr; // (k % wl; and addr + (k / wl) * cl + k % wl, or addr + k)
            for (uint32_t k = 0; k < n; ++k, qword += wl <= cl && cycle == wl - 1 ? cl - wl + 1 : 1, cycle = cycle == wl - 1 ? 0 : cycle + 1)
            {
                const bool fill = wl > cl && cycle >= cl;
                uint32_t value[4] = {};
                if (!fill)
                {
                    if (vl == 3) // V4-5: RGBA 5:5:5:1 to four bytes
                    {
                        const uint32_t h = field(0) & 0xffffu;
                        value[0] = (h & 31u) << 3;
                        value[1] = ((h >> 5) & 31u) << 3;
                        value[2] = ((h >> 10) & 31u) << 3;
                        value[3] = ((h >> 15) & 1u) << 7;
                    }
                    else
                        for (uint32_t f = 0; f < 4; ++f) // S: one value in every field; V2 / V3: the fields given, the rest repeated
                            value[f] = field(vn == 0 ? 0u : f <= vn ? f : f % (vn + 1));
                    ++vector;
                }
                uint8_t *q = g_vu.mem.data() + (qword & 0x3ffu) * 16u;
                const uint32_t row = std::min(cycle, 3u);
                for (uint32_t f = 0; f < 4; ++f)
                {
                    uint32_t m = masked ? (g_vu.mask >> (2 * (row * 4 + f))) & 3u : 0u;
                    if (fill && !masked)
                        m = 1; // (a filling write's vectors with no mask: ROW)
                    if (m == 3)
                        continue; // write-protected
                    uint32_t out;
                    if (m == 1)
                        out = g_vu.row[f];
                    else if (m == 2)
                        out = g_vu.col[row];
                    else
                    {
                        out = value[f];
                        if (g_vu.mode == 1)
                            out += g_vu.row[f];
                        else if (g_vu.mode == 2)
                            out = g_vu.row[f] = out + g_vu.row[f];
                    }
                    std::memcpy(q + 4 * f, &out, 4);
                }
            }
            return used;
        }
    } // namespace

    void setGifSink(GifSink sink) { g_sink = sink; }
    uint32_t source() { return g_source; }
    uint64_t callNumber() { return g_callNumber; }
    void vu1TracePair(Vu1Io &, R5900Context *ctx, uint32_t pc, uint32_t cycle, uint32_t q)
    {
        std::printf("[cod5:vu1t] %04x c%u", pc, cycle);
        for (int k = 0; k < 32; ++k)
            if (std::memcmp(&g_traceVf[k], &ctx->vu0_vf[k], sizeof(Vec)) != 0)
            {
                g_traceVf[k] = ctx->vu0_vf[k];
                std::printf(" vf%d=%g,%g,%g,%g", k, traceF(ctx->vu0_vf[k].u[0]), traceF(ctx->vu0_vf[k].u[1]), traceF(ctx->vu0_vf[k].u[2]), traceF(ctx->vu0_vf[k].u[3]));
            }
        for (int k = 0; k < 16; ++k)
            if (g_traceVi[k] != ctx->vi[k])
            {
                g_traceVi[k] = ctx->vi[k];
                std::printf(" vi%d=%x", k, ctx->vi[k] & 0xffffu);
            }
        if (q != g_traceQ)
        {
            g_traceQ = q;
            float f;
            std::memcpy(&f, &q, 4);
            std::printf(" Q=%g", f);
        }
        if (ctx->vu0_clip_flags != g_traceClip)
        {
            g_traceClip = ctx->vu0_clip_flags;
            std::printf(" clip=%06x", g_traceClip);
        }
        if (ctx->vu0_mac != g_traceMac)
        {
            g_traceMac = ctx->vu0_mac;
            std::printf(" mac=%04x", g_traceMac);
        }
        std::printf("\n");
    }
    const char *programName(uint32_t source)
    {
        const uint32_t index = source >> 16;
        return index < kProgramCount ? kPrograms[index].name : "?";
    }

    size_t command(const uint32_t *w, size_t i, size_t size)
    {
        const uint32_t code = w[i++];
        const uint32_t cmd = (code >> 24) & 0x7f, num = (code >> 16) & 0xff, imm = code & 0xffff;
        // COD5_VU1_TRACE=1: each distinct BASE / OFFSET / ITOP / MSCAL value, with the command before it.
        static uint32_t lastCode = 0;
        if (trace() && (cmd == 0x02 || cmd == 0x03 || cmd == 0x04 || cmd == 0x14 || cmd == 0x15))
        {
            static std::set<uint64_t> seen;
            if (seen.insert(uint64_t(cmd) << 32 | imm).second)
                std::printf("[cod5:vif] %s %#x (code %08x, after %08x)\n",
                            cmd == 0x02 ? "OFFSET" : cmd == 0x03 ? "BASE" : cmd == 0x04 ? "ITOP" : "MSCAL", imm, code, lastCode);
        }
        lastCode = code;
        if (cmd >= 0x60)
            return i + unpack(cmd, num, imm, w + i, size - i);
        switch (cmd)
        {
        case 0x01: g_vu.cl = imm & 0xff; g_vu.wl = (imm >> 8) & 0xff; if (!g_vu.wl) g_vu.wl = 256; break; // STCYCL
        case 0x02: g_vu.offset = imm & 0x3ff; g_vu.dbf = 0; g_vu.tops = g_vu.base; break;                // OFFSET
        case 0x03: g_vu.base = imm & 0x3ff; break;                                                        // BASE
        case 0x04: g_vu.itops = imm & 0x3ff; break;                                                       // ITOP
        case 0x05: g_vu.mode = imm & 3; break;                                                            // STMOD
        case 0x14: case 0x15: start(true, imm); break;                                                     // MSCAL, MSCALF
        case 0x17: start(false, 0); break;                                                                 // MSCNT
        case 0x20: if (i < size) g_vu.mask = w[i]; i += 1; break;                                         // STMASK
        case 0x30: for (int k = 0; k < 4 && i + k < size; ++k) g_vu.row[k] = w[i + k]; i += 4; break;      // STROW
        case 0x31: for (int k = 0; k < 4 && i + k < size; ++k) g_vu.col[k] = w[i + k]; i += 4; break;      // STCOL
        case 0x4a: // MPG: num pairs (0: 256) to micro address imm
        {
            const uint32_t pairs = num ? num : 256u;
            bool changed = false; // (the game sends the same program again for each model: the same words keep it)
            for (uint32_t k = 0; k < pairs && i + 2 * k + 1 < size; ++k)
            {
                const uint32_t at = ((imm + k) & 0x7ffu) * 2u;
                changed |= g_vu.micro[at] != w[i + 2 * k] || g_vu.micro[at + 1] != w[i + 2 * k + 1];
                g_vu.micro[at] = w[i + 2 * k];
                g_vu.micro[at + 1] = w[i + 2 * k + 1];
            }
            const uint32_t end = std::min<uint32_t>(2048u, imm + pairs);
            if (end > g_vu.microPairs)
            {
                g_vu.microPairs = end;
                changed = true;
            }
            if (changed)
                ++g_vu.microGeneration;
            i += static_cast<size_t>(pairs) * 2;
            break;
        }
        default: break; // NOP, MSKPATH3, MARK, FLUSHE, FLUSH, FLUSHA: nothing to wait for natively
        }
        return i;
    }

    void frameStats(uint64_t &calls, uint64_t &kicks, uint64_t &unknown)
    {
        calls = g_calls;
        kicks = g_kicks;
        unknown = g_unknown;
        g_calls = g_kicks = g_unknown = 0;
    }

    void state(bozo::state::Archive &a)
    {
        bozo::state::pod(a, g_vu);
        bozo::state::pod(a, g_ctx);
        if (a.loading())
            g_byEntryGeneration = 0;
    }
    void dumpMemory(const char *path)
    {
        if (FILE *f = std::fopen(path, "wb"))
        {
            std::fwrite(g_vu.mem.data(), 1, g_vu.mem.size(), f);
            std::fclose(f);
        }
    }
} // namespace cod5::vu1

// Call of Duty: World at War's textures (from Breath_Of_Fire_Dragon_Quarter_Recomp's runtime/bofdq_tex.cpp). The game's
// images reach the GS as GIF IMAGE transfers in the chains it sends (runtime/cod5_gs.cpp) and local-to-local copies
// (TRXDIR 2). The game places them freely: a texture a block at a
// time, a picture in pieces at (x, y) offsets of a bigger one, a palette in a window of a long one, the same 4-bit image
// read as 8-bit. So the port keeps the images where the game put them: a 4 MB store laid out as the GS's local memory
// (its page, block and column arrangement for each format; the tables from Amplitude_Recomp's amp_gs_state.cpp), and a
// draw's TEX0 is decoded from there to RGBA, cached until a page it reads is written again. Nothing is drawn into the
// store (no rasterising: the draws are the renderer's).
//
// Alpha stays the GS's (0x80 is opaque): the renderer scales a texel's alpha by 255 / 128 itself.
#include "cod5_gs.h"

#include "bozo/ee/dispatcher.h"
#include "bozo/hash.h"
#include "bozo/render/texture.h"
#include "bozo/state.h"

#include <algorithm>
#include <bit>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace cod5::tex
{
    namespace
    {
        struct Params
        {
            uint32_t dbp = 0, dbw = 0, psm = 0, x = 0, y = 0, w = 0, h = 0;
        };
        void io(bozo::state::Archive &a, Params &p) { bozo::state::pod(a, p); }

        // The registry is the game thread's; locked so a reader on another thread stays possible.
        std::recursive_mutex g_lock;
        std::unordered_map<uint32_t, Params> g_packets; // load packet address -> its parameters

        bool trace()
        {
            static const bool on = [] { const char *e = std::getenv("COD5_TEX_TRACE"); return e && *e == '1'; }();
            return on;
        }

        int16_t s16(uint32_t v) { return static_cast<int16_t>(v & 0xffffu); }

        uint32_t bitsPerPixel(uint32_t psm)
        {
            switch (psm)
            {
            case 0x00: case 0x30: return 32;                       // CT32, Z32
            case 0x01: case 0x31: return 24;                       // CT24, Z24
            case 0x02: case 0x0a: case 0x32: case 0x3a: return 16; // CT16, CT16S, Z16, Z16S
            case 0x13: case 0x1b: return 8;                        // T8, T8H
            case 0x14: case 0x24: case 0x2c: return 4;             // T4, T4HL, T4HH
            default: return 0;
            }
        }
        bool isIndexed(uint32_t psm) { return psm == 0x13 || psm == 0x14 || psm == 0x1b || psm == 0x24 || psm == 0x2c; }

        // ---- The local memory (4 MB) and its arrangements ----
        std::vector<uint32_t> g_mem(1u << 20);
        std::array<uint64_t, 512> g_pageGeneration{}; // per 8 KB page: the generation of its last change (0: never written)
        uint64_t g_generation = 1;
        uint64_t g_changes = 0;      // bytes changed in the store, all told (the recent textures' quick check)
        uint64_t g_clutVersion = 0;  // CLUT loads that changed the buffer

        constexpr uint8_t kBlock32[4][8] = {{0, 1, 4, 5, 16, 17, 20, 21}, {2, 3, 6, 7, 18, 19, 22, 23},
                                            {8, 9, 12, 13, 24, 25, 28, 29}, {10, 11, 14, 15, 26, 27, 30, 31}};
        constexpr uint8_t kBlock16[8][4] = {{0, 2, 8, 10},    {1, 3, 9, 11},    {4, 6, 12, 14},   {5, 7, 13, 15},
                                            {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}};
        constexpr uint8_t kBlock16S[8][4] = {{0, 2, 16, 18}, {1, 3, 17, 19}, {8, 10, 24, 26},  {9, 11, 25, 27},
                                             {4, 6, 20, 22}, {5, 7, 21, 23}, {12, 14, 28, 30}, {13, 15, 29, 31}};
        constexpr uint8_t kColumn32[8][8] = {{0, 1, 4, 5, 8, 9, 12, 13},       {2, 3, 6, 7, 10, 11, 14, 15},
                                             {16, 17, 20, 21, 24, 25, 28, 29}, {18, 19, 22, 23, 26, 27, 30, 31},
                                             {32, 33, 36, 37, 40, 41, 44, 45}, {34, 35, 38, 39, 42, 43, 46, 47},
                                             {48, 49, 52, 53, 56, 57, 60, 61}, {50, 51, 54, 55, 58, 59, 62, 63}};
        constexpr uint8_t kColumn16[8][16] = {
            {0, 2, 8, 10, 16, 18, 24, 26, 1, 3, 9, 11, 17, 19, 25, 27},
            {4, 6, 12, 14, 20, 22, 28, 30, 5, 7, 13, 15, 21, 23, 29, 31},
            {32, 34, 40, 42, 48, 50, 56, 58, 33, 35, 41, 43, 49, 51, 57, 59},
            {36, 38, 44, 46, 52, 54, 60, 62, 37, 39, 45, 47, 53, 55, 61, 63},
            {64, 66, 72, 74, 80, 82, 88, 90, 65, 67, 73, 75, 81, 83, 89, 91},
            {68, 70, 76, 78, 84, 86, 92, 94, 69, 71, 77, 79, 85, 87, 93, 95},
            {96, 98, 104, 106, 112, 114, 120, 122, 97, 99, 105, 107, 113, 115, 121, 123},
            {100, 102, 108, 110, 116, 118, 124, 126, 101, 103, 109, 111, 117, 119, 125, 127}};
        constexpr uint8_t kColumn8[16][16] = {
            {0, 4, 16, 20, 32, 36, 48, 52, 2, 6, 18, 22, 34, 38, 50, 54},
            {8, 12, 24, 28, 40, 44, 56, 60, 10, 14, 26, 30, 42, 46, 58, 62},
            {33, 37, 49, 53, 1, 5, 17, 21, 35, 39, 51, 55, 3, 7, 19, 23},
            {41, 45, 57, 61, 9, 13, 25, 29, 43, 47, 59, 63, 11, 15, 27, 31},
            {96, 100, 112, 116, 64, 68, 80, 84, 98, 102, 114, 118, 66, 70, 82, 86},
            {104, 108, 120, 124, 72, 76, 88, 92, 106, 110, 122, 126, 74, 78, 90, 94},
            {65, 69, 81, 85, 97, 101, 113, 117, 67, 71, 83, 87, 99, 103, 115, 119},
            {73, 77, 89, 93, 105, 109, 121, 125, 75, 79, 91, 95, 107, 111, 123, 127},
            {128, 132, 144, 148, 160, 164, 176, 180, 130, 134, 146, 150, 162, 166, 178, 182},
            {136, 140, 152, 156, 168, 172, 184, 188, 138, 142, 154, 158, 170, 174, 186, 190},
            {161, 165, 177, 181, 129, 133, 145, 149, 163, 167, 179, 183, 131, 135, 147, 151},
            {169, 173, 185, 189, 137, 141, 153, 157, 171, 175, 187, 191, 139, 143, 155, 159},
            {224, 228, 240, 244, 192, 196, 208, 212, 226, 230, 242, 246, 194, 198, 210, 214},
            {232, 236, 248, 252, 200, 204, 216, 220, 234, 238, 250, 254, 202, 206, 218, 222},
            {193, 197, 209, 213, 225, 229, 241, 245, 195, 199, 211, 215, 227, 231, 243, 247},
            {201, 205, 217, 221, 233, 237, 249, 253, 203, 207, 219, 223, 235, 239, 251, 255}};
        constexpr uint16_t kColumn4[16][32] = {
            {0, 8, 32, 40, 64, 72, 96, 104, 2, 10, 34, 42, 66, 74, 98, 106, 4, 12, 36, 44, 68, 76, 100, 108, 6, 14, 38, 46, 70, 78, 102, 110},
            {16, 24, 48, 56, 80, 88, 112, 120, 18, 26, 50, 58, 82, 90, 114, 122, 20, 28, 52, 60, 84, 92, 116, 124, 22, 30, 54, 62, 86, 94, 118, 126},
            {65, 73, 97, 105, 1, 9, 33, 41, 67, 75, 99, 107, 3, 11, 35, 43, 69, 77, 101, 109, 5, 13, 37, 45, 71, 79, 103, 111, 7, 15, 39, 47},
            {81, 89, 113, 121, 17, 25, 49, 57, 83, 91, 115, 123, 19, 27, 51, 59, 85, 93, 117, 125, 21, 29, 53, 61, 87, 95, 119, 127, 23, 31, 55, 63},
            {192, 200, 224, 232, 128, 136, 160, 168, 194, 202, 226, 234, 130, 138, 162, 170, 196, 204, 228, 236, 132, 140, 164, 172, 198, 206, 230, 238, 134, 142, 166, 174},
            {208, 216, 240, 248, 144, 152, 176, 184, 210, 218, 242, 250, 146, 154, 178, 186, 212, 220, 244, 252, 148, 156, 180, 188, 214, 222, 246, 254, 150, 158, 182, 190},
            {129, 137, 161, 169, 193, 201, 225, 233, 131, 139, 163, 171, 195, 203, 227, 235, 133, 141, 165, 173, 197, 205, 229, 237, 135, 143, 167, 175, 199, 207, 231, 239},
            {145, 153, 177, 185, 209, 217, 241, 249, 147, 155, 179, 187, 211, 219, 243, 251, 149, 157, 181, 189, 213, 221, 245, 253, 151, 159, 183, 191, 215, 223, 247, 255},
            {256, 264, 288, 296, 320, 328, 352, 360, 258, 266, 290, 298, 322, 330, 354, 362, 260, 268, 292, 300, 324, 332, 356, 364, 262, 270, 294, 302, 326, 334, 358, 366},
            {272, 280, 304, 312, 336, 344, 368, 376, 274, 282, 306, 314, 338, 346, 370, 378, 276, 284, 308, 316, 340, 348, 372, 380, 278, 286, 310, 318, 342, 350, 374, 382},
            {321, 329, 353, 361, 257, 265, 289, 297, 323, 331, 355, 363, 259, 267, 291, 299, 325, 333, 357, 365, 261, 269, 293, 301, 327, 335, 359, 367, 263, 271, 295, 303},
            {337, 345, 369, 377, 273, 281, 305, 313, 339, 347, 371, 379, 275, 283, 307, 315, 341, 349, 373, 381, 277, 285, 309, 317, 343, 351, 375, 383, 279, 287, 311, 319},
            {448, 456, 480, 488, 384, 392, 416, 424, 450, 458, 482, 490, 386, 394, 418, 426, 452, 460, 484, 492, 388, 396, 420, 428, 454, 462, 486, 494, 390, 398, 422, 430},
            {464, 472, 496, 504, 400, 408, 432, 440, 466, 474, 498, 506, 402, 410, 434, 442, 468, 476, 500, 508, 404, 412, 436, 444, 470, 478, 502, 510, 406, 414, 438, 446},
            {385, 393, 417, 425, 449, 457, 481, 489, 387, 395, 419, 427, 451, 459, 483, 491, 389, 397, 421, 429, 453, 461, 485, 493, 391, 399, 423, 431, 455, 463, 487, 495},
            {401, 409, 433, 441, 465, 473, 497, 505, 403, 411, 435, 443, 467, 475, 499, 507, 405, 413, 437, 445, 469, 477, 501, 509, 407, 415, 439, 447, 471, 479, 503, 511}};

        // Each table a permutation (a mistyped entry would scramble textures silently): checked at start-up.
        template <class T, size_t R, size_t C> bool permutation(const T (&t)[R][C])
        {
            std::vector<int> seen(R * C, 0);
            for (size_t r = 0; r < R; ++r)
                for (size_t c = 0; c < C; ++c)
                    if (t[r][c] >= R * C || seen[t[r][c]]++)
                        return false;
            return true;
        }
        const bool g_tablesOk = [] {
            const bool ok = permutation(kBlock32) && permutation(kBlock16) && permutation(kBlock16S) && permutation(kColumn32) &&
                            permutation(kColumn16) && permutation(kColumn8) && permutation(kColumn4);
            if (!ok)
                std::fprintf(stderr, "[cod5:tex] a GS layout table is not a permutation\n");
            return ok;
        }();

        // Addresses: CT32 words, CT16 halfwords, T8 bytes, T4 nibbles; bp in 64-word blocks, bw in 64-pixel units.
        uint32_t addr32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
        {
            const uint32_t block = bp + ((y >> 5) * bw << 5) + ((x >> 6) << 5) + kBlock32[(y >> 3) & 3][(x >> 3) & 7];
            return ((block << 6) + kColumn32[y & 7][x & 7]) & 0xfffffu;
        }
        uint32_t addr16(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, bool s)
        {
            const uint32_t b = s ? kBlock16S[(y >> 3) & 7][(x >> 4) & 3] : kBlock16[(y >> 3) & 7][(x >> 4) & 3];
            const uint32_t block = bp + ((y >> 6) * bw << 5) + ((x >> 6) << 5) + b;
            return ((block << 7) + kColumn16[y & 7][x & 15]) & 0x1fffffu;
        }
        uint32_t addr8(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
        {
            const uint32_t block = bp + ((y >> 6) * ((bw + 1) >> 1) << 5) + ((x >> 7) << 5) + kBlock32[(y >> 4) & 3][(x >> 4) & 7];
            return ((block << 8) + kColumn8[y & 15][x & 15]) & 0x3fffffu;
        }
        uint32_t addr4(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
        {
            const uint32_t block = bp + ((y >> 7) * ((bw + 1) >> 1) << 5) + ((x >> 7) << 5) + kBlock16[(y >> 4) & 7][(x >> 5) & 3];
            return ((block << 9) + kColumn4[y & 15][x & 31]) & 0x7fffffu;
        }

        uint8_t *memBytes() { return reinterpret_cast<uint8_t *>(g_mem.data()); }
        uint16_t *mem16() { return reinterpret_cast<uint16_t *>(g_mem.data()); }

        // A write marks its page changed only when a value does change: the game sends its fonts and palettes again
        // every frame, and the same bytes keep their decoded textures.
        void touch(uint32_t wordAddress)
        {
            g_pageGeneration[(wordAddress >> 11) & 511u] = g_generation;
            ++g_changes;
        }

        void writePixel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t v)
        {
            auto put32 = [](uint32_t a, uint32_t value) {
                if (g_mem[a] != value)
                {
                    g_mem[a] = value;
                    touch(a);
                }
            };
            switch (psm)
            {
            case 0x00: case 0x30: put32(addr32(bp, bw, x, y), v); break;
            case 0x01: case 0x31: { const uint32_t a = addr32(bp, bw, x, y); put32(a, (g_mem[a] & 0xff000000u) | (v & 0xffffffu)); break; }
            case 0x02: case 0x0a: case 0x32: case 0x3a:
            {
                const uint32_t a = addr16(bp, bw, x, y, psm == 0x0a || psm == 0x3a);
                if (mem16()[a] != static_cast<uint16_t>(v))
                {
                    mem16()[a] = static_cast<uint16_t>(v);
                    touch(a >> 1);
                }
                break;
            }
            case 0x13:
            {
                const uint32_t a = addr8(bp, bw, x, y);
                if (memBytes()[a] != static_cast<uint8_t>(v))
                {
                    memBytes()[a] = static_cast<uint8_t>(v);
                    touch(a >> 2);
                }
                break;
            }
            case 0x14:
            {
                const uint32_t a = addr4(bp, bw, x, y);
                uint8_t &b = memBytes()[a >> 1];
                const uint8_t n = (a & 1) ? static_cast<uint8_t>((b & 0x0fu) | (v << 4)) : static_cast<uint8_t>((b & 0xf0u) | (v & 0x0fu));
                if (b != n)
                {
                    b = n;
                    touch(a >> 3);
                }
                break;
            }
            case 0x1b: { const uint32_t a = addr32(bp, bw, x, y); put32(a, (g_mem[a] & 0x00ffffffu) | (v << 24)); break; }
            case 0x24: { const uint32_t a = addr32(bp, bw, x, y); put32(a, (g_mem[a] & ~0x0f000000u) | ((v & 15u) << 24)); break; }
            case 0x2c: { const uint32_t a = addr32(bp, bw, x, y); put32(a, (g_mem[a] & ~0xf0000000u) | ((v & 15u) << 28)); break; }
            default: break;
            }
        }

        uint32_t readPixel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
        {
            switch (psm)
            {
            case 0x00: case 0x01: case 0x30: case 0x31: return g_mem[addr32(bp, bw, x, y)];
            case 0x02: case 0x0a: case 0x32: case 0x3a: return mem16()[addr16(bp, bw, x, y, psm == 0x0a || psm == 0x3a)];
            case 0x13: return memBytes()[addr8(bp, bw, x, y)];
            case 0x14: { const uint32_t a = addr4(bp, bw, x, y); return (memBytes()[a >> 1] >> ((a & 1) * 4)) & 15u; }
            case 0x1b: return g_mem[addr32(bp, bw, x, y)] >> 24;
            case 0x24: return (g_mem[addr32(bp, bw, x, y)] >> 24) & 15u;
            case 0x2c: return g_mem[addr32(bp, bw, x, y)] >> 28;
            default: return 0;
            }
        }

        // An image transfer's pixels (rows of w, packed as the transfer sends them: 4-bit pixels low nibble first, 24-bit
        // ones three bytes) written at (x, y) of the buffer at dbp, dbw wide.
        // The pixel loop specialised per format (the per-pixel format switch and the i % w division cost most of an
        // upload): Put(x, y, i) writes pixel i of the transfer at (x, y).
        template <class Put> void eachPixel(const Params &p, uint64_t pixels, Put put)
        {
            if (!p.w)
                return;
            uint64_t i = 0;
            for (uint32_t y = p.y; i < pixels; ++y)
                for (uint32_t x = p.x, e = p.x + p.w; x < e && i < pixels; ++x, ++i)
                    put(x, y, i);
        }

        // The uploads already made: the game streams its textures, sending the same images to the same blocks many times
        // a frame. An upload whose bytes, place and format match one made before is left out when none of the pages it
        // wrote has changed since (its generation): the memory already holds it.
        struct Uploaded
        {
            uint64_t generation = 0;
            std::array<uint64_t, 8> pages{}; // the 8 KB pages it covers
        };
        std::unordered_map<uint64_t, Uploaded> g_uploaded;

        void writeImage(const Params &p, const uint8_t *src, uint64_t bytes)
        {
            const uint32_t bpp = bitsPerPixel(p.psm), bw = std::max<uint32_t>(1u, p.dbw);
            const uint64_t pixels = std::min<uint64_t>(static_cast<uint64_t>(p.w) * p.h, bytes * 8 / bpp);
            const uint32_t bp = p.dbp;
            auto word = [src](uint64_t i) { uint32_t v; std::memcpy(&v, src + i * 4, 4); return v; };
            uint32_t base = 0; // the address of the pixel's block row (a block's columns: the tables), once per block
            const bool remembered = p.psm == 0x00 || p.psm == 0x30 || p.psm == 0x13 || p.psm == 0x14 || p.psm == 0x02 ||
                                    p.psm == 0x0a || p.psm == 0x32 || p.psm == 0x3a;
            uint64_t key = 0;
            bool skip = false;
            Uploaded made;
            if (remembered)
            {
                const uint64_t place[4] = {p.dbp | uint64_t(p.dbw) << 16 | uint64_t(p.psm) << 24, p.x | uint64_t(p.y) << 16,
                                           p.w | uint64_t(p.h) << 16, pixels};
                key = bozo::hash::xxh64(src, (pixels * bpp + 7) / 8, bozo::hash::xxh64(place, sizeof place, 0x636f6435u));
                const auto known = g_uploaded.find(key);
                if (known != g_uploaded.end())
                {
                    bool same = true;
                    for (size_t w = 0; w < 8 && same; ++w)
                        for (uint64_t bits = known->second.pages[w]; bits && same; bits &= bits - 1)
                            same = g_pageGeneration[w * 64 + static_cast<size_t>(std::countr_zero(bits))] <= known->second.generation;
                    skip = same;
                }
                made.generation = g_generation;
            }
            auto page = [&made](uint32_t index) { made.pages[(index >> 6) & 7u] |= 1ull << (index & 63u); };
            // Whole blocks (the transfer's corner and size on the format's block grid): each 256-byte block built apart, by
            // the column table, then compared and copied whole.
            uint32_t blockW = 0, blockH = 0;
            switch (p.psm)
            {
            case 0x00: case 0x30: blockW = 8; blockH = 8; break;
            case 0x02: case 0x0a: case 0x32: case 0x3a: blockW = 16; blockH = 8; break;
            case 0x13: blockW = 16; blockH = 16; break;
            case 0x14: blockW = 32; blockH = 16; break;
            default: break;
            }
            const bool whole = !skip && blockW && p.x % blockW == 0 && p.y % blockH == 0 && p.w % blockW == 0 &&
                               p.h % blockH == 0 && pixels == static_cast<uint64_t>(p.w) * p.h;
            if (whole)
            {
                alignas(16) uint8_t block[256];
                uint8_t *mem = memBytes();
                const bool s16 = p.psm == 0x0a || p.psm == 0x3a;
                for (uint32_t by = 0; by < p.h; by += blockH)
                    for (uint32_t bx = 0; bx < p.w; bx += blockW)
                    {
                        const uint32_t x0 = p.x + bx, y0 = p.y + by;
                        uint32_t at;
                        const uint64_t row0 = static_cast<uint64_t>(by) * p.w + bx;
                        switch (blockW * 100 + blockH)
                        {
                        case 808:
                            at = (addr32(bp, bw, x0, y0) * 4u) & ~255u;
                            for (uint32_t r = 0; r < 8; ++r)
                                for (uint32_t c = 0; c < 8; ++c)
                                    std::memcpy(block + kColumn32[r][c] * 4u, src + (row0 + uint64_t(r) * p.w + c) * 4, 4);
                            break;
                        case 1608:
                            at = (addr16(bp, bw, x0, y0, s16) * 2u) & ~255u;
                            for (uint32_t r = 0; r < 8; ++r)
                                for (uint32_t c = 0; c < 16; ++c)
                                    std::memcpy(block + kColumn16[r][c] * 2u, src + (row0 + uint64_t(r) * p.w + c) * 2, 2);
                            break;
                        case 1616:
                            at = addr8(bp, bw, x0, y0) & ~255u;
                            for (uint32_t r = 0; r < 16; ++r)
                            {
                                const uint8_t *line = src + row0 + uint64_t(r) * p.w;
                                for (uint32_t c = 0; c < 16; ++c)
                                    block[kColumn8[r][c]] = line[c];
                            }
                            break;
                        default:
                            at = (addr4(bp, bw, x0, y0) / 2u) & ~255u;
                            std::memset(block, 0, sizeof block);
                            for (uint32_t r = 0; r < 16; ++r)
                            {
                                const uint8_t *line = src + (row0 + uint64_t(r) * p.w) / 2; // w and bx even: whole bytes
                                for (uint32_t c = 0; c < 32; c += 2)
                                {
                                    const uint8_t two = line[c / 2];
                                    const uint16_t n0 = kColumn4[r][c], n1 = kColumn4[r][c + 1];
                                    block[n0 >> 1] |= static_cast<uint8_t>((two & 15u) << ((n0 & 1u) * 4));
                                    block[n1 >> 1] |= static_cast<uint8_t>((two >> 4) << ((n1 & 1u) * 4));
                                }
                            }
                            break;
                        }
                        at &= 0x3fffffu;
                        page(at >> 13);
                        if (std::memcmp(mem + at, block, 256) != 0)
                        {
                            std::memcpy(mem + at, block, 256);
                            touch(at / 4u);
                        }
                    }
            }
            switch (skip || whole ? 0xffu : p.psm)
            {
            case 0xffu: break;
            case 0x00: case 0x30:
                eachPixel(p, pixels, [&](uint32_t x, uint32_t y, uint64_t i) {
                    if ((x & 7u) == 0 || x == p.x) base = addr32(bp, bw, x & ~7u, y) - kColumn32[y & 7][0], page(base >> 11);
                    const uint32_t a = base + kColumn32[y & 7][x & 7], v = word(i);
                    if (g_mem[a] != v) { g_mem[a] = v; touch(a); }
                });
                break;
            case 0x13:
                eachPixel(p, pixels, [&](uint32_t x, uint32_t y, uint64_t i) {
                    if ((x & 15u) == 0 || x == p.x) base = addr8(bp, bw, x & ~15u, y) - kColumn8[y & 15][0], page(base >> 13);
                    const uint32_t a = base + kColumn8[y & 15][x & 15];
                    if (memBytes()[a] != src[i]) { memBytes()[a] = src[i]; touch(a >> 2); }
                });
                break;
            case 0x14:
                eachPixel(p, pixels, [&](uint32_t x, uint32_t y, uint64_t i) {
                    if ((x & 31u) == 0 || x == p.x) base = addr4(bp, bw, x & ~31u, y) - kColumn4[y & 15][0], page(base >> 14);
                    const uint32_t a = base + kColumn4[y & 15][x & 31], v = (src[i / 2] >> ((i & 1) * 4)) & 15u;
                    uint8_t &b = memBytes()[a >> 1];
                    const uint8_t n = (a & 1) ? static_cast<uint8_t>((b & 0x0fu) | (v << 4)) : static_cast<uint8_t>((b & 0xf0u) | v);
                    if (b != n) { b = n; touch(a >> 3); }
                });
                break;
            case 0x02: case 0x0a: case 0x32: case 0x3a:
            {
                const bool s = p.psm == 0x0a || p.psm == 0x3a;
                eachPixel(p, pixels, [&](uint32_t x, uint32_t y, uint64_t i) {
                    if ((x & 15u) == 0 || x == p.x) base = addr16(bp, bw, x & ~15u, y, s) - kColumn16[y & 7][0], page(base >> 12);
                    const uint32_t a = base + kColumn16[y & 7][x & 15];
                    uint16_t h; std::memcpy(&h, src + i * 2, 2);
                    if (mem16()[a] != h) { mem16()[a] = h; touch(a >> 1); }
                });
                break;
            }
            default:
                eachPixel(p, pixels, [&](uint32_t x, uint32_t y, uint64_t i) {
                    uint32_t v;
                    switch (bpp)
                    {
                    case 4: v = (src[i / 2] >> ((i & 1) * 4)) & 15u; break;
                    case 8: v = src[i]; break;
                    case 16: { uint16_t h; std::memcpy(&h, src + i * 2, 2); v = h; break; }
                    case 24: v = src[i * 3] | src[i * 3 + 1] << 8 | src[i * 3 + 2] << 16; break;
                    default: v = word(i); break;
                    }
                    writePixel(p.psm, bp, bw, x, y, v);
                });
                break;
            }
            if (remembered && !skip)
            {
                if (g_uploaded.size() >= 8192)
                    g_uploaded.clear();
                g_uploaded[key] = made;
            }
            // COD5_TEX_CHECK=1: every uploaded pixel read back by the per-pixel addressing (the block paths' check).
            static const bool check = std::getenv("COD5_TEX_CHECK") != nullptr;
            if (check && bpp != 24)
            {
                static uint64_t checked = 0, bad = 0;
                uint64_t i = 0;
                for (uint32_t y = p.y; i < pixels; ++y)
                    for (uint32_t x = p.x; x < p.x + p.w && i < pixels; ++x, ++i)
                    {
                        uint32_t v;
                        switch (bpp)
                        {
                        case 4: v = (src[i / 2] >> ((i & 1) * 4)) & 15u; break;
                        case 8: v = src[i]; break;
                        case 16: { uint16_t h; std::memcpy(&h, src + i * 2, 2); v = h; break; }
                        default: v = word(i); break;
                        }
                        const uint32_t r = readPixel(p.psm, bp, bw, x, y);
                        const uint32_t m = p.psm == 0x01 || p.psm == 0x31 ? 0xffffffu : 0xffffffffu;
                        if (((r ^ v) & m) != 0 && bad++ < 10)
                            std::printf("[cod5:tex] CHECK psm %#x (%u,%u) %x != %x\n", p.psm, x, y, r, v);
                        ++checked;
                    }
                if ((checked & ~0xfffffull) != ((checked - pixels) & ~0xfffffull))
                    std::printf("[cod5:tex] CHECK %llu pixels, %llu wrong\n", (unsigned long long)checked, (unsigned long long)bad);
            }
            ++g_generation;
            if (trace())
                std::printf("[cod5:tex] upload block %#x bw %u psm %#x at (%u,%u) %ux%u\n", p.dbp, p.dbw, p.psm, p.x, p.y, p.w, p.h);
        }

        // sceGsSetDefLoadImage(lp, dbp, dbw, dpsm, x, y, w, h): the parameters are kept for the upload.
        void setDefLoadImage(uint8_t *, R5900Context *ctx, Runtime *)
        {
            std::lock_guard<std::recursive_mutex> lock(g_lock);
            Params p;
            p.dbp = static_cast<uint32_t>(s16(ctx->r[5].uw[0])) & 0x3fffu;
            p.dbw = static_cast<uint32_t>(s16(ctx->r[6].uw[0])) & 0x3fu;
            p.psm = static_cast<uint32_t>(s16(ctx->r[7].uw[0])) & 0x3fu;
            p.x = static_cast<uint32_t>(s16(ctx->r[8].uw[0])) & 0x7ffu;
            p.y = static_cast<uint32_t>(s16(ctx->r[9].uw[0])) & 0x7ffu;
            p.w = static_cast<uint32_t>(s16(ctx->r[10].uw[0])) & 0xfffu;
            p.h = static_cast<uint32_t>(s16(ctx->r[11].uw[0])) & 0xfffu;
            g_packets[ctx->r[4].uw[0]] = p;
            ctx->r[2].ud[0] = 0;
            ctx->pc = ctx->r[31].uw[0];
        }

        // sceGsExecLoadImage(lp, src): the upload's texels into the store.
        void execLoadImage(uint8_t *ram, R5900Context *ctx, Runtime *)
        {
            std::lock_guard<std::recursive_mutex> lock(g_lock);
            const auto found = g_packets.find(ctx->r[4].uw[0]);
            const uint32_t src = ctx->r[5].uw[0] & 0x1ffffffu;
            if (found != g_packets.end())
            {
                const Params &p = found->second;
                const uint32_t bpp = bitsPerPixel(p.psm);
                const uint64_t bytes = (static_cast<uint64_t>(p.w) * p.h * bpp + 7) / 8;
                if (bpp && bytes && src + bytes <= 0x2000000u)
                    writeImage(p, ram + src, bytes);
                else if (trace())
                    std::printf("[cod5:tex] upload psm %#x %ux%u from %#x skipped\n", p.psm, p.w, p.h, src);
            }
            ctx->r[2].ud[0] = 0;
            ctx->pc = ctx->r[31].uw[0];
        }

        // ---- Colours, alpha as the GS's (0x80 opaque) ----
        // TEXA (the game's last write): the alpha of 16- and 24-bit texels, TA0 / TA1 by bit 15, AEM: black is clear.
        uint64_t g_texa = 0x0000008000000080ull;

        uint32_t colour16(uint32_t v)
        {
            const uint32_t r = (v & 31u) << 3, g = (v >> 5 & 31u) << 3, b = (v >> 10 & 31u) << 3;
            uint32_t a = static_cast<uint32_t>((v & 0x8000u) ? (g_texa >> 32) & 0xffu : g_texa & 0xffu);
            if (((g_texa >> 15) & 1u) && !(v & 0x7fffu))
                a = 0;
            return r | g << 8 | b << 16 | a << 24;
        }
        uint32_t colour24(uint32_t v)
        {
            uint32_t a = static_cast<uint32_t>(g_texa & 0xffu);
            if (((g_texa >> 15) & 1u) && !(v & 0xffffffu))
                a = 0;
            return (v & 0xffffffu) | a << 24;
        }
        uint32_t paletteColour(uint32_t cpsm, uint32_t raw) { return cpsm == 0x00 ? raw : colour16(raw); }

        // ---- The GS's CLUT buffer: a 16 x 16 grid of entries (two for CT16: CSA 16..31 the second). A TEX0 (or TEX2)
        // write whose CLD asks for it loads it, and the indexed textures read it, not memory.
        // - Loads, CSM1: an 8-bit palette fills the grid from the 16 x 16 rectangle at CBP; a 4-bit one fills the 8 x 2
        //   tile of its CSA (the tile of entries CSA x 16 .. + 15 in CSM1 order) from the 8 x 2 rectangle at CBP. CSM2:
        //   TEXCLUT's line (COU x 16, COV of a CBW-wide buffer) into the grid in a straight line.
        // - Reads, by the drawing TEX0's CSM: CSM1 reads entry k (an 8-bit texel, or CSA x 16 + a 4-bit one) at its CSM1
        //   place (bits 3 and 4 swapped); CSM2 reads the grid in a straight line.
        // The game draws its 4-bit images with CLD 0 after an 8-bit load: the ID card and keyboard (CSM1, CSA picking a
        // tile, index 0 clear in each) and the main menu's font (CSM2, CSA 0: the grid's first row, the window of a long
        // ramp the game uploads 16 entries further for each item). Each entry keeps where it came from and is read at the
        // draw. ----
        struct ClutSlot
        {
            uint32_t cbp = 0, cpsm = 0, bw = 1, x = 0, y = 0;
            bool valid = false;
        };
        ClutSlot g_clut[512]; // CT32: 256 entries (CSA 0..15), CT16: 512 (CSA 0..31)
        uint32_t g_cbp0 = 0, g_cbp1 = 0;
        uint64_t g_texclut = 0;

        uint32_t csm1Index(uint32_t v)
        {
            uint32_t x, y;
            bozo::render::csm1Position(v & 0xffu, x, y);
            return y * 16u + x;
        }

        // Entry k's place in the grid: CSM1 order or a straight line.
        uint32_t gridIndex(uint32_t k, bool csm2) { return csm2 ? k & 511u : (csm1Index(k) | (k & 0x100u)); }

        uint32_t clutFormat(uint64_t tex0)
        {
            const uint32_t cpsm = static_cast<uint32_t>(tex0 >> 51 & 0xfu);
            return cpsm == 0 || cpsm == 1 ? 0x00u : cpsm == 0xa ? 0x0au : 0x02u;
        }

        // The palette an indexed texture reads (8-bit: 256 entries, 4-bit: 16), the newest page change it read, and a
        // key of where each entry came from.
        void palette(bool eight, bool csm2, uint32_t cpsm, uint32_t cbp, uint32_t csa, uint32_t *out, uint64_t &generation,
                     uint64_t &key)
        {
            uint64_t h = 1469598103934665603ull;
            const uint32_t n = eight ? 256u : 16u;
            for (uint32_t v = 0; v < n; ++v)
            {
                const ClutSlot &s = g_clut[gridIndex(eight ? v : csa * 16u + v, csm2)];
                ClutSlot from = s;
                if (!s.valid) // nothing loaded there: the TEX0's own palette, CSM1
                {
                    from = ClutSlot{cbp, cpsm, 1, 0, 0, true};
                    bozo::render::csm1Position((csa * 16u + v) & 0xffu, from.x, from.y);
                    from.y += ((csa * 16u + v) >> 8) * 16u;
                    h = (h ^ 0xffffffffffffffffull) * 1099511628211ull;
                }
                else
                    h = (h ^ (s.cbp | static_cast<uint64_t>(s.cpsm) << 14 | static_cast<uint64_t>(s.bw) << 18 |
                              static_cast<uint64_t>(s.x) << 24 | static_cast<uint64_t>(s.y) << 40)) * 1099511628211ull;
                const uint32_t a = from.cpsm == 0x00 ? addr32(from.cbp, from.bw, from.x, from.y)
                                                     : addr16(from.cbp, from.bw, from.x, from.y, from.cpsm == 0x0a) >> 1;
                generation = std::max(generation, g_pageGeneration[(a >> 11) & 511u]);
                out[v] = paletteColour(from.cpsm, readPixel(from.cpsm, from.cbp, from.bw, from.x, from.y));
            }
            key = h;
        }

        // The newest page change over where a texture reads (its rows at its buffer width): 0 when nothing was ever
        // written there.
        uint64_t texelGeneration(uint32_t tbp, uint32_t tbw, uint32_t psm, uint32_t tw, uint32_t th)
        {
            const uint32_t bpp = bitsPerPixel(psm);
            const uint32_t width = std::max(tw, std::max(tbw, 1u) * 64u);
            const uint64_t bytes = static_cast<uint64_t>(width) * th * bpp / 8 + 8192;
            uint64_t generation = 0;
            for (uint64_t p = tbp / 32u; p <= (tbp * 256ull + bytes) / 8192u && p < 512u; ++p)
                generation = std::max(generation, g_pageGeneration[p]);
            return generation;
        }

        struct Cached
        {
            std::shared_ptr<bozo::render::Texture> texture;
            uint64_t generation = 0, texa = 0;
        };
        std::unordered_map<uint64_t, Cached> g_cache;
        std::unordered_map<uint64_t, std::shared_ptr<bozo::render::Texture>> g_byContent; // by the hash of what it reads
        // Each 8 KB page's hash, kept until the page changes (its generation): a big texture's content is told by its
        // pages' hashes, not by hashing all it reads again. The post effects read the whole store (a 1024 x 1024 T8 or
        // CT16 view from block 0, through several palettes), and each frame's uploads change a page of it somewhere:
        // re-hashed whole, 1 to 2 MB each, several times a frame, they were most of the GS stage's time in The Rhine's
        // foliage (its colour grade is such a view).
        std::array<uint64_t, 512> g_pageHash{};
        std::array<uint64_t, 512> g_pageHashGeneration{}; // the page's generation the hash is of (~0: none yet)
        bool g_pageHashesValid = false;

        uint64_t pageHash(uint32_t page)
        {
            if (!g_pageHashesValid)
            {
                g_pageHashGeneration.fill(~0ull);
                g_pageHashesValid = true;
            }
            if (g_pageHashGeneration[page] != g_pageGeneration[page])
            {
                g_pageHash[page] = bozo::hash::xxh64(memBytes() + static_cast<size_t>(page) * 8192u, 8192, page);
                g_pageHashGeneration[page] = g_pageGeneration[page];
            }
            return g_pageHash[page];
        }
        // The texture TEX0 names, decoded from the store (cached by page changes): fromTex0's slow path.
        std::shared_ptr<const bozo::render::Texture> decode(uint64_t tex0);
    } // namespace

    std::shared_ptr<const bozo::render::Texture> fromTex0(uint64_t tex0)
    {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        const uint32_t psm = static_cast<uint32_t>(tex0 >> 20 & 0x3fu);
        const uint32_t tw = 1u << (tex0 >> 26 & 0xfu), th = 1u << (tex0 >> 30 & 0xfu);
        if (!bitsPerPixel(psm) || tw > 1024 || th > 1024)
            return nullptr;
        // The textures used lately: still good while nothing in the store, the CLUT buffer or TEXA changed since (a frame
        // opens a batch per draw, most with a texture it drew a moment before).
        struct Recent
        {
            uint64_t tex0 = ~0ull, texa = 0, changes = ~0ull, clut = ~0ull;
            std::shared_ptr<const bozo::render::Texture> texture;
        };
        static Recent recent[64];
        Recent &r = recent[(tex0 ^ (tex0 >> 14) ^ (tex0 >> 37) ^ (tex0 >> 56)) & 63u];
        if (r.tex0 == tex0 && r.texa == g_texa && r.changes == g_changes && r.clut == g_clutVersion)
            return r.texture;
        r.tex0 = tex0;
        r.texa = g_texa;
        r.changes = g_changes;
        r.clut = g_clutVersion;
        r.texture = decode(tex0);
        return r.texture;
    }

    std::shared_ptr<const bozo::render::Texture> fromTex0(uint64_t tex0, uint32_t levels, uint64_t miptbp1, uint64_t miptbp2)
    {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        const std::shared_ptr<const bozo::render::Texture> base = fromTex0(tex0);
        if (!base || !levels)
            return base;
        // Each level as a texture of its own (TEX0 with the level's TBP, TBW and halved size), so each is decoded and kept
        // as level 0 textures are; the picture with its levels is made again when one of them is.
        std::shared_ptr<const bozo::render::Texture> level[7];
        uint64_t key = bozo::hash::xxh64(&base->version, sizeof base->version, base->key);
        uint32_t n = 0;
        const uint32_t tw = static_cast<uint32_t>(tex0 >> 26 & 0xfu), th = static_cast<uint32_t>(tex0 >> 30 & 0xfu);
        for (uint32_t i = 1; i <= std::min(levels, 6u); ++i)
        {
            const uint64_t at = (i <= 3 ? miptbp1 : miptbp2) >> (20 * ((i - 1) % 3));
            const uint64_t levelTex0 = (tex0 & ~(0xfffffull | 0xffull << 26)) | (at & 0xfffffull) |
                                       static_cast<uint64_t>(tw > i ? tw - i : 0u) << 26 |
                                       static_cast<uint64_t>(th > i ? th - i : 0u) << 30;
            level[i] = fromTex0(levelTex0 & 0x1fffffffffffffffull); // (no CLUT load)
            if (!level[i] || level[i]->width != std::max(1u, base->width >> i) ||
                level[i]->height != std::max(1u, base->height >> i))
                break;
            key = bozo::hash::xxh64(&level[i]->version, sizeof level[i]->version, key ^ level[i]->key);
            n = i;
        }
        if (!n)
            return base;
        // The latest picture of each texture with its levels (by TEX0 and the levels' places), as the level 0 cache keeps.
        struct WithLevels
        {
            uint64_t key = 0;
            std::shared_ptr<bozo::render::Texture> texture;
        };
        static std::unordered_map<uint64_t, WithLevels> withLevels;
        const uint64_t place[4] = {tex0 & 0x1fffffffffffffffull, miptbp1, miptbp2, levels};
        const uint64_t slotKey = bozo::hash::xxh64(place, sizeof place, 0x6d6970ull);
        if (const auto known = withLevels.find(slotKey); known != withLevels.end() && known->second.key == key)
            return known->second.texture;
        auto t = std::make_shared<bozo::render::Texture>(*base);
        t->levels.clear();
        for (uint32_t i = 1; i <= n; ++i)
            t->levels.push_back(level[i]->rgba);
        t->key = key ^ 0x6d69704c76ull;
        static uint64_t version = 0;
        t->version = ++version | 1ull << 62; // (apart from the level 0 textures' versions)
        if (withLevels.size() >= 2048)
            withLevels.clear();
        withLevels[slotKey] = WithLevels{key, t};
        return t;
    }

    namespace
    {
    std::shared_ptr<const bozo::render::Texture> decode(uint64_t tex0)
    {
        const uint32_t tbp = static_cast<uint32_t>(tex0 & 0x3fffu);
        const uint32_t tbw = static_cast<uint32_t>(tex0 >> 14 & 0x3fu);
        const uint32_t psm = static_cast<uint32_t>(tex0 >> 20 & 0x3fu);
        const uint32_t tw = 1u << (tex0 >> 26 & 0xfu), th = 1u << (tex0 >> 30 & 0xfu);
        const uint32_t cbp = static_cast<uint32_t>(tex0 >> 37 & 0x3fffu);
        const uint32_t cpsm = clutFormat(tex0);
        const uint32_t csa = static_cast<uint32_t>(tex0 >> 56 & 0x1fu);
        const bool indexed = isIndexed(psm);
        const uint64_t texels = texelGeneration(tbp, tbw, psm, tw, th);
        if (!texels)
        {
            if (trace())
                std::printf("[cod5:tex] nothing written for TEX0 %016llx (block %#x)\n", (unsigned long long)tex0, tbp);
            return nullptr; // (a frame buffer read back, or texels sent another way: not drawn)
        }
        uint32_t pal[256] = {};
        uint64_t newest = texels, palKey = 0;
        if (indexed)
            palette(bitsPerPixel(psm) == 8, (tex0 >> 55 & 1u) != 0, cpsm, cbp, csa, pal, newest, palKey);
        const uint64_t key = (tex0 & 0x1fffffffffffffffull) ^ palKey * 0x9e3779b97f4a7c15ull; // without CLD, with the CLUT
        Cached &cached = g_cache[key];
        if (cached.texture && cached.generation == newest && cached.texa == g_texa)
            return cached.texture;
        // The same picture decoded before: the characters share one texture slot (block 0x24c0), each model's texels
        // uploaded over the last one's, so the slot's bytes come back several times a frame. Known by the hash of the
        // GS blocks it reads, its palette's colours, its shape and TEXA.
        uint64_t content = 0;
        {
            uint32_t bw = 0, bh = 0;
            switch (psm)
            {
            case 0x00: case 0x01: case 0x30: case 0x31: case 0x1b: case 0x24: case 0x2c: bw = 8; bh = 8; break;
            case 0x02: case 0x0a: case 0x32: case 0x3a: bw = 16; bh = 8; break;
            case 0x13: bw = 16; bh = 16; break;
            default: bw = 32; bh = 16; break; // T4
            }
            const uint32_t buffer = std::max(tbw, 1u);
            content = bozo::hash::xxh64(&tex0, 8, g_texa * 0x9e3779b97f4a7c15ull) ^ (static_cast<uint64_t>(psm) << 56);
            // A big texture (256 KB or more read) by the hashes of the pages its blocks are in; a small one by its blocks.
            const bool byPages = static_cast<uint64_t>(tw) * th * bitsPerPixel(psm) / 8u >= (256u << 10);
            std::array<uint64_t, 8> pages{}; // (byPages) the pages read, a bit each
            for (uint32_t by = 0; by < th; by += bh)
                for (uint32_t bx = 0; bx < tw; bx += bw)
                {
                    uint32_t at;
                    switch (bw * 100 + bh)
                    {
                    case 808: at = addr32(tbp, buffer, bx, by) * 4u; break;
                    case 1608: at = addr16(tbp, buffer, bx, by, psm == 0x0a || psm == 0x3a) * 2u; break;
                    case 1616: at = addr8(tbp, buffer, bx, by); break;
                    default: at = addr4(tbp, buffer, bx, by) / 2u; break;
                    }
                    if (byPages)
                    {
                        const uint32_t page = (at >> 13) & 511u;
                        pages[page >> 6] |= 1ull << (page & 63u);
                    }
                    else
                        content = bozo::hash::xxh64(memBytes() + (at & 0x3fff00u), 256, content);
                }
            if (byPages)
            {
                content = bozo::hash::xxh64(pages.data(), sizeof pages, content ^ 0x7061676573ull);
                uint64_t hashes[64];
                size_t n = 0;
                for (uint32_t w = 0; w < 8; ++w)
                    for (uint64_t bits = pages[w]; bits; bits &= bits - 1)
                    {
                        hashes[n++] = pageHash(w * 64 + static_cast<uint32_t>(std::countr_zero(bits)));
                        if (n == 64)
                            content = bozo::hash::xxh64(hashes, sizeof hashes, content), n = 0;
                    }
                if (n)
                    content = bozo::hash::xxh64(hashes, n * sizeof(uint64_t), content);
            }
            if (indexed)
                content = bozo::hash::xxh64(pal, (bitsPerPixel(psm) == 8 ? 256u : 16u) * 4u, content);
            const auto known = g_byContent.find(content);
            if (known != g_byContent.end())
            {
                cached.texture = known->second;
                cached.generation = newest;
                cached.texa = g_texa;
                return cached.texture;
            }
        }
        auto t = std::make_shared<bozo::render::Texture>();
        t->width = tw;
        t->height = th;
        t->rgba.resize(static_cast<size_t>(tw) * th);
        t->key = key ^ 0x626f665465780000ull;
        t->asset = true;
        const uint32_t bw = std::max(tbw, 1u);
        uint32_t *out = t->rgba.data();
        auto each = [&](auto texel) {
            for (uint32_t y = 0; y < th; ++y)
                for (uint32_t x = 0; x < tw; ++x)
                    *out++ = texel(x, y);
        };
        switch (psm)
        {
        case 0x00: case 0x30: each([&](uint32_t x, uint32_t y) { return g_mem[addr32(tbp, bw, x, y)]; }); break;
        case 0x01: case 0x31: each([&](uint32_t x, uint32_t y) { return colour24(g_mem[addr32(tbp, bw, x, y)]); }); break;
        case 0x02: case 0x32: each([&](uint32_t x, uint32_t y) { return colour16(mem16()[addr16(tbp, bw, x, y, false)]); }); break;
        case 0x0a: case 0x3a: each([&](uint32_t x, uint32_t y) { return colour16(mem16()[addr16(tbp, bw, x, y, true)]); }); break;
        case 0x13: each([&](uint32_t x, uint32_t y) { return pal[memBytes()[addr8(tbp, bw, x, y)]]; }); break;
        case 0x14:
            each([&](uint32_t x, uint32_t y) {
                const uint32_t a = addr4(tbp, bw, x, y);
                return pal[(memBytes()[a >> 1] >> ((a & 1) * 4)) & 15u];
            });
            break;
        default: each([&](uint32_t x, uint32_t y) { return pal[readPixel(psm, tbp, bw, x, y) & 0xffu]; }); break;
        }
        static uint64_t version = 0;
        t->version = ++version;
        cached.texture = t;
        if (g_byContent.size() >= 2048)
            g_byContent.clear();
        g_byContent[content] = t;
        cached.generation = newest;
        cached.texa = g_texa;
        if (trace())
            std::printf("[cod5:tex] decoded TEX0 %016llx: %ux%u psm %#x tbw %u from block %#x\n", (unsigned long long)tex0, tw,
                        th, psm, tbw, tbp);
        // COD5_TEX_DUMP=<folder>: every decoded texture as a PAM image (RGBA, alpha doubled to 0..255), named by its key.
        if (const char *dir = std::getenv("COD5_TEX_DUMP"))
        {
            char name[512];
            std::snprintf(name, sizeof name, "%s/%016llx_tex0_%016llx_texclut_%llx.pam", dir, (unsigned long long)key,
                          (unsigned long long)tex0, (unsigned long long)g_texclut);
            if (FILE *f = std::fopen(name, "wb"))
            {
                std::fprintf(f, "P7\nWIDTH %u\nHEIGHT %u\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", tw, th);
                for (uint32_t c : t->rgba)
                {
                    const uint32_t a = std::min<uint32_t>(255u, (c >> 24) * 2u);
                    const uint32_t o = (c & 0xffffffu) | a << 24;
                    std::fwrite(&o, 4, 1, f);
                }
                std::fclose(f);
            }
        }
        return t;
    }
    } // namespace

    void setTexa(uint64_t texa)
    {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        g_texa = texa;
    }

    void setTexclut(uint64_t texclut)
    {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        g_texclut = texclut;
    }

    std::shared_ptr<const bozo::render::Texture> paletteRow(uint64_t tex0)
    {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        const uint32_t psm = static_cast<uint32_t>(tex0 >> 20 & 0x3fu);
        if (!isIndexed(psm) || bitsPerPixel(psm) != 8)
            return nullptr;
        uint32_t pal[256] = {};
        uint64_t generation = 0, key = 0;
        palette(true, (tex0 >> 55 & 1u) != 0, clutFormat(tex0), static_cast<uint32_t>(tex0 >> 37 & 0x3fffu),
                static_cast<uint32_t>(tex0 >> 56 & 0x1fu), pal, generation, key);
        static std::shared_ptr<bozo::render::Texture> last;
        if (last && std::equal(pal, pal + 256, last->rgba.begin()))
            return last;
        auto t = std::make_shared<bozo::render::Texture>();
        t->width = 256;
        t->height = 1;
        t->rgba.assign(pal, pal + 256);
        t->key = bozo::hash::xxh64(pal, sizeof pal, 0x70616c526f77ull) ^ 0x7061000000000000ull;
        t->asset = true;
        static uint64_t version = 0;
        t->version = ++version;
        last = t;
        return t;
    }

    bool loadClut(uint64_t tex0)
    {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        const uint32_t psm = static_cast<uint32_t>(tex0 >> 20 & 0x3fu);
        if (!isIndexed(psm))
            return false;
        const bool eight = bitsPerPixel(psm) == 8;
        const uint32_t cbp = static_cast<uint32_t>(tex0 >> 37 & 0x3fffu);
        const uint32_t cpsm = clutFormat(tex0);
        const bool csm2 = (tex0 >> 55 & 1u) != 0;
        const uint32_t csa = static_cast<uint32_t>(tex0 >> 56 & 0x1fu);
        switch (tex0 >> 61)
        {
        case 1: break;
        case 2: g_cbp0 = cbp; break;
        case 3: g_cbp1 = cbp; break;
        case 4: if (cbp == g_cbp0) return false; g_cbp0 = cbp; break;
        case 5: if (cbp == g_cbp1) return false; g_cbp1 = cbp; break;
        default: return false; // 0: the buffer as it is
        }
        const uint32_t n = eight ? 256u : 16u, base = eight ? 0u : csa * 16u;
        for (uint32_t k = 0; k < n; ++k)
        {
            ClutSlot slot;
            slot.cbp = cbp;
            slot.cpsm = cpsm;
            slot.valid = true;
            if (!csm2) // CSM1: the rectangle row by row (16 x 16, or 8 x 2)
            {
                slot.x = eight ? k % 16u : k % 8u;
                slot.y = eight ? k / 16u : k / 8u;
            }
            else // CSM2: a line of TEXCLUT's buffer (CBW, COU x 16, COV), into the grid in a straight line
            {
                slot.bw = std::max<uint32_t>(1u, static_cast<uint32_t>(g_texclut & 0x3fu));
                slot.x = static_cast<uint32_t>(g_texclut >> 6 & 0x3fu) * 16u + k;
                slot.y = static_cast<uint32_t>(g_texclut >> 12 & 0x3ffu);
            }
            ClutSlot &to = g_clut[eight && !csm2 ? k : gridIndex(base + k, csm2)]; // (8-bit CSM1: the rectangle as the grid)
            if (std::memcmp(&to, &slot, sizeof slot) != 0)
            {
                to = slot;
                ++g_clutVersion;
            }
        }
        return true;
    }

    void dumpMemory(const char *path)
    {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        if (FILE *f = std::fopen(path, "wb"))
        {
            std::fwrite(g_mem.data(), 4, g_mem.size(), f);
            std::fclose(f);
        }
    }

    void upload(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg, const uint8_t *texels, size_t bytes)
    {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        Params p;
        p.dbp = static_cast<uint32_t>(bitbltbuf >> 32) & 0x3fffu;
        p.dbw = static_cast<uint32_t>(bitbltbuf >> 48) & 0x3fu;
        p.psm = static_cast<uint32_t>(bitbltbuf >> 56) & 0x3fu;
        p.x = static_cast<uint32_t>(trxpos >> 32) & 0x7ffu;
        p.y = static_cast<uint32_t>(trxpos >> 48) & 0x7ffu;
        p.w = static_cast<uint32_t>(trxreg) & 0xfffu;
        p.h = static_cast<uint32_t>(trxreg >> 32) & 0xfffu;
        const uint32_t bpp = bitsPerPixel(p.psm);
        if (!bpp || !p.w || !p.h || !bytes)
        {
            if (trace())
                std::printf("[cod5:tex] GIF upload psm %#x %ux%u (%zu bytes) skipped\n", p.psm, p.w, p.h, bytes);
            return;
        }
        writeImage(p, texels, bytes);
    }

    bool download(uint32_t sbp, uint32_t sbw, uint32_t psm, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t *out,
                  size_t bytes)
    {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        const uint32_t bpp = isIndexed(psm) ? 0u : bitsPerPixel(psm), bw = std::max<uint32_t>(1u, sbw);
        if (bpp < 16 || static_cast<uint64_t>(w) * h * (bpp / 8u) > bytes)
            return false;
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i)
            {
                const uint32_t v = readPixel(psm, sbp, bw, x + i, y + j);
                uint8_t *to = out + (static_cast<size_t>(j) * w + i) * (bpp / 8u);
                for (uint32_t k = 0; k < bpp / 8u; ++k)
                    to[k] = static_cast<uint8_t>(v >> (8u * k));
            }
        if (trace())
            std::printf("[cod5:tex] download block %#x bw %u psm %#x at (%u,%u) %ux%u\n", sbp, sbw, psm, x, y, w, h);
        return true;
    }

    bool copyLocal(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg)
    {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        const uint32_t sbp = static_cast<uint32_t>(bitbltbuf) & 0x3fffu, sbw = static_cast<uint32_t>(bitbltbuf >> 16) & 0x3fu,
                       spsm = static_cast<uint32_t>(bitbltbuf >> 24) & 0x3fu;
        const uint32_t dbp = static_cast<uint32_t>(bitbltbuf >> 32) & 0x3fffu, dbw = static_cast<uint32_t>(bitbltbuf >> 48) & 0x3fu,
                       dpsm = static_cast<uint32_t>(bitbltbuf >> 56) & 0x3fu;
        const uint32_t sx = static_cast<uint32_t>(trxpos) & 0x7ffu, sy = static_cast<uint32_t>(trxpos >> 16) & 0x7ffu;
        const uint32_t dx = static_cast<uint32_t>(trxpos >> 32) & 0x7ffu, dy = static_cast<uint32_t>(trxpos >> 48) & 0x7ffu;
        const uint32_t dir = static_cast<uint32_t>(trxpos >> 59) & 3u;
        const uint32_t w = static_cast<uint32_t>(trxreg) & 0xfffu, h = static_cast<uint32_t>(trxreg >> 32) & 0xfffu;
        if (!bitsPerPixel(spsm) || !bitsPerPixel(dpsm) || !w || !h)
            return false;
        // Same format, both rectangles on block boundaries (the game's copies every frame): block by block, 256 bytes
        // each, in the same column order at both ends. Copied after a compare, a page marked only where bytes change.
        {
            uint32_t bw = 0, bh = 0;
            switch (spsm)
            {
            case 0x00: case 0x30: bw = 8; bh = 8; break; // (not CT24: its copy keeps the destination's top bytes)
            case 0x02: case 0x0a: case 0x32: case 0x3a: bw = 16; bh = 8; break;
            case 0x13: bw = 16; bh = 16; break;
            case 0x14: bw = 32; bh = 16; break;
            default: break;
            }
            const bool aligned = bw && spsm == dpsm && sx % bw == 0 && sy % bh == 0 && dx % bw == 0 && dy % bh == 0 &&
                                 w % bw == 0 && h % bh == 0;
            const bool overlap = sbp == dbp; // (a buffer onto itself: left to the ordered path)
            if (aligned && !overlap)
            {
                auto blockByte = [&](uint32_t bp, uint32_t bufw, uint32_t x, uint32_t y) -> uint32_t
                {
                    bufw = std::max(bufw, 1u);
                    switch (spsm)
                    {
                    case 0x00: case 0x30: return (addr32(bp, bufw, x, y) * 4u) & ~255u;
                    case 0x02: case 0x32: return (addr16(bp, bufw, x, y, false) * 2u) & ~255u;
                    case 0x0a: case 0x3a: return (addr16(bp, bufw, x, y, true) * 2u) & ~255u;
                    case 0x13: return addr8(bp, bufw, x, y) & ~255u;
                    default: return (addr4(bp, bufw, x, y) / 2u) & ~255u;
                    }
                };
                uint8_t *mem = memBytes();
                for (uint32_t by = 0; by < h; by += bh)
                    for (uint32_t bx = 0; bx < w; bx += bw)
                    {
                        const uint32_t from = blockByte(sbp, sbw, sx + bx, sy + by), to = blockByte(dbp, dbw, dx + bx, dy + by);
                        if (std::memcmp(mem + to, mem + from, 256) != 0)
                        {
                            std::memcpy(mem + to, mem + from, 256);
                            touch(to / 4u);
                        }
                    }
                ++g_generation;
                return true;
            }
        }
        // Row by row in the transfer's direction (TRXPOS DIR: bit 1 bottom to top, bit 0 right to left), as the GS
        // moves it: a buffer copied onto itself reads each row before it is overwritten.
        for (uint32_t r = 0; r < h; ++r)
        {
            const uint32_t y = (dir & 2u) ? h - 1u - r : r;
            for (uint32_t c = 0; c < w; ++c)
            {
                const uint32_t x = (dir & 1u) ? w - 1u - c : c;
                writePixel(dpsm, dbp, std::max(dbw, 1u), dx + x, dy + y, readPixel(spsm, sbp, std::max(sbw, 1u), sx + x, sy + y));
            }
        }
        ++g_generation;
        return true;
    }

    void state(bozo::state::Archive &a)
    {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        bozo::state::fields(a, g_packets, g_mem, g_pageGeneration, g_generation);
        // The CLUT buffer (where each entry was loaded from: GS memory, kept above), its CBP0 / CBP1, TEXCLUT, TEXA:
        // a texture with CLD 0 reads the buffer as an earlier draw left it.
        bozo::state::pod(a, g_clut);
        bozo::state::fields(a, g_cbp0, g_cbp1, g_texclut, g_texa);
        if (a.loading())
        {
            g_cache.clear(); // decoded from the store it had
            g_pageHashesValid = false;
            g_uploaded.clear();
            g_byContent.clear();
            ++g_changes; // (the recent textures' quick check: none is good now)
            ++g_clutVersion;
        }
    }

    void install(bozo::port::Registry &r)
    {
        (void)r;
    }
} // namespace cod5::tex

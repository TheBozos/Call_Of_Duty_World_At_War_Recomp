// Call of Duty: World at War's drawing, read natively from what the game sends (from Breath_Of_Fire_Dragon_Quarter_Recomp's
// runtime/bofdq_gs.cpp).
//
// Asura's deferred renderer (Asura_PS2_DeferredRendering, 0x257ca8..0x258470) fills eight rotating DMA blocks and starts
// them itself through the DMA controller's registers, not libdma: SendDeferredRenderingBlock (0x257ef0) writes D2_TADR
// and D2_CHCR = 0x105 (a GIF chain) and D1_TADR, D_STAT and D1_CHCR = 0x1c5 (a VIF1 chain, TTE, its completion
// interrupt on). There is no GS, VIF or DMA controller here: those stores are native sites (runtime/cod5_port.cpp) that
// walk the chain in EE memory as the DMA would, follow the VIF codes (DIRECT packets drawn, UNPACK/MPG stepped over) and
// the GIF packets' register writes as the GS would, each primitive a native renderer draw; the VIF1 chain's completion
// is the DMAC interrupt the game's handler waits for. sceGsSyncV publishes the frame. VU1 programs (MSCAL) are not run
// yet: counted (COD5_GS_TRACE=1).
#include "cod5_cheats.h"
#include "cod5_gs.h"
#include "cod5_menu.h"
#ifdef COD5_WITH_WINDOW
#include "bozo/app/profiler.h"
#endif
#include "cod5_port.h"
#include "cod5_vu1.h"
#include "cod5_functions.h"

#include "bozo/ee/dispatcher.h"
#include "bozo/hash.h"
#include "bozo/libs/libraries.h"
#include "bozo/render/renderer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace cod5::gs
{
    namespace
    {
        using bozo::render::Material;
        using bozo::render::Vertex;

        constexpr uint32_t kAsuraEndFrame = 0x259618;

        int trace()
        {
            static const int level = [] { const char *e = std::getenv("COD5_GS_TRACE"); return e ? std::atoi(e) : 0; }();
            return level;
        }

        struct GsVertex
        {
            float x, y, z, s, t, q, u, v, fog;
            uint32_t rgba;
        };

        struct Gs
        {
            uint64_t prim = 0;
            uint64_t tex0[2] = {}, tex1[2] = {}, clamp[2] = {}, alpha[2] = {}, test[2] = {}, zbuf[2] = {}, frame[2] = {};
            uint64_t miptbp1[2] = {}, miptbp2[2] = {}; // the mip levels' TBP / TBW: levels 1-3, 4-6
            uint64_t xyoffset[2] = {static_cast<uint64_t>(1728 * 16) | static_cast<uint64_t>(1824 * 16) << 32,
                                    static_cast<uint64_t>(1728 * 16) | static_cast<uint64_t>(1824 * 16) << 32};
            uint64_t scissor[2] = {0x01bf0000027f0000ull, 0x01bf0000027f0000ull};
            uint64_t fogcol = 0, texa = 0, prmodecont = 1, prmode = 0;
            uint64_t bitbltbuf = 0, trxpos = 0, trxreg = 0;
            std::vector<uint8_t> image;
            bool imaging = false;
            // The batch draws into a render target (an auxiliary image targetW x targetH, its GS pixels mapped over the
            // screen's space), and / or samples one (source: the frame so far or a target), its UVs rescaled from the
            // texture's declared size to the image's.
            bool toTarget = false;
            float targetW = 512, targetH = 448;
            float uvScale[2] = {1, 1};
            // The batch is the glow's palette lookup (glowLookup): the half frame's image, copied to kGlowLuma before it (0: not).
            uint8_t lookupSource = 0;
            // The batch is the colour grade's palette lookup (gradeLookup): one full-frame draw, the frame so far copied
            // to kGlowLuma before it.
            bool grade = false;
            bool depthFade = false; // the depth fade's lookup (openBatch)
            // The batch scales the frame so far (Cd x As / Cd x FIX with a factor above 1): drawn as the frame sampled and
            // modulated (0 when not).
            uint32_t frameScale = 0;
            // The batch draws into the Z buffer as a frame (FBP inside it, a Z format): its colour is the depth written, its
            // rows this many lines down the Z buffer (-1 when not).
            int depthRows = -1;
            // TEST's AFAIL FB_ONLY / RGB_ONLY with a real alpha test: the colour is written for every pixel, the Z only where
            // the test passes. Drawn as two batches: the colour with no Z write, then the Z alone, alpha tested (zPass).
            bool zPass = false;
            Material::AlphaFunc zPassFunc{};
            uint8_t zPassRef = 0;
            uint32_t imageLeft = 0; // an IMAGE packet's qwords still to come (its data may follow in the next transfer)
            uint32_t rgba = 0x80808080u;
            float s = 0, t = 0, q = 1.0f;
            uint32_t uv = 0, fog = 0xff;
            GsVertex queue[3];
            int queued = 0;
            uint64_t batchKey[13] = {};
            bool batchOpen = false, skip = false;
            Material material;
            std::shared_ptr<const bozo::render::Texture> texture;
            std::vector<Vertex> batch;
            float clip[4] = {};
            // Per frame, for the trace.
            uint64_t triangles = 0, batches = 0, missingTextures = 0, uploads = 0, vu1Calls = 0, sends = 0;
        } g_gs;

        using PendingDraw = cod5::gs::Draw;
        std::vector<PendingDraw> g_pending;
        bool g_fromVu1 = false;
        uint32_t g_kickSource = 0xffffffffu; // the VU1 program and entry of the packet being drawn (vu1Packet)
        uint64_t g_kickCall = 0;              // its call's number
        bool g_debugPacket = false; // COD5_GS_CALL
        bool g_bigShow = false; // the frame being built is COD5_DRAW_AT's (set at publish)
        uint64_t g_tagKinds[4] = {};

        // The context the primitive draws with (PRIM.CTXT, or PRMODE's when PRMODECONT says so).
        int context() { return static_cast<int>(((g_gs.prmodecont & 1) ? g_gs.prim : g_gs.prmode) >> 9 & 1); }
        // The primitive's attributes (IIP, TME, FGE, ABE, AA1, FST, CTXT, FIX): PRIM's or PRMODE's.
        uint64_t attributes() { return (g_gs.prmodecont & 1) ? g_gs.prim : g_gs.prmode; }

        bozo::render::Screen screen()
        {
            // Asura's frame is 512 x 448 (SCISSOR_1 0..511, 0..447 around XYOFFSET_1 0x700, 0x720 in 1/16 pixels). The screen
            // is fixed there: the end of frame's passes set XYOFFSET_1 to 0 and draw a 512 x 448 quad, and a screen taken
            // from the current registers put them off it. Each draw is placed by its own context's XYOFFSET (toVertex).
            bozo::render::Screen s;
            s.originX = 1792.0f;
            s.originY = 1824.0f;
            s.width = 512.0f;
            s.height = 448.0f;
            return s;
        }

        constexpr uint8_t kGlowLuma = 7; // the glow's half frame copied for the lookup (a palette source is image 1..7)

        void flush()
        {
            Gs &gs = g_gs;
            if (gs.batchOpen && !gs.batch.empty() && !gs.skip)
            {
                PendingDraw d{{gs.clip[0], gs.clip[1], gs.clip[2], gs.clip[3]}, gs.material, std::move(gs.batch), gs.texture,
                              gs.batchKey[8], gs.batchKey[5], gs.batchKey[6],
                              g_fromVu1 ? g_kickSource : 0xffffffffu, g_fromVu1 ? g_kickCall : 0, gs.batchKey[2]};
                if (gs.zPass)
                {
                    PendingDraw z = d;
                    z.material.alphaTest = true;
                    z.material.alphaFunc = gs.zPassFunc;
                    z.material.alphaRef = gs.zPassRef;
                    z.material.depthWrite = true;
                    z.material.colourMask = 0;
                    z.material.gsBlend = false;
                    z.material.blend = Material::Blend::Opaque;
                    g_pending.push_back(std::move(d));
                    g_pending.push_back(std::move(z));
                }
                else if (gs.grade)
                {
                    // One draw over the whole frame (the target is the frame's size): the frame so far copied to
                    // kGlowLuma, then the lookup reading it at the same pixel.
                    const bozo::render::Screen s = screen();
                    d.vertices.assign(6, d.vertices.front());
                    const float quad[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
                    for (int k = 0; k < 6; ++k)
                    {
                        Vertex &v = d.vertices[k];
                        v.x = s.originX + quad[k][0] * s.width;
                        v.y = s.originY + quad[k][1] * s.height;
                        v.u = quad[k][0];
                        v.v = quad[k][1];
                        v.q = 1.0f;
                        v.rgba = 0x80808080u;
                    }
                    d.clip[0] = s.originX; d.clip[1] = s.originY; d.clip[2] = s.originX + s.width; d.clip[3] = s.originY + s.height;
                    PendingDraw copy = d;
                    copy.texture = nullptr;
                    Material &cm = copy.material;
                    cm = Material{};
                    cm.textured = true;
                    cm.fromFrame = 1;
                    cm.source = 0;
                    cm.target = kGlowLuma;
                    cm.textureFunction = Material::TextureFunction::Decal;
                    cm.textureAlpha = true;
                    cm.nearest = true;
                    cm.useQ = d.material.useQ;
                    cm.colourMask = 0xf;
                    cm.depthTest = cm.depthWrite = false;
                    cm.targetWidth = d.material.targetWidth; // (the lookup reads it at the same pixel: the same size)
                    cm.targetHeight = d.material.targetHeight;
                    g_pending.push_back(std::move(copy));
                    g_pending.push_back(std::move(d));
                }
                else if (gs.lookupSource)
                {
                    // The glow's palette lookup reads its luma from another image at the same pixel: the half frame
                    // copied to kGlowLuma first, pixel for pixel, then the lookup. On every pixel: PCSX2's per-draw dump
                    // (software renderer, the GS's memory as it is) reads the 8-bit pages back whole, its result smooth.
                    // A pattern of half each page's pixels at index 0 (16 x 4, from a simulation) made the glow vertical
                    // streaks and zigzags, and the bloom over the sky with them (the race to Bastogne).
                    PendingDraw copy = d;
                    copy.texture = nullptr;
                    Material &cm = copy.material;
                    cm.imageProcessing = nullptr;
                    cm.fromFrame = 1;
                    cm.source = gs.lookupSource;
                    cm.target = kGlowLuma;
                    cm.textureFunction = Material::TextureFunction::Decal;
                    cm.textureAlpha = true;
                    cm.nearest = true;
                    cm.gsBlend = false;
                    cm.blend = Material::Blend::Opaque;
                    cm.colourMask = 0xf;
                    g_pending.push_back(std::move(copy));
                    g_pending.push_back(std::move(d));
                }
                else
                    g_pending.push_back(std::move(d));
                ++gs.batches;
            }
            gs.batch.clear();
            gs.batchOpen = false;
        }

        // Render targets: every frame buffer but the display's (FBP 0) is one of the renderer's auxiliary images, by its
        // FBP (1..6, then 9..15; 7 is the glow's luma, 8 the previous frame), sized by its FBW and its context's SCISSOR
        // when first drawn.
        struct Target
        {
            uint8_t image = 0;
            uint16_t width = 0, height = 0;
        };
        std::map<uint32_t, Target> g_targets; // by FBP (the end-of-frame chain's from its base: targetKey)
        // Asura's end-of-frame chain in a level (docs/RECOMP_NOTES.md, "The end of frame's blur and glow"), in the 512 x 448
        // buffer after the display's, its base FBP 0x150 in play, 0x160 in the opening cutscene (0x70 pages from there):
        //   - a distance blur: the frame copied to the base at FBW 8, blurred there at full, half and quarter size, and laid
        //     over the frame's far pixels (depth tested). Plain 32-bit draws: render targets like any other;
        //   - a glow: the frame at half size in base + 0x38 (FBW 4), blurred; its luma through a palette curve, which Asura
        //     gets by drawing the base's pages as 16-bit and 8-bit (PSMCT16 with an 8-pixel shift, PSMT8 per page) and
        //     reading them back as PSMT8H: tricks of the GS's memory layout, which images per FBP do not model. Drawn
        //     instead as the renderer's palette lookup by luminance into base + 0x38 (glowLookup), the same numbers. Then a
        //     blur pyramid (base + 0x1c, + 0x38, + 0x54 at FBW 4, 2, 1) added over the frame: plain 32-bit draws again.
        // The base is the distance blur's FBP; the tricks' draws and reads (base .. base + 0x1b but the blur's) are left out.
        uint32_t g_glowBase = 0x150u;
        // The distance blur's buffer: the chain's base at FBW 8 as PSMCT32.
        bool distanceBlur(uint32_t fbp, uint32_t bw, uint32_t psm) { return (fbp == 0x150u || fbp == 0x160u) && bw == 8u && psm == 0u; }
        // The glow's trick pages: the chain's base and the 0x1b pages after it (its luma's 16- and 8-bit passes).
        bool glowTrick(uint32_t fbp) { return fbp >= g_glowBase && fbp < g_glowBase + 0x1cu; }
        // A buffer of the chain (base .. base + 0x6f).
        bool glowChain(uint32_t fbp) { return fbp >= g_glowBase && fbp < g_glowBase + 0x70u; }
        // A target's key: the chain's buffers from 0x150 whatever its base (one set of images for the cutscene and play).
        // FBP 0xe0 is two buffers: the Z buffer read and written as a 512-wide frame (FBW 8: the horizon haze's alpha) and a
        // 128-wide alpha-only one (FBW 2: a shadow mask), each an image of its own (one image, sized by whichever came
        // first, put the other's draws at the wrong scale).
        uint32_t targetKey(uint32_t fbp, uint32_t bw = 0)
        {
            return glowChain(fbp) ? fbp - g_glowBase + 0x150u : fbp == 0xe0u && bw == 8u ? 0x100e0u : fbp;
        }
        // The colour grade (The Rhine; docs/RECOMP_NOTES.md): FIX passes put the frame's grey in the base's blue channel
        // (FBW 8), then each of its pages is read back as PSMT8 into its own red, green and alpha (FBMSK 0x00ff0000),
        // sprites in the GS's byte layout that read the blue byte: the grey through the CLUT's curve.
        bool gradeLookup(uint64_t tex0, uint64_t frame)
        {
            const uint32_t fbp = static_cast<uint32_t>(frame & 0x1ffu);
            return ((tex0 >> 20) & 0x3fu) == 0x13u && (tex0 & 0x3fffu) == fbp * 32u && glowChain(fbp) && fbp < g_glowBase + 0x38u &&
                   ((frame >> 16) & 0x3fu) == 8u && ((frame >> 24) & 0x3fu) == 0u && (frame >> 32) == 0x00ff0000u;
        }
        // The glow's palette pass: the trick pages read as PSMT8H into base + 0x38 (the half frame, FBW 4).
        bool glowLookup(uint64_t tex0, uint64_t frame)
        {
            return ((tex0 >> 20) & 0x3fu) == 0x1bu && (tex0 & 0x3fffu) == g_glowBase * 32u &&
                   (frame & 0x1ffu) == g_glowBase + 0x38u && ((frame >> 16) & 0x3fu) == 4u && ((frame >> 24) & 0x3fu) == 0u;
        }
        // Asura's two display buffers: it draws a frame into FBP 0, the next into FBP 0x70 (512 x 448 x 32 bits = 0x70
        // pages further) and flips between them. Both are the renderer's frame; a texture at either address is the frame.
        bool displayBuffer(uint32_t fbp) { return fbp == 0u || fbp == 0x70u; }
        Target *targetFor(uint32_t fbp, uint64_t frame, uint64_t scissor)
        {
            const uint32_t key = targetKey(fbp, static_cast<uint32_t>(frame >> 16) & 0x3fu);
            auto found = g_targets.find(key);
            if (found != g_targets.end())
                return &found->second;
            const size_t n = g_targets.size();
            if (n >= 13)
                return nullptr;
            Target t;
            t.image = static_cast<uint8_t>(n < 6 ? n + 1 : n + 3);
            const uint32_t fbw = static_cast<uint32_t>(frame >> 16) & 0x3fu;
            t.width = static_cast<uint16_t>(std::max(64u, fbw * 64u));
            t.height = static_cast<uint16_t>(std::min<uint32_t>(((scissor >> 48) & 0x7ffu) + 1u, 1024u));
            if (trace())
                std::printf("[cod5:gs] render target FBP %#x: image %u, %ux%u\n", fbp, t.image, t.width, t.height);
            return &g_targets.emplace(key, t).first->second;
        }

        // The material from the GS registers of the primitive's context.
        void openBatch()
        {
            Gs &gs = g_gs;
            const int c = context();
            const uint64_t attr = attributes();
            const uint64_t key[13] = {attr & 0x7f8, gs.tex0[c], gs.tex1[c], gs.clamp[c], gs.alpha[c], gs.test[c], gs.zbuf[c],
                                      gs.fogcol, gs.frame[c], gs.scissor[c], gs.xyoffset[c], gs.miptbp1[c], gs.miptbp2[c]};
            if (gs.batchOpen && std::equal(key, key + 13, gs.batchKey))
                return;
            flush();
            std::copy(key, key + 13, gs.batchKey);
            gs.batchOpen = true;
            gs.skip = false;
            gs.zPass = false;
            gs.uvScale[0] = gs.uvScale[1] = 1.0f;
            gs.lookupSource = 0;
            gs.grade = false;
            gs.depthFade = false;
            if (const uint64_t f = gs.frame[c]; distanceBlur(static_cast<uint32_t>(f & 0x1ffu), static_cast<uint32_t>(f >> 16) & 0x3fu,
                                                             static_cast<uint32_t>(f >> 24) & 0x3fu))
                g_glowBase = static_cast<uint32_t>(f & 0x1ffu); // (the end-of-frame chain's base: its first draw)
            Material m;
            const bool tme = (attr >> 4) & 1, fge = (attr >> 5) & 1, abe = (attr >> 6) & 1;
            m.textured = tme;
            gs.texture = nullptr;
            if (tme)
            {
                const uint64_t tex0 = gs.tex0[c];
                m.tex0 = tex0;
                const uint32_t tfx = static_cast<uint32_t>(tex0 >> 35 & 3u);
                m.textureFunction = tfx == 1 ? Material::TextureFunction::Decal
                                    : tfx == 2 ? Material::TextureFunction::Highlight
                                    : tfx == 3 ? Material::TextureFunction::Highlight2
                                               : Material::TextureFunction::Modulate;
                m.textureAlpha = (tex0 >> 34 & 1u) != 0;
                // A texture at a render target's address (or the frame's, block 0) is that image as drawn so far:
                // sampled from the renderer, its UVs rescaled from the texture's declared size to the image's.
                const uint32_t tbp = static_cast<uint32_t>(tex0 & 0x3fffu);
                const float tw = static_cast<float>(1u << ((tex0 >> 26) & 15u)), th = static_cast<float>(1u << ((tex0 >> 30) & 15u));
                gs.uvScale[0] = gs.uvScale[1] = 1.0f;
                bool sampled = false;
                if ((tbp == 0 || tbp == 0x70u * 32u) && ((tex0 >> 20) & 0x3fu) == 0x1bu)
                {
                    // The depth fade's lookup: the display buffer's alpha read as PSMT8H through the CLUT, decal, blended
                    // (Cs - Cd) x As + Cd over the frame. That alpha is the Z buffer's bits 8..15, put there by the 16-bit
                    // pass left out below: the index is the pixel's Z / 256 (0 at the sky). Drawn as the renderer's depth
                    // lookup, 64 entries of Z / 1024 (each the mean of its 4 palette entries). The fog that greys the far
                    // scene and the sky (the race to Bastogne: the sky's own texture is brown and blocky on the console too).
                    gs.texture = cod5::tex::paletteRow(tex0);
                    if (gs.texture)
                    {
                        static std::shared_ptr<const bozo::render::Texture> lastPalette;
                        static std::shared_ptr<const Material::ImageProcessing> lastLookup;
                        if (gs.texture != lastPalette)
                        {
                            auto p = std::make_shared<Material::ImageProcessing>();
                            p->depthLookup = true;
                            p->depthColours = true;
                            p->depthScale = 16777215.0f / 1024.0f;
                            for (unsigned e = 0; e < 64; ++e)
                                for (unsigned k = 0; k < 4; ++k)
                                {
                                    unsigned sum = 0;
                                    for (unsigned i = 0; i < 4; ++i)
                                        sum += (gs.texture->rgba[e * 4u + i] >> (8u * k)) & 0xffu;
                                    p->depthWeights[e * 4u + k] = std::min(1.0f, sum / 4.0f / (k == 3 ? 128.0f : 255.0f));                                }
                            lastPalette = gs.texture;
                            lastLookup = p;
                        }
                        m.imageProcessing = lastLookup;
                        m.textureFunction = Material::TextureFunction::Decal;
                        m.textureAlpha = true;
                        m.nearest = true;
                        gs.depthFade = true;
                    }
                    else
                        gs.skip = true;
                }
                else if (tbp == 0 || tbp == 0x70u * 32u)
                {
                    const bozo::render::Screen sc = screen();
                    m.fromFrame = 1;
                    m.source = 0;
                    gs.uvScale[0] = tw / sc.width;
                    gs.uvScale[1] = th / sc.height;
                    sampled = true;
                }
                else if (gradeLookup(tex0, gs.frame[c]))
                {
                    // The colour grade's palette pass, a page at a time: drawn at the first (the chain's base) over the
                    // whole frame, its index the frame's grey (R, G, B x 0x2b, 0x2a, 0x2b in 128ths: the FIX passes that
                    // build the blue channel it reads), the other pages left out.
                    static const auto lookup = [] {
                        auto p = std::make_shared<Material::ImageProcessing>();
                        p->paletteSource = kGlowLuma;
                        p->paletteWeights = {43, 42, 43};
                        return std::shared_ptr<const Material::ImageProcessing>(p);
                    }();
                    gs.texture = (gs.frame[c] & 0x1ffu) == g_glowBase ? cod5::tex::paletteRow(tex0) : nullptr;
                    if (gs.texture)
                    {
                        m.imageProcessing = lookup;
                        m.textureFunction = Material::TextureFunction::Decal;
                        m.textureAlpha = true;
                        gs.grade = true;
                    }
                    else
                        gs.skip = true;
                }
                else if (glowLookup(tex0, gs.frame[c]))
                {
                    // The glow's palette pass: the half frame's luma (copied to kGlowLuma first, flush) through the CLUT's
                    // 256 entries, R x 0x26 + G x 0x4c + B x 0x0e in 128ths as Asura's 16-bit pass weighs them.
                    static const auto lookup = [] {
                        auto p = std::make_shared<Material::ImageProcessing>();
                        p->paletteSource = kGlowLuma;
                        p->paletteWeights = {38, 76, 14};
                        return std::shared_ptr<const Material::ImageProcessing>(p);
                    }();
                    gs.texture = cod5::tex::paletteRow(tex0);
                    if (const auto found = g_targets.find(targetKey(g_glowBase + 0x38u)); found != g_targets.end() && gs.texture)
                    {
                        m.imageProcessing = lookup;
                        m.textureFunction = Material::TextureFunction::Decal;
                        gs.lookupSource = found->second.image;
                        gs.uvScale[0] = tw / found->second.width; // (the copy's: the half frame pixel for pixel)
                        gs.uvScale[1] = th / found->second.height;
                    }
                    else
                        gs.skip = true;
                }
                else if (glowTrick(tbp / 32u) && ((tex0 >> 20) & 0x3fu) <= 2u &&
                         !((tbp & 31u) == 0 && distanceBlur(tbp / 32u, static_cast<uint32_t>(tex0 >> 14) & 0x3fu, static_cast<uint32_t>(tex0 >> 20) & 0x3fu)))
                    gs.skip = true; // (the glow's trick pages, and reads at offsets inside them: 32/24/16-bit. The
                                    // chain's memory overlaps the 4- and 8-bit textures at block 0x3000 on, read as textures.)
                else if ((tbp & 31u) == 0 && !(glowChain(tbp / 32u) && ((tex0 >> 20) & 0x3fu) > 2u))
                    if (const auto found = g_targets.find(targetKey(tbp / 32u, static_cast<uint32_t>(tex0 >> 14) & 0x3fu)); found != g_targets.end())
                    {
                        m.fromFrame = 1;
                        m.source = found->second.image;
                        gs.uvScale[0] = tw / found->second.width;
                        gs.uvScale[1] = th / found->second.height;
                        sampled = true;
                    }
                if (sampled)
                    // (the GS reads a target's pixels as texels; the end-of-frame chain's blurs and resizes sample between
                    // them, TEX1 MMAG bilinear)
                    m.nearest = !((glowChain(tbp / 32u) || glowChain(static_cast<uint32_t>(gs.frame[c] & 0x1ffu))) &&
                                  ((gs.tex1[c] >> 5) & 1u) != 0);
                else if (gs.lookupSource || gs.grade || gs.depthFade)
                    m.nearest = true;
                else
                {
                    // TEX1's mip levels (MXL, MMIN, the LOD from Q, L and K) with the game's own levels from MIPTBP: the
                    // distance reads its smaller levels (the race to Bastogne: TEX1 MXL 3, LINEAR_MIPMAP_NEAREST, K -4.94 on
                    // the ground, levels 1-3 from the middle distance on).
                    m.mipmap = bozo::render::mipmapOf(gs.tex1[c]);
                    gs.texture = m.mipmap.levels ? cod5::tex::fromTex0(tex0, m.mipmap.levels, gs.miptbp1[c], gs.miptbp2[c])
                                                 : cod5::tex::fromTex0(tex0);
                    if (gs.texture)
                        m.mipmap.levels = static_cast<uint8_t>(std::min<size_t>(m.mipmap.levels, gs.texture->levels.size()));
                    if (!gs.texture)
                    {
                        ++gs.missingTextures;
                        if (g_bigShow)
                            std::printf("[cod5:draw] missing texture TEX0 %016llx\n", (unsigned long long)tex0);
                        gs.skip = true; // not uploaded (texels sent another way): not drawn yet
                    }
                }
                if (!m.fromFrame)
                    m.nearest = ((gs.tex1[c] >> 5) & 1u) == 0;
                const uint32_t wms = gs.clamp[c] & 3u, wmt = (gs.clamp[c] >> 2) & 3u;
                m.clampU = wms == 1;
                m.clampV = wmt == 1;
                m.useQ = ((attr >> 8) & 1) == 0;
            }
            gs.frameScale = 0;
            if (abe)
            {
                const uint64_t a = gs.alpha[c];
                m.gsBlend = true;
                m.blendA = a & 3;
                m.blendB = (a >> 2) & 3;
                m.blendC = (a >> 4) & 3;
                m.blendD = (a >> 6) & 3;
                m.blendFix = static_cast<uint8_t>(a >> 32);
                // Cd x As + Cs (or x FIX) untextured, the factor above 1: Asura's night brightening (alpha 0xb0 = 1.375 over
                // the whole frame) has no GPU blend factor (they stop at 1). Drawn instead as the frame so far, sampled and
                // modulated by the factor (the vertex colour's 0x80 is 1.0, up to 2), opaque; Cs (a few levels) dropped.
                if (!tme && m.blendA == 1 && m.blendB == 2 && m.blendD == 0 && (m.blendC == 0 || m.blendC == 2) &&
                    displayBuffer(static_cast<uint32_t>(gs.frame[c] & 0x1ffu)))
                {
                    gs.frameScale = m.blendC == 2 ? (static_cast<uint32_t>(m.blendFix) | 0x100u) : 0x200u; // (0x200: As)
                    m.gsBlend = false;
                    m.blend = Material::Blend::Opaque;
                    m.textured = true;
                    m.directColour = false;
                    m.textureFunction = Material::TextureFunction::Modulate;
                    m.textureAlpha = false;
                    m.fromFrame = 1;
                    m.source = 0;
                    m.nearest = true;
                }
            }
            else
                m.blend = Material::Blend::Opaque;
            const uint64_t test = gs.test[c];
            if (test & 1u)
            {
                m.alphaTest = true;
                m.alphaFunc = static_cast<Material::AlphaFunc>((test >> 1) & 7u);
                m.alphaRef = static_cast<uint8_t>(test >> 4);
            }
            const bool zte = (test >> 16) & 1u;
            const uint32_t ztst = (test >> 17) & 3u;
            m.depthTest = zte && ztst >= 2;
            m.depthGreater = ztst == 3;
            m.depthWrite = zte && ((gs.zbuf[c] >> 32) & 1u) == 0;
            // AFAIL (TEST bits 12-13): 1 FB_ONLY and 3 RGB_ONLY keep a failing pixel's colour, so the alpha test decides only
            // its depth. Asura draws its 2D with ATST NEVER + FB_ONLY (colour always, no Z): the test is dropped for the
            // colour (BoFDQ's reader adds a depth-only pass for the Z of passing pixels; not needed for the 2D yet).
            const uint32_t afail = static_cast<uint32_t>(test >> 12) & 3u;
            gs.zPass = false;
            if (m.alphaTest && (afail == 1 || afail == 3))
            {
                // Any other test: the Z of the passing pixels in a second, depth-only batch (foliage and ivy: GEQUAL 0x7c,
                // alpha blended; their clear texels writing Z hid what was drawn behind them later).
                if (m.alphaFunc != static_cast<Material::AlphaFunc>(0) && m.alphaFunc != static_cast<Material::AlphaFunc>(1) &&
                    m.depthWrite)
                {
                    gs.zPass = true;
                    gs.zPassFunc = m.alphaFunc;
                    gs.zPassRef = m.alphaRef;
                    m.depthWrite = false;
                }
                // ATST NEVER: every pixel fails, so none writes Z (the sky backdrop Asura draws first, opaque with a near Z,
                // otherwise hid the scene behind it).
                if (m.alphaFunc == static_cast<Material::AlphaFunc>(0))
                    m.depthWrite = false;
                m.alphaTest = false;
            }
            const uint32_t fbmsk = static_cast<uint32_t>(gs.frame[c] >> 32);
            m.colourMask = 0;
            for (int k = 0; k < 4; ++k)
                if (((fbmsk >> (8 * k)) & 0xffu) != 0xffu)
                    m.colourMask |= 1u << k;
            if (gs.depthFade)
                m.colourMask &= 7u; // (AFAIL RGB_ONLY under ATST NEVER: the frame's alpha kept)
            if (m.colourMask == 0 && !m.depthWrite)
                gs.skip = true;
            // Asura draws its frame into FBP 0 or 0x70 (512 wide; Flip shows it). Its other buffers in a level (three 128-wide
            // alpha-only ones at FBP 0xe0, 0xe8, 0xf0: shadow / stencil textures; others) are
            // render targets: drawn into the renderer's auxiliary images, sampled where a texture reads their address.
            gs.toTarget = false;
            // Asura's depth fade (level 2's explosions): the Z buffer read as PSMZ16 and drawn into the display buffer as
            // PSMCT16 (FBMSK 0x3fff, 8-pixel sprite columns) puts depth bytes in the frame's alpha, which a PSMT8H read of
            // the frame then looks up in a CLUT. A trick of the GS's memory layout: the 16-bit draws left out (drawn as
            // colour, their black in G and B made red stripes 8 pixels wide over the whole frame), and the lookup with them.
            if (displayBuffer(static_cast<uint32_t>(gs.frame[c] & 0x1ffu)) && ((gs.frame[c] >> 24) & 0x3fu) != 0u)
                gs.skip = true;
            // Asura clears the lower half of the Z buffer before the first-person weapon (and again at the next frame's
            // start) by drawing into FBP 0x118 as PSMZ24: the Z buffer (ZBP 0xe0) 0x38 pages = 224 lines down. Drawn as
            // depth: the colour is the Z written, no colour. Drawn into an image of its own instead, the weapon's Z stayed,
            // and the next frame's scene failed the depth test where the rifle had been (level 2's boat: the sky showed
            // through in the rifle's shape).
            gs.depthRows = -1;
            {
                const uint32_t fbp = static_cast<uint32_t>(gs.frame[c] & 0x1ffu), fpsm = static_cast<uint32_t>(gs.frame[c] >> 24) & 0x3fu;
                const uint32_t zbp = static_cast<uint32_t>(gs.zbuf[c] & 0x1ffu), fbw = static_cast<uint32_t>(gs.frame[c] >> 16) & 0x3fu;
                if ((fpsm == 0x30u || fpsm == 0x31u) && fbw != 0 && fbp > zbp && (fbp - zbp) % fbw == 0 && (fbp - zbp) / fbw < 14u)
                {
                    gs.depthRows = static_cast<int>((fbp - zbp) / fbw * 32u);
                    m.colourMask = 0;
                    m.depthWrite = true;
                    m.depthTest = false;
                    m.gsBlend = false;
                    m.blend = Material::Blend::Opaque;
                    m.alphaTest = false;
                    gs.zPass = false;
                }
            }
            if (const uint32_t fbp = static_cast<uint32_t>(gs.frame[c] & 0x1ffu); gs.depthRows < 0 && !displayBuffer(fbp))
            {
                if (glowTrick(fbp) && !distanceBlur(fbp, static_cast<uint32_t>(gs.frame[c] >> 16) & 0x3fu,
                                                    static_cast<uint32_t>(gs.frame[c] >> 24) & 0x3fu))
                    gs.skip = true;
                else if (Target *t = targetFor(fbp, gs.frame[c], gs.scissor[c]))
                {
                    gs.toTarget = true;
                    gs.targetW = t->width;
                    gs.targetH = t->height;
                    m.target = t->image;
                    m.targetWidth = t->width;
                    m.targetHeight = t->height;
                    // An opaque draw writes its own alpha (As) into a target, as the GS does: the renderer's default of
                    // 1.0 turned the end of frame's alpha clear (FBP 0xe0, FBMSK 0x00ffffff, alpha 0) into "far" over the
                    // whole frame, and the horizon haze that reads it whitened every pixel (level 5).
                    m.frameAlpha = true;
                    // Drawn into the Z buffer itself as a frame (FBP = ZBP: the horizon haze's alpha, the Z word's top
                    // byte): its depth test is against the scene's Z, as the GS's is. The haze's band (z 16, GEQUAL) then
                    // marks only the far pixels; tested against the image's own depth it marked every pixel of the top
                    // 224 lines, and near things there were hazed down to a hard line across the middle (Ettelbruck).
                    if (fbp == static_cast<uint32_t>(gs.zbuf[c] & 0x1ffu) && ((gs.frame[c] >> 16) & 0x3fu) == 8u)
                    {
                        m.frameDepth = true;
                        m.targetWidth = m.targetHeight = 0; // the frame's size, as a target sharing its depth must be
                    }
                }
                else
                    gs.skip = true;
            }
            m.directColour = !tme && !gs.frameScale;            if (fge)
            {
                m.fog = true;
                m.fogColour = static_cast<uint32_t>(gs.fogcol & 0xffffffu);
            }
            // SCISSOR on the frame, in primitive coordinates.
            const uint64_t sc = gs.scissor[c];
            // (In the screen's space as the vertices are: each context's pixels from the screen's origin, a target's
            // scaled over it.)
            const bozo::render::Screen ss = screen();
            const float kx = gs.toTarget ? ss.width / gs.targetW : 1.0f, ky = gs.toTarget ? ss.height / gs.targetH : 1.0f;
            gs.clip[0] = ss.originX + kx * static_cast<float>(sc & 0x7ff);
            gs.clip[2] = ss.originX + kx * (static_cast<float>((sc >> 16) & 0x7ff) + 1.0f);
            gs.clip[1] = ss.originY + ky * static_cast<float>((sc >> 32) & 0x7ff);
            gs.clip[3] = ss.originY + ky * (static_cast<float>((sc >> 48) & 0x7ff) + 1.0f);
            gs.material = m;
        }

        Vertex toVertex(const GsVertex &g)
        {
            Gs &gs = g_gs;
            const int c = context();
            const bozo::render::Screen s = screen();
            Vertex v;
            // Each context's own XYOFFSET, put in the frame's (XYOFFSET_1's) primitive coordinates.
            v.x = g.x - static_cast<float>(gs.xyoffset[c] & 0xffff) / 16.0f;
            v.y = g.y - static_cast<float>((gs.xyoffset[c] >> 32) & 0xffff) / 16.0f;
            if (gs.toTarget) // a target's pixels over the screen's space (the renderer maps it onto the image)
            {
                v.x *= s.width / gs.targetW;
                v.y *= s.height / gs.targetH;
            }
            v.x += s.originX;
            v.y += s.originY;
            v.z = g.z;
            if (gs.depthRows >= 0) // drawn into the Z buffer as a frame: its rows further down, its colour the Z
            {
                v.y += static_cast<float>(gs.depthRows);
                v.z = static_cast<float>(g.rgba & 0xffffffu);
            }
            v.rgba = g.rgba;
            v.fog = g.fog / 255.0f;
            if ((attributes() >> 8) & 1) // FST: UV in texels
            {
                const float tw = static_cast<float>(1u << ((gs.tex0[c] >> 26) & 15u));
                const float th = static_cast<float>(1u << ((gs.tex0[c] >> 30) & 15u));
                v.u = g.u / tw;
                v.v = g.v / th;
                v.q = 1.0f;
            }
            else
            {
                const float q = g.q != 0.0f ? g.q : 1.0f;
                v.u = g.s / q;
                v.v = g.t / q;
                v.q = q;
            }
            v.u *= gs.uvScale[0];
            v.v *= gs.uvScale[1];
            if (gs.frameScale) // the frame so far at this point, modulated by the blend's factor
            {
                v.u = (v.x - s.originX) / s.width;
                v.v = (v.y - s.originY) / s.height;
                v.q = 1.0f;
                const uint32_t k = gs.frameScale == 0x200u ? (g.rgba >> 24) : (gs.frameScale & 0xffu);
                const uint32_t c8 = std::min<uint32_t>(k, 0xffu);
                v.rgba = c8 | c8 << 8 | c8 << 16 | 0x80u << 24;
            }
            return v;
        }

        // COD5_BIG_TRIANGLES=1: per frame, the triangles wider or taller than the screen by the source that made them
        // (a VU1 program and entry, or 0xffffffff for the DMA chains), printed at COD5_DRAW_AT.
        bool g_seqFrame = false; // the frame being built is COD5_VIF_SEQ's
        std::map<uint32_t, std::pair<uint64_t, uint64_t>> g_bigBySource; // source -> (big, all)
        void triangle(const GsVertex &a, const GsVertex &b, const GsVertex &c)
        {
            static const bool big = std::getenv("COD5_BIG_TRIANGLES") != nullptr;
            if (big)
            {
                const float w = std::max({a.x, b.x, c.x}) - std::min({a.x, b.x, c.x});
                const float h = std::max({a.y, b.y, c.y}) - std::min({a.y, b.y, c.y});
                auto &e = g_bigBySource[g_fromVu1 ? g_kickSource : 0xffffffffu];
                ++e.second;
                if (w > 512.0f || h > 448.0f)
                {
                    ++e.first;
                    static int shown = 0;
                    if (shown < 24 && g_bigShow)
                    {
                        ++shown;
                        std::printf("[cod5:big] prim %03llx:", (unsigned long long)g_gs.prim);
                        for (const GsVertex *g : {&a, &b, &c})
                            std::printf(" (%.1f %.1f z %.0f q %.4f s %.3f t %.3f rgba %08x)", g->x, g->y, g->z, g->q, g->s, g->t, g->rgba);
                        std::printf("\n");
                    }
                }
            }
            openBatch();
            if (g_debugPacket)
                std::printf("[cod5:gscall] triangle (%.1f %.1f) (%.1f %.1f) (%.1f %.1f) skip %d tex0 %016llx frame %016llx%s", a.x, a.y,
                            b.x, b.y, c.x, c.y, g_gs.skip, (unsigned long long)g_gs.tex0[context()],
                            (unsigned long long)g_gs.frame[context()], "\n");
            for (const GsVertex *g : {&a, &b, &c})
                g_gs.batch.push_back(toVertex(*g));
            ++g_gs.triangles;
        }

        // A line, one pixel wide: a quad from a to b, its major axis covering both end pixels, its other a pixel. Asura's
        // end-of-frame blur pyramid clears each level's border with black line strips before the next reads it bilinear and
        // clamped: left out, the bright sky at the edges spread through every level (the race to Bastogne's glow bright at
        // the top and grey over the dark scene, the frame too bright).
        void line(const GsVertex &a, const GsVertex &b)
        {
            const bool xMajor = std::fabs(b.x - a.x) >= std::fabs(b.y - a.y);
            GsVertex p = a, q = b;
            if ((xMajor ? q.x < p.x : q.y < p.y))
                std::swap(p, q);
            (xMajor ? q.x : q.y) += 1.0f;
            GsVertex p2 = p, q2 = q;
            (xMajor ? p2.y : p2.x) += 1.0f;
            (xMajor ? q2.y : q2.x) += 1.0f;
            triangle(p, q, p2);
            triangle(q, q2, p2);
        }

        // A vertex kick (XYZ2 / XYZF2; adc: XYZ3 / XYZF3, queued with no draw): the primitive assembled as the GS does.
        void kickVertex(uint32_t x, uint32_t y, uint32_t z, uint32_t fog, bool adc)
        {
            Gs &gs = g_gs;
            if (g_debugPacket)
                std::printf("[cod5:gscall] vertex %.1f %.1f z %u adc %d prim %llx queued %u%s", x / 16.0, y / 16.0, z, adc,
                            (unsigned long long)gs.prim, gs.queued, "\n");
            // XYZ2's Z is 32 bits: past the Z buffer's format (Z24: 0xffffff, Z16: 0xffff) the GS clamps it to the format's
            // largest, the nearest Z, as PCSX2 does (its zclamp). The race to Bastogne's nearest smoke quads come with Z over
            // 24 bits (a few a frame); kept in 24 bits they would land at any depth.
            if (const uint32_t zpsm = static_cast<uint32_t>(gs.zbuf[context()] >> 24) & 0xfu; zpsm != 0u)
                z = std::min(z, zpsm == 1u ? 0xffffffu : 0xffffu);
            const GsVertex v{static_cast<float>(x) / 16.0f, static_cast<float>(y) / 16.0f, static_cast<float>(z), gs.s, gs.t, gs.q,
                             static_cast<float>(gs.uv & 0x3fff) / 16.0f, static_cast<float>((gs.uv >> 16) & 0x3fff) / 16.0f,
                             static_cast<float>(fog), gs.rgba};
            const bool flat = ((attributes() >> 3) & 1) == 0; // IIP 0: the last vertex's colour for the whole primitive
            switch (gs.prim & 7u)
            {
            case 3: // triangles
                gs.queue[gs.queued++] = v;
                if (gs.queued == 3)
                {
                    if (!adc)
                    {
                        GsVertex a = gs.queue[0], b = gs.queue[1];
                        if (flat)
                            a.rgba = b.rgba = v.rgba;
                        triangle(a, b, gs.queue[2]);
                    }
                    gs.queued = 0;
                }
                break;
            case 4: // strip
                if (gs.queued == 3)
                {
                    gs.queue[0] = gs.queue[1];
                    gs.queue[1] = gs.queue[2];
                    gs.queued = 2;
                }
                gs.queue[gs.queued++] = v;
                if (gs.queued == 3 && !adc)
                {
                    GsVertex a = gs.queue[0], b = gs.queue[1];
                    if (flat)
                        a.rgba = b.rgba = v.rgba;
                    triangle(a, b, gs.queue[2]);
                }
                break;
            case 5: // fan
                if (gs.queued == 3)
                {
                    gs.queue[1] = gs.queue[2];
                    gs.queued = 2;
                }
                gs.queue[gs.queued++] = v;
                if (gs.queued == 3 && !adc)
                {
                    GsVertex a = gs.queue[0], b = gs.queue[1];
                    if (flat)
                        a.rgba = b.rgba = v.rgba;
                    triangle(a, b, gs.queue[2]);
                }
                break;
            case 6: // sprite: two corners
                gs.queue[gs.queued++] = v;
                if (gs.queued == 2)
                {
                    if (!adc)
                    {
                        GsVertex a = gs.queue[0], b = gs.queue[1];
                        // The GS samples a sprite's pixel at its corner (u = U0 + x du), the GPU at its centre (x + 0.5): in
                        // the end of frame's image passes, a target read bilinear (each a 2:1 resize, du 2), the GPU read
                        // a texel further on, past each level's last row and column into the fill around it (alpha 0x80):
                        // the horizon haze's small levels came out near full and hazed the whole frame (Ettelbruck's near
                        // trees). The UVs moved back half a pixel's step, as the GS reads them.
                        if (gs.material.fromFrame && gs.material.source && !gs.material.nearest && ((attributes() >> 8) & 1) &&
                            b.x != a.x && b.y != a.y)
                        {
                            const float du = (b.u - a.u) / (b.x - a.x), dv = (b.v - a.v) / (b.y - a.y);
                            a.u -= 0.5f * du; b.u -= 0.5f * du;
                            a.v -= 0.5f * dv; b.v -= 0.5f * dv;
                        }
                        GsVertex tl = a, tr = a, bl = a, br = b;
                        tr.x = b.x; tr.s = b.s; tr.u = b.u;
                        bl.y = b.y; bl.t = b.t; bl.v = b.v;
                        tl.rgba = tr.rgba = bl.rgba = b.rgba;
                        tl.z = tr.z = bl.z = b.z;
                        tl.q = tr.q = bl.q = br.q = b.q;
                        triangle(tl, tr, bl);
                        triangle(tr, br, bl);
                    }
                    gs.queued = 0;
                }
                break;
            case 1: // line
            case 2: // line strip
                if ((gs.prim & 7u) == 2 && gs.queued == 2)
                {
                    gs.queue[0] = gs.queue[1];
                    gs.queued = 1;
                }
                gs.queue[gs.queued++] = v;
                if (gs.queued == 2)
                {
                    if (!adc)
                    {
                        GsVertex a = gs.queue[0];
                        if (flat)
                            a.rgba = v.rgba;
                        line(a, v);
                    }
                    if ((gs.prim & 7u) == 1)
                        gs.queued = 0;
                }
                break;
            default: // points: not drawn yet
                gs.queued = 0;
                break;
            }
        }

        void setPrim(uint64_t value)
        {
            g_gs.prim = value & 0x7ff;
            g_gs.queued = 0;
        }

        // TEX1's MTBA: a TEX0 write sets mip levels 1-3's bases itself, each level right after the one before (its
        // width x height texels at the format's bits per texel) and half its buffer width, as the GS does.
        void autoMipBases(int c)
        {
            Gs &gs = g_gs;
            if (!((gs.tex1[c] >> 9) & 1u))
                return;
            const uint64_t tex0 = gs.tex0[c];
            const uint32_t psm = static_cast<uint32_t>(tex0 >> 20) & 0x3fu;
            const uint32_t bpp = psm == 0x13 ? 8u : psm == 0x14 ? 4u : (psm & 0xfu) == 0x2 || (psm & 0xfu) == 0xa ? 16u : 32u;
            uint32_t bp = static_cast<uint32_t>(tex0) & 0x3fffu, bw = static_cast<uint32_t>(tex0 >> 14) & 0x3fu;
            uint32_t w = 1u << ((tex0 >> 26) & 0xfu), h = 1u << ((tex0 >> 30) & 0xfu);
            uint64_t mip = 0;
            for (int level = 0; level < 3; ++level)
            {
                bp += w * h * bpp / 8u / 256u;
                bw = std::max(bw / 2u, 1u);
                w = std::max(w / 2u, 1u);
                h = std::max(h / 2u, 1u);
                mip |= static_cast<uint64_t>((bp & 0x3fffu) | bw << 14) << (20 * level);
            }
            gs.miptbp1[c] = mip;
        }

        void writeRegister(uint32_t reg, uint64_t value)
        {
            Gs &gs = g_gs;
            switch (reg)
            {
            case 0x00: setPrim(value); break;
            case 0x01: gs.rgba = static_cast<uint32_t>(value); { const uint32_t q = static_cast<uint32_t>(value >> 32); std::memcpy(&gs.q, &q, 4); } break;
            case 0x02: { const uint32_t s = static_cast<uint32_t>(value), t = static_cast<uint32_t>(value >> 32); std::memcpy(&gs.s, &s, 4); std::memcpy(&gs.t, &t, 4); } break;
            case 0x03: gs.uv = static_cast<uint32_t>(value); break;
            case 0x04: kickVertex(value & 0xffff, (value >> 16) & 0xffff, (value >> 32) & 0xffffff, (value >> 56) & 0xff, false); break;
            case 0x05: kickVertex(value & 0xffff, (value >> 16) & 0xffff, static_cast<uint32_t>(value >> 32), gs.fog, false); break;
            case 0x06:
                if (g_seqFrame && value != gs.tex0[0])
                    std::printf("[cod5:vifseq] TEX0 %016llx\n", (unsigned long long)value);
                gs.tex0[0] = value;
                cod5::tex::loadClut(value);
                autoMipBases(0);
                break;
            case 0x07: gs.tex0[1] = value; cod5::tex::loadClut(value); autoMipBases(1); break;
            case 0x1c: cod5::tex::setTexclut(value); break;
            case 0x08: gs.clamp[0] = value; break;
            case 0x09: gs.clamp[1] = value; break;
            case 0x0a: gs.fog = static_cast<uint32_t>(value >> 56); break;
            case 0x0c: kickVertex(value & 0xffff, (value >> 16) & 0xffff, (value >> 32) & 0xffffff, (value >> 56) & 0xff, true); break;
            case 0x0d: kickVertex(value & 0xffff, (value >> 16) & 0xffff, static_cast<uint32_t>(value >> 32), gs.fog, true); break;
            case 0x14: gs.tex1[0] = value; break;
            case 0x15: gs.tex1[1] = value; break;
            case 0x34: gs.miptbp1[0] = value; break;
            case 0x35: gs.miptbp1[1] = value; break;
            case 0x36: gs.miptbp2[0] = value; break;
            case 0x37: gs.miptbp2[1] = value; break;
            case 0x18: gs.xyoffset[0] = value; break;
            case 0x19: gs.xyoffset[1] = value; break;
            case 0x1a: gs.prmodecont = value; break;
            case 0x1b: gs.prmode = value; break;
            case 0x3b: gs.texa = value; cod5::tex::setTexa(value); break;
            case 0x3d: gs.fogcol = value; break;
            case 0x40: gs.scissor[0] = value; break;
            case 0x41: gs.scissor[1] = value; break;
            case 0x42: gs.alpha[0] = value; break;
            case 0x43: gs.alpha[1] = value; break;
            case 0x47: gs.test[0] = value; break;
            case 0x48: gs.test[1] = value; break;
            case 0x4c: gs.frame[0] = value; break;
            case 0x4d: gs.frame[1] = value; break;
            case 0x4e: gs.zbuf[0] = value; break;
            case 0x4f: gs.zbuf[1] = value; break;
            case 0x50: gs.bitbltbuf = value; break;
            case 0x51: gs.trxpos = value; break;
            case 0x52: gs.trxreg = value; break;
            case 0x53: // TRXDIR: host to local starts an IMAGE transfer; local to local copies between kept images
                gs.image.clear();
                gs.imaging = (value & 3) == 0;
                if ((value & 3) == 2 && !cod5::tex::copyLocal(gs.bitbltbuf, gs.trxpos, gs.trxreg) && trace())
                    std::printf("[cod5:gs] local->local bitbltbuf %016llx trxpos %016llx trxreg %016llx not made\n",
                                (unsigned long long)gs.bitbltbuf, (unsigned long long)gs.trxpos, (unsigned long long)gs.trxreg);
                break;
            default: break; // TEXFLUSH, TEX2, TEXCLUT, MIPTBP, DIMX, DTHE, COLCLAMP, PABE, FBA, SIGNAL, FINISH, LABEL...
            }
        }

        template <typename Get> void imageData(Get get, uint32_t &at, uint32_t count);

        // One GIF stream of `count` qwords (get(i, q): the i-th). Returns the qwords read.
        template <typename Get>
        uint32_t gifStream(Get get, uint32_t count)
        {
            Gs &gs = g_gs;
            uint32_t at = 0;
            if (gs.imageLeft)
                imageData(get, at, count);
            for (int guard = 0; guard < 1 << 20 && at < count; ++guard)
            {
                uint64_t tag[2];
                get(at++, tag);
                const uint32_t nloop = tag[0] & 0x7fff;
                const bool pre = (tag[0] >> 46) & 1;
                const uint32_t flg = (tag[0] >> 58) & 3;
                uint32_t nreg = (tag[0] >> 60) & 15;
                if (!nreg)
                    nreg = 16;
                if (pre && flg != 2) // PRE: PRIM set from the tag, in PACKED and REGLIST (not IMAGE)
                    setPrim((tag[0] >> 47) & 0x7ff);
                // COD5_GS_TRACE=2: the GIF tags' formats by path, counted per frame (printed with the frame line).
                ++g_tagKinds[flg & 3];
                if (flg == 0) // PACKED
                {
                    for (uint32_t l = 0; l < nloop && at < count; ++l)
                        for (uint32_t r = 0; r < nreg && at < count; ++r)
                        {
                            uint64_t q[2];
                            get(at++, q);
                            const uint32_t reg = (tag[1] >> (4 * r)) & 15;
                            const uint32_t w0 = static_cast<uint32_t>(q[0]), w1 = static_cast<uint32_t>(q[0] >> 32);
                            const uint32_t w2 = static_cast<uint32_t>(q[1]), w3 = static_cast<uint32_t>(q[1] >> 32);
                            switch (reg)
                            {
                            case 0x0: setPrim(q[0]); break;
                            case 0x1: gs.rgba = (w0 & 0xff) | (w1 & 0xff) << 8 | (w2 & 0xff) << 16 | (w3 & 0xff) << 24; break;
                            case 0x2: std::memcpy(&gs.s, &w0, 4); std::memcpy(&gs.t, &w1, 4); std::memcpy(&gs.q, &w2, 4); break;
                            case 0x3: gs.uv = (w0 & 0x3fff) | (w1 & 0x3fff) << 16; break;
                            case 0x4: kickVertex(w0 & 0xffff, w1 & 0xffff, (w2 >> 4) & 0xffffff, (w3 >> 4) & 0xff, (w3 >> 15) & 1); break;
                            case 0x5: kickVertex(w0 & 0xffff, w1 & 0xffff, w2, gs.fog, (w3 >> 15) & 1); break;
                            case 0xa: gs.fog = (w3 >> 4) & 0xff; break;
                            case 0xc: kickVertex(w0 & 0xffff, w1 & 0xffff, (w2 >> 4) & 0xffffff, (w3 >> 4) & 0xff, true); break;
                            case 0xd: kickVertex(w0 & 0xffff, w1 & 0xffff, w2, gs.fog, true); break;
                            case 0xe: writeRegister(w2 & 0xff, q[0]); break;
                            case 0xf: break;
                            default: writeRegister(reg, q[0]); break;
                            }
                        }
                }
                else if (flg == 1) // REGLIST
                {
                    const uint32_t words = nloop * nreg;
                    for (uint32_t k = 0; k < words && at < count; k += 2)
                    {
                        uint64_t q[2];
                        get(at++, q);
                        writeRegister((tag[1] >> (4 * (k % nreg))) & 15, q[0]);
                        if (k + 1 < words)
                            writeRegister((tag[1] >> (4 * ((k + 1) % nreg))) & 15, q[1]);
                    }
                }
                else // IMAGE: texels for local memory after TRXDIR, kept as an upload once the rectangle is complete
                {
                    if (trace() >= 3)
                        std::printf("[cod5:gs] IMAGE %u qwords (of %u left), transfer %s, %zu bytes so far, bitbltbuf %016llx trxreg %016llx\n",
                                    nloop, count - at, gs.imaging ? "open" : "closed", gs.image.size(),
                                    (unsigned long long)gs.bitbltbuf, (unsigned long long)gs.trxreg);
                    gs.imageLeft = nloop;
                    imageData(get, at, count);
                }
            }
            return at;
        }

        // An IMAGE packet's data, as far as this transfer has it (the rest continues the next transfer on the path, as the
        // GIF keeps a packet open between transfers: Asura sends the tag in one DIRECT and the texels in the next).
        template <typename Get>
        void imageData(Get get, uint32_t &at, uint32_t count)
        {
            Gs &gs = g_gs;
            {
                {
                    for (; gs.imageLeft && at < count; --gs.imageLeft)
                    {
                        uint64_t q[2];
                        get(at++, q);
                        if (gs.imaging)
                            gs.image.insert(gs.image.end(), reinterpret_cast<const uint8_t *>(q), reinterpret_cast<const uint8_t *>(q) + 16);
                    }
                    if (gs.imaging)
                    {
                        const uint32_t psm = (gs.bitbltbuf >> 56) & 0x3f;
                        const uint32_t bpp = psm == 0 ? 32 : psm == 1 ? 24 : (psm == 2 || psm == 0xa) ? 16 : psm == 0x13 ? 8 : psm == 0x14 ? 4 : 32;
                        const uint64_t need = ((gs.trxreg & 0xfff) * ((gs.trxreg >> 32) & 0xfff) * bpp + 7) / 8;
                        if (gs.image.size() >= need)
                        {
                            cod5::tex::upload(gs.bitbltbuf, gs.trxpos, gs.trxreg, gs.image.data(), gs.image.size());
                            ++gs.uploads;
                            gs.imaging = false;
                            gs.image.clear();
                        }
                    }
                }
            }
        }

        const uint8_t *qwordAt(uint8_t *ram, uint8_t *spr, uint32_t address)
        {
            return (address & 0x80000000u) ? spr + (address & 0x3ff0u) : ram + (address & 0x1fffff0u);
        }

        // The GS side's work on threads of its own, as the console's VU1 and GS run beside the EE: Asura kicks a frame's
        // whole render list (one VIF1 chain) at the start of the next frame and goes on with its game code, which never
        // reads anything back (VU status reads answer idle: runtime/cod5_port.cpp). A started chain is copied at its
        // kick, as the DMA would read it then. Two stages, like VIF1 / VU1 and the GS: g_vif follows the VIF codes and
        // runs the VU1 programs; what they send the GS (XGKICK packets, DIRECT, PATH3 and its windows, the GIF chains)
        // goes on, copied and in order, to g_gsStage (the GS registers, the triangles, the texture uploads). Each stage
        // runs its jobs in order, so what is drawn is the same as at once. The frame is published (and a movie picture
        // shown) once both are done. COD5_GS_THREAD=0: all at once on the game's thread, as before.
        int threadMode();
        class Worker
        {
        public:
            ~Worker() { stop(); }

            // Ends the thread once the jobs posted are done.
            void stop()
            {
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_quit = true;
                }
                m_wake.notify_one();
                if (m_thread.joinable())
                    m_thread.join();
            }

            void post(std::function<void()> job)
            {
                if (threadMode() == 0)
                {
                    job();
                    return;
                }
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    if (!m_thread.joinable())
                        m_thread = std::thread([this] {
#ifdef COD5_WITH_WINDOW
                            bozo::app::profiler::registerThread("gs stage"); // (PS2X_PROFILE samples it too)
#endif
                            run();
                        });
                    m_jobs.push_back(std::move(job));
                }
                m_wake.notify_one();
            }

            // Waits for every job posted so far.
            void sync()
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_idle.wait(lock, [this] { return m_jobs.empty() && !m_busy; });
            }

            // The time spent in jobs since the last call (COD5_GS_THREAD_STATS).
            double takeBusy()
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                const double busy = m_busyTime;
                m_busyTime = 0;
                return busy;
            }

        private:
            void run()
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                for (;;)
                {
                    m_wake.wait(lock, [this] { return m_quit || !m_jobs.empty(); });
                    if (m_jobs.empty())
                        return;
                    std::function<void()> job = std::move(m_jobs.front());
                    m_jobs.pop_front();
                    m_busy = true;
                    lock.unlock();
                    const auto t0 = std::chrono::steady_clock::now();
                    job();
                    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                    lock.lock();
                    m_busyTime += took;
                    m_busy = false;
                    if (m_jobs.empty())
                        m_idle.notify_all();
                }
            }

            std::mutex m_mutex;
            std::condition_variable m_wake, m_idle;
            std::deque<std::function<void()>> m_jobs;
            std::thread m_thread;
            bool m_busy = false, m_quit = false;
            double m_busyTime = 0; // (COD5_GS_THREAD_STATS, under m_mutex)
        };
        Worker g_vif, g_gsStage;
        void syncStages()
        {
            g_vif.sync(); // (first: it posts to the GS stage)
            g_gsStage.sync();
        }
        using Qwords = std::vector<std::array<uint64_t, 2>>;

        template <typename Get> uint32_t gifStream(Get get, uint32_t count);
        void drawPacket(const uint8_t *qwords, uint32_t count, bool debug, uint32_t source, uint64_t call);
        void path3VifCode(uint32_t cmd, uint32_t imm);

        // What the VIF stage gives the GS stage (XGKICK packets, DIRECT streams, PATH3's windows), gathered and handed
        // over a block at a time: one job each (an allocation, a lock and a wake-up for ~4500 packets a frame) cost the
        // two threads a fifth of their time. Records of 64-bit words: a head (the kind in bits 0..7, the qwords in bits
        // 8..39, a packet's COD5_GS_CALL flag in bit 40), a packet's program and call, then the qwords. The block goes
        // when it is full, at the end of each chain, and before any other job for the GS stage (gsPost): in order.
        enum : uint32_t { kRecPacket = 1, kRecDirect = 2, kRecPath3 = 3 };
        std::vector<uint64_t> g_batch; // (the VIF stage's)

        void runBatch(const std::vector<uint64_t> &b)
        {
            size_t at = 0;
            while (at < b.size())
            {
                const uint64_t head = b[at++];
                const uint32_t kind = static_cast<uint32_t>(head & 0xffu), count = static_cast<uint32_t>(head >> 8);
                switch (kind)
                {
                case kRecPacket:
                {
                    const uint32_t source = static_cast<uint32_t>(b[at]);
                    const uint64_t call = b[at + 1];
                    at += 2;
                    drawPacket(reinterpret_cast<const uint8_t *>(&b[at]), count, (head >> 40) & 1u, source, call);
                    at += 2ull * count;
                    break;
                }
                case kRecDirect:
                {
                    const uint64_t *d = &b[at];
                    gifStream([d](uint32_t k, uint64_t q[2]) { q[0] = d[2 * k]; q[1] = d[2 * k + 1]; }, count);
                    at += 2ull * count;
                    break;
                }
                case kRecPath3:
                    path3VifCode(static_cast<uint32_t>(b[at]), static_cast<uint32_t>(b[at] >> 32));
                    ++at;
                    break;
                default:
                    return;
                }
            }
        }

        void flushBatch()
        {
            if (g_batch.empty())
                return;
            std::vector<uint64_t> block;
            block.reserve(g_batch.capacity());
            block.swap(g_batch);
            g_gsStage.post([block = std::move(block)] { runBatch(block); });
        }

        // A job for the GS stage from the VIF stage, behind what was gathered.
        void gsPost(std::function<void()> job)
        {
            flushBatch();
            g_gsStage.post(std::move(job));
        }

        // A record of `words` words after its head; the block goes once full.
        uint64_t *batchRecord(uint64_t head, size_t words)
        {
            const size_t at = g_batch.size();
            g_batch.resize(at + 1 + words);
            g_batch[at] = head;
            return &g_batch[at + 1];
        }
        void batchMaybeFull()
        {
            if (g_batch.size() >= 32768)
                flushBatch();
        }

        // A source chain's tags and data in transfer order: (tag qword address or 0, data qword addresses).
        template <typename Tag, typename Data>
        void walkChain(uint8_t *ram, uint8_t *spr, uint32_t tagAddress, Tag onTag, Data onData)
        {
            uint32_t stack[2] = {}, depth = 0, at = tagAddress;
            auto data = [&](uint32_t address, uint32_t qwc)
            {
                for (uint32_t k = 0; k < qwc; ++k)
                    onData(qwordAt(ram, spr, address + 16 * k));
            };
            for (int guard = 0; guard < 1 << 16; ++guard)
            {
                uint32_t t[4];
                std::memcpy(t, qwordAt(ram, spr, at), 16);
                const uint32_t qwc = t[0] & 0xffff, id = (t[0] >> 28) & 7, addr = t[1];
                onTag(t);
                bool end = false;
                switch (id)
                {
                case 0: data(addr, qwc); end = true; break;                       // refe
                case 1: data(at + 16, qwc); at += 16 + 16 * qwc; break;            // cnt
                case 2: data(at + 16, qwc); at = addr; break;                      // next
                case 3: case 4: data(addr, qwc); at += 16; break;                  // ref, refs
                case 5:                                                            // call
                    data(at + 16, qwc);
                    if (depth < 2)
                        stack[depth++] = at + 16 + 16 * qwc;
                    at = addr;
                    break;
                case 6:                                                            // ret
                    data(at + 16, qwc);
                    if (depth)
                        at = stack[--depth];
                    else
                        end = true;
                    break;
                default: data(at + 16, qwc); end = true; break;                    // end
                }
                if (end)
                    break;
            }
        }

        // PATH3 as the GIF arbitrates it. Asura kicks one GIF chain a frame with every texture of the frame (a palette and
        // texels each), PATH3 masked; VIF1 then opens PATH3 for an instant (MSKPATH3 0, MSKPATH3 1) before each group of
        // draws and waits for it (FLUSHA) after them. The GIF stops a masked PATH3 at a packet's end (EOP), so each window
        // lets one packet through: one texture, which the next draws use. Several textures share a palette block (CT32 and
        // CT16 palettes alternate at CBP 0x35fc...), so delivering the whole chain at its kick gave most draws the last
        // palette. The chain's data is kept here and given to the GS a packet at a time, in order with the VU1 kicks.
        struct Path3
        {
            std::vector<std::array<uint64_t, 2>> data; // the chain's qwords not yet delivered start at `at`
            size_t at = 0;
            bool masked = false;
        } g_path3;

        // The index after the GIF packet starting at `from` (its tags up to and including the one with EOP).
        size_t path3PacketEnd(size_t from)
        {
            const auto &d = g_path3.data;
            size_t at = from;
            while (at < d.size())
            {
                const uint64_t tag = d[at][0];
                ++at;
                const uint64_t nloop = tag & 0x7fff, flg = (tag >> 58) & 3;
                uint64_t nreg = (tag >> 60) & 15;
                if (!nreg)
                    nreg = 16;
                at += flg == 0 ? nloop * nreg : flg == 1 ? (nloop * nreg + 1) / 2 : nloop;
                if ((tag >> 15) & 1)
                    break;
            }
            return std::min(at, d.size());
        }

        // Gives the GS the next packet of PATH3 (or all of it).
        void path3Deliver(bool all)
        {
            Path3 &p = g_path3;
            if (p.at >= p.data.size())
                return;
            const size_t end = all ? p.data.size() : path3PacketEnd(p.at);
            const size_t from = p.at;
            p.at = end;
            if (g_seqFrame)
                std::printf("[cod5:vifseq] PATH3 qwords %zu..%zu of %zu\n", from, end, p.data.size());
            gifStream([&](uint32_t i, uint64_t q[2]) { std::memcpy(q, p.data[from + i].data(), 16); },
                      static_cast<uint32_t>(end - from));
            if (p.at >= p.data.size())
            {
                p.data.clear();
                p.at = 0;
            }
        }

        // MSKPATH3 / FLUSHA / FLUSH(E) from VIF1: PATH3 opened for one packet, or waited for.
        void path3VifCode(uint32_t cmd, uint32_t imm)
        {
            static const bool whole = std::getenv("COD5_PATH3_AT_KICK") != nullptr; // the old model, for comparison
            if (whole)
                return;
            if (cmd == 0x06)
            {
                const bool mask = (imm >> 15) & 1;
                if (!mask)
                    path3Deliver(false); // the GIF starts the next packet; masking again stops PATH3 at its end
                g_path3.masked = mask;
            }
            else if (cmd == 0x13 && !g_path3.masked)
                path3Deliver(true); // FLUSHA with PATH3 open: it runs to the end
        }

        // A chain to the GIF (PATH3): its data, delivered as PATH3 is opened (path3VifCode), or at once while open.
        void gifChain(uint8_t *ram, uint8_t *spr, uint32_t tag)
        {
            std::vector<std::array<uint64_t, 2>> qwords;
            walkChain(ram, spr, tag,
                      [&](const uint32_t *t)
                      {
                          if (g_seqFrame)
                              std::printf("[cod5:gifseq] tag id %u qwc %u addr %08x at qword %zu\n", (t[0] >> 28) & 7,
                                          t[0] & 0xffff, t[1], qwords.size());
                      },
                      [&](const uint8_t *q)
                      {
                          qwords.emplace_back();
                          std::memcpy(qwords.back().data(), q, 16);
                      });
            g_vif.post([qwords = std::move(qwords)]() mutable { gsPost(
                [qwords = std::move(qwords)]() mutable
                {
                    // What an earlier chain left is delivered first (the GIF finishes a chain before the next).
                    path3Deliver(true);
                    static const bool whole = std::getenv("COD5_PATH3_AT_KICK") != nullptr;
                    if (whole || !g_path3.masked)
                    {
                        gifStream([&](uint32_t i, uint64_t q[2]) { std::memcpy(q, qwords[i].data(), 16); },
                                  static_cast<uint32_t>(qwords.size()));
                        return;
                    }
                    g_path3.data = std::move(qwords);
                    g_path3.at = 0;
                }); });
        }

        void vifCodes(const std::vector<uint32_t> &w, const std::vector<uint8_t> &lane);

        // A chain to VIF1 (TTE: each tag's upper two words are VIF codes): the codes followed, DIRECT packets drawn.
        void vifChain(uint8_t *ram, uint8_t *spr, uint32_t tag)
        {
            // The stream as VIF1 receives it with TTE: of each tag, only its upper two words (the lower 64 bits are the
            // DMA tag, dropped), in line with the data, so an UNPACK whose data goes on past a tag takes the tag's words
            // as data, as on the VIF. Each word's lane in its DMA qword is kept (tag words 2 and 3, data 0..3): DIRECT's
            // data starts at a qword.
            std::vector<uint32_t> w;
            std::vector<uint8_t> lane;
            walkChain(
                ram, spr, tag,
                [&](const uint32_t *t)
                {
                    w.push_back(t[2]);
                    w.push_back(t[3]);
                    lane.push_back(2);
                    lane.push_back(3);
                },
                [&](const uint8_t *q)
                {
                    uint32_t v[4];
                    std::memcpy(v, q, 16);
                    w.insert(w.end(), v, v + 4);
                    for (uint8_t k = 0; k < 4; ++k)
                        lane.push_back(k);
                });
            g_vif.post([w = std::move(w), lane = std::move(lane)] { vifCodes(w, lane); });
        }

        // A VIF1 chain's words as VIF1 receives them (vifChain), on the worker.
        void vifCodes(const std::vector<uint32_t> &w, const std::vector<uint8_t> &lane)
        {
            size_t i = 0;
            while (i < w.size())
            {
                const uint32_t code = w[i];
                const uint32_t cmd = (code >> 24) & 0x7f, imm = code & 0xffff;
                if (cmd == 0x50 || cmd == 0x51) // DIRECT, DIRECTHL: a GIF stream of imm qwords (0: 65536), from a qword
                {
                    ++i;
                    while (i < w.size() && lane[i] != 0)
                        ++i;
                    const uint32_t qwc = imm ? imm : 0x10000;
                    const size_t words = std::min(static_cast<size_t>(qwc) * 4, w.size() - i);
                    const uint32_t count = static_cast<uint32_t>(words / 4);
                    uint64_t *out = batchRecord(kRecDirect | uint64_t(count) << 8, 2ull * count);
                    std::memcpy(out, &w[i], 16ull * count);
                    i += words;
                    batchMaybeFull();
                    continue;
                }
                if (cmd == 0x14 || cmd == 0x15 || cmd == 0x17)
                    ++g_gs.vu1Calls;
                // COD5_VIF_SEQ=<publish>: that frame's VIF1 synchronisation codes in order (MSKPATH3, FLUSH*, MSCAL...).
                static const long long seqAt = std::getenv("COD5_VIF_SEQ") ? std::atoll(std::getenv("COD5_VIF_SEQ")) : -1;
                if (seqAt >= 0 && g_seqFrame && (cmd == 0x06 || cmd == 0x10 || cmd == 0x11 || cmd == 0x13 || cmd == 0x14 ||
                                                  cmd == 0x15 || cmd == 0x17 || cmd == 0x50 || cmd == 0x51))
                    std::printf("[cod5:vifseq] %s %04x\n",
                                cmd == 0x06 ? "MSKPATH3" : cmd == 0x10 ? "FLUSHE" : cmd == 0x11 ? "FLUSH" : cmd == 0x13 ? "FLUSHA"
                                : cmd >= 0x50 ? "DIRECT" : "MSCAL", imm);
                if (cmd == 0x06 || cmd == 0x13)
                    *batchRecord(kRecPath3, 1) = cmd | uint64_t(imm) << 32;
                // UNPACK, MPG, the VU1 programs (MSCAL / MSCNT: their XGKICKs come back through vu1Packet), the VIF
                // registers: runtime/cod5_vu1.cpp.
                i = cod5::vu1::command(w.data(), i, w.size());
            }
            flushBatch();
        }

        bool g_open = false;
        uint64_t g_frames = 0;

        // The draws of a frame that is complete, to show (publish).
        //
        // Asura double-buffers (FBP 0 and 0x70, Flip showing the one just finished) and its deferred renderer sends a
        // frame's draws in DMA chunks while the next frame runs: what has reached the GS when the end of frame publishes
        // depends on timing. A publish can end inside a frame (the rest of its 2D, the compass and the hints, comes at the
        // start of the next one: drawn under the next frame's 3D, the hints flickered) or after the next frame has begun
        // (level 2: the first-person rifle, drawn last into one buffer, was painted over by the next frame's sky and scene
        // into the other, sent before the publish). So while the game alternates buffers the draws are queued and a frame
        // is shown once the next one has begun: up to its last draw into its buffer before the first into the other (the
        // end-of-frame chain's render-target draws can come before the glow's add into the frame), the draws after it the
        // next frame's. The console too shows a buffer at the flip after it was drawn. A game drawing into one buffer only
        // is shown as it comes.
        std::vector<PendingDraw> g_held;  // draws not shown yet (while alternating)
        std::vector<PendingDraw> g_shown; // the frame to show
        constexpr uint32_t kRepeat = 0xfffffffeu; // a frame of one draw from this source: none, the last picture stays
        bool repeatFrame(const std::vector<PendingDraw> &shown) { return shown.size() == 1 && shown[0].source == kRepeat; }
        uint32_t bufferOf(const PendingDraw &d) { return static_cast<uint32_t>(d.frame & 0x1ffu); }
        std::vector<PendingDraw> &completeFrame()
        {
            // The buffer this publish drew into most, and whether the game alternates (the last one was the other, or both
            // were drawn into).
            size_t counts[2] = {0, 0};
            for (const PendingDraw &d : g_pending)
                if (displayBuffer(bufferOf(d)))
                    ++counts[bufferOf(d) == 0 ? 0 : 1];
            const uint32_t current = counts[0] + counts[1] == 0 ? ~0u : counts[1] > counts[0] ? 0x70u : 0u;
            static uint32_t last = ~0u;
            const bool alternating = (current != ~0u && last != ~0u && current != last) || (counts[0] && counts[1]);
            if (current != ~0u)
                last = current;
            static int alternatingFor = 0; // publishes since the game last alternated (it keeps on between them)
            alternatingFor = alternating ? 0 : alternatingFor + 1;
            for (PendingDraw &d : g_pending)
                g_held.push_back(std::move(d));
            if (alternatingFor > 2)
            {
                g_shown = std::move(g_held);
                g_held.clear();
                return g_shown;
            }
            // The newest complete frame in the queue (older ones are dropped: each frame draws the whole screen).
            size_t start = 0, begin = 0, end = 0;
            for (;;)
            {
                size_t f = start;
                while (f < g_held.size() && !displayBuffer(bufferOf(g_held[f])))
                    ++f;
                if (f == g_held.size())
                    break;
                const uint32_t buffer = bufferOf(g_held[f]);
                size_t k = f + 1, lastInto = f;
                for (; k < g_held.size(); ++k)
                {
                    const uint32_t b = bufferOf(g_held[k]);
                    if (b == buffer)
                        lastInto = k;
                    else if (displayBuffer(b))
                        break;
                }
                if (k == g_held.size())
                    break; // the frame in the queue's last buffer: not complete until the next one begins
                begin = start;
                end = lastInto + 1;
                start = end;
            }
            g_shown.clear();
            if (end == 0)
            {
                // None complete yet: nothing to show, the picture shown last stays (kRepeat).
                g_shown.emplace_back();
                g_shown.back().source = kRepeat;
                return g_shown;
            }
            g_shown.assign(std::make_move_iterator(g_held.begin() + static_cast<std::ptrdiff_t>(begin)),
                           std::make_move_iterator(g_held.begin() + static_cast<std::ptrdiff_t>(end)));
            g_held.erase(g_held.begin(), g_held.begin() + static_cast<std::ptrdiff_t>(end));
            return g_shown;
        }

        // The frames closed on the GS stage (closeFrame), each its draws, oldest first, waiting to be drawn (drawFrame).
        std::mutex g_readyMutex;
        std::condition_variable g_readyChanged;
        std::deque<std::vector<PendingDraw>> g_ready;
        uint64_t g_closed = 0, g_posted = 0; // frames closed, frames whose close was posted

        // The end of the frame the game sent, on the GS stage: its draws complete, put aside for drawFrame.
        void closeFrame()
        {
            flush();
            cod5::menu::filterFrame(g_pending); // the port's rows in the game's menus (cod5_menu.cpp)
            // COD5_DRAW_HASH=1: a running hash of what is drawn (each draw's vertices, TEX0, FRAME and texels), printed
            // every 100 frames: a change that should draw the same (the GS thread, a faster path) is checked with it.
            static const bool drawHash = std::getenv("COD5_DRAW_HASH") != nullptr;
            if (drawHash)
            {
                static uint64_t h = 0;
                for (const PendingDraw &d : g_pending)
                {
                    h = bozo::hash::xxh64(d.vertices.data(), d.vertices.size() * sizeof(Vertex), h);
                    const uint64_t words[2] = {d.material.tex0, d.frame};
                    h = bozo::hash::xxh64(words, sizeof words, h);
                    if (d.texture)
                        h = bozo::hash::xxh64(d.texture->rgba.data(), d.texture->rgba.size() * 4, h);
                }
                if (g_frames % 100 == 0)
                    std::printf("[cod5:gs] draw hash at %llu: %016llx%c", (unsigned long long)g_frames, (unsigned long long)h, 10);
            }
            const bozo::render::Screen s = screen();
            // COD5_DRAW_AT=<frame>: every draw of that frame (its vertices' extent, first colour, TEX0, blend, clip).
            static const long long drawAt = std::getenv("COD5_DRAW_AT") ? std::atoll(std::getenv("COD5_DRAW_AT")) : -1;
            if (static_cast<long long>(g_frames) == drawAt)
            {
                for (const auto &[src, counts] : g_bigBySource)
                    std::printf("[cod5:big] source %s/0x%x: %llu of %llu triangles bigger than the screen\n",
                                src == 0xffffffffu ? "dma" : cod5::vu1::programName(src), src & 0xffffu,
                                (unsigned long long)counts.first, (unsigned long long)counts.second);
                std::printf("[cod5:draw] frame %llu: screen origin %.1f,%.1f size %.0fx%.0f, %zu draws, xyoffset %016llx "
                            "frame %016llx scissor %016llx\n",
                            (unsigned long long)g_frames, s.originX, s.originY, s.width, s.height, g_pending.size(),
                            (unsigned long long)g_gs.xyoffset[0], (unsigned long long)g_gs.frame[0],
                            (unsigned long long)g_gs.scissor[0]);
                int n = 0;
                for (const PendingDraw &d : g_pending)
                {
                    static const int most = std::getenv("COD5_DRAW_MAX") ? std::atoi(std::getenv("COD5_DRAW_MAX")) : 80;
                    if (n++ >= most)
                        break;
                    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
                    for (const auto &v : d.vertices)
                    {
                        x0 = std::min(x0, v.x); y0 = std::min(y0, v.y); x1 = std::max(x1, v.x); y1 = std::max(y1, v.y);
                    }
                    const auto &v = d.vertices.front();
                    std::printf("[cod5:draw]  %3d: %4zu verts x %.1f..%.1f y %.1f..%.1f z %.0f rgba %08x uv %.3f,%.3f tex0 %016llx "
                                "tme %d blend %d%d%d%d fix %02x mask %x depth %d/%d clip %.0f,%.0f..%.0f,%.0f%s\n",
                                n, d.vertices.size(), x0, x1, y0, y1, v.z, v.rgba, v.u, v.v,
                                (unsigned long long)d.material.tex0, d.material.textured, d.material.blendA, d.material.blendB,
                                d.material.blendC, d.material.blendD, d.material.blendFix, d.material.colourMask, d.material.depthTest,
                                d.material.depthWrite, d.clip[0], d.clip[1], d.clip[2], d.clip[3], d.texture ? "" : " (no texture)");
                    {
                        float f0 = 1e9f, f1 = -1e9f;
                        for (const auto &x : d.vertices)
                        {
                            f0 = std::min(f0, x.fog); f1 = std::max(f1, x.fog);
                        }
                        std::printf("[cod5:draw]       %s/0x%x call %llu frame %016llx test %llx zbuf %llx fog %d colour %06x vertex fog %.3f..%.3f nearest %d tex1 %llx\n", d.source == 0xffffffffu ? "dma" : cod5::vu1::programName(d.source), d.source & 0xffffu, (unsigned long long)d.call,
                                    (unsigned long long)d.frame, (unsigned long long)d.test, (unsigned long long)d.zbuf,
                                    d.material.fog, d.material.fogColour, f0, f1, (int)d.material.nearest, (unsigned long long)d.tex1);
                    }
                    // COD5_DRAW_VERTS=<n>: the first n vertices of each draw (x, y, z, q, u, v, rgba).
                    static const int verts = std::getenv("COD5_DRAW_VERTS") ? std::atoi(std::getenv("COD5_DRAW_VERTS")) : 0;
                    for (int k = 0; k < verts && k < static_cast<int>(d.vertices.size()); ++k)
                    {
                        const auto &x = d.vertices[k];
                        std::printf("[cod5:draw]         v%d %.1f %.1f %.0f q %.4f uv %.4f %.4f rgba %08x\n", k, x.x, x.y, x.z, x.q,
                                    x.u, x.v, x.rgba);
                    }
                }
            }
            std::vector<PendingDraw> shown = std::move(completeFrame());
            if (trace() && (trace() >= 2 || g_frames % 60 == 0))
                std::printf("[cod5:gs] frame %llu: %llu sends, %zu draws, %llu triangles, %llu missing textures, %llu uploads, "
                            "%llu VU1 calls; GIF tags packed %llu reglist %llu image %llu\n",
                            (unsigned long long)g_frames, (unsigned long long)g_gs.sends, g_pending.size(),
                            (unsigned long long)g_gs.triangles, (unsigned long long)g_gs.missingTextures,
                            (unsigned long long)g_gs.uploads, (unsigned long long)g_gs.vu1Calls,
                            (unsigned long long)g_tagKinds[0], (unsigned long long)g_tagKinds[1],
                            (unsigned long long)(g_tagKinds[2] + g_tagKinds[3]));
            g_tagKinds[0] = g_tagKinds[1] = g_tagKinds[2] = g_tagKinds[3] = 0;
            g_pending.clear();
            g_bigBySource.clear();
            g_bigShow = static_cast<long long>(g_frames + 1) == drawAt;
            g_seqFrame = std::getenv("COD5_VIF_SEQ") && static_cast<long long>(g_frames + 1) == std::atoll(std::getenv("COD5_VIF_SEQ"));
            g_gs.sends = g_gs.triangles = g_gs.batches = g_gs.missingTextures = g_gs.uploads = g_gs.vu1Calls = 0;
            ++g_frames;
            {
                std::lock_guard<std::mutex> lock(g_readyMutex);
                g_ready.push_back(std::move(shown));
                ++g_closed;
            }
            g_readyChanged.notify_all();
        }

        // A closed frame's draws, to the renderer (the game's thread).
        void drawFrame(std::vector<PendingDraw> &shown)
        {
            if (repeatFrame(shown))
                return;
            auto &r = bozo::render::Renderer::instance();
            const bozo::render::Screen s = screen();
            if (!g_open)
                r.beginFrame(s);
            static const float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            // COD5_FLAT=1 (bring-up): every draw untextured, opaque, in a colour of its own, depth as the game set it: the
            // geometry's shape alone.
            static const bool flat = std::getenv("COD5_FLAT") != nullptr;
            uint32_t index = 0;
            for (PendingDraw &d : shown)
            {
                r.setClip(d.clip[0], d.clip[1], d.clip[2], d.clip[3]);
                if (flat)
                {
                    Material m = d.material;
                    m.textured = false;
                    m.directColour = true;
                    m.gsBlend = false;
                    m.blend = Material::Blend::Opaque;
                    m.alphaTest = false;
                    const uint32_t h = (++index * 2654435761u) | 0x80404040u;
                    for (Vertex &v : d.vertices)
                        v.rgba = h;
                    r.draw(m, kIdentity, d.vertices.data(), static_cast<uint32_t>(d.vertices.size()), nullptr);
                    continue;
                }
                r.draw(d.material, kIdentity, d.vertices.data(), static_cast<uint32_t>(d.vertices.size()), d.texture);
            }
            r.clearClip();
            // COD5_DEBUG_QUAD=1: a magenta square over the frame's top left (checks that published frames reach the window).
            if (std::getenv("COD5_DEBUG_QUAD"))
            {
                Material m;
                m.textured = false;
                m.directColour = true;
                m.blend = Material::Blend::Opaque;
                m.depthTest = false;
                m.depthWrite = false;
                const float x0 = s.originX + 16, y0 = s.originY + 16, x1 = x0 + 96, y1 = y0 + 96;
                Vertex q[6];
                const float xy[6][2] = {{x0, y0}, {x1, y0}, {x0, y1}, {x1, y0}, {x1, y1}, {x0, y1}};
                for (int k = 0; k < 6; ++k)
                {
                    q[k].x = xy[k][0];
                    q[k].y = xy[k][1];
                    q[k].z = 0;
                    q[k].rgba = 0x80ff00ffu;
                }
                r.draw(m, kIdentity, q, 6);
            }
            r.endFrame();
            r.beginFrame(s);
            g_open = true;
        }

        // The GS threads' mode (COD5_GS_THREAD): 0 all on the game's thread, 1 the threads with each frame drawn at its
        // own end, 2 (the default) the threads a frame behind: the end of a frame draws the one before, whose drawing
        // went on beside this frame's game code, as on the console (Asura's deferred renderer kicks a frame's render list
        // late in the next frame: waited for at once, the threads hardly run beside the game).
        int threadMode()
        {
            static const int mode = [] { const char *e = std::getenv("COD5_GS_THREAD"); return e ? std::atoi(e) : 2; }();
            return mode;
        }

        // The frame's end: its close posted behind its work, then the frame due drawn.
        void publish()
        {
            g_vif.post([] { gsPost([] { closeFrame(); }); });
            const uint64_t posted = ++g_posted;
            const uint64_t due = threadMode() == 2 ? posted - 1 : posted;
            std::vector<PendingDraw> frame;
            bool have = false;
            {
                const auto t0 = std::chrono::steady_clock::now();
                std::unique_lock<std::mutex> lock(g_readyMutex);
                g_readyChanged.wait(lock, [&] { return g_closed >= due; });
                // COD5_GS_THREAD_STATS=1: per 1000 frames, the time the game waited for the GS threads and their busy time.
                static const bool stats = std::getenv("COD5_GS_THREAD_STATS") != nullptr;
                if (stats)
                {
                    static auto since = t0;
                    static double waited = 0;
                    const auto t1 = std::chrono::steady_clock::now();
                    waited += std::chrono::duration<double>(t1 - t0).count();
                    if (posted % 1000 == 0)
                    {
                        std::printf("[cod5:gs] 1000 frames in %.1f s: the game waited %.1f s; busy: VIF1/VU1 %.1f s, GS %.1f s%c",
                                    std::chrono::duration<double>(t1 - since).count(), waited, g_vif.takeBusy(),
                                    g_gsStage.takeBusy(), 10);
                        since = t1;
                        waited = 0;
                    }
                }
                if (!g_ready.empty())
                {
                    frame = std::move(g_ready.front());
                    g_ready.pop_front();
                    have = true;
                }
            }
            if (have)
                drawFrame(frame);
        }

        // Asura's end of frame (0x259618): WaitForDeferredRendering, sceGsSyncV only when its vsync flag (gp - 0x77b8) is
        // set (it is not: the game paces itself on the CPU's Count, 0x14b330..), Flip (0x258ec8: the display registers,
        // the draw environment), then the next deferred block sent (0x257ef0). The game's code runs, then the frame's
        // draws are published and the engine's frame ends.
        void endFrame(uint8_t *ram, R5900Context *ctx, Runtime *rt)
        {
            cod5::cheats::endFrame(ram, ctx, rt);
            func_0x259618(ram, ctx, rt);
            publish();
            bozo::port::frameEnd(rt, ctx);
            cod5::waitFrameEnd(rt);
        }
    } // namespace

    namespace
    {
        uint8_t *g_ram = nullptr;
        Runtime *g_rt = nullptr;

        // A started VIF1 (1) or GIF (2) channel (BozoEngine's Libraries::dmaStarted, before its I/O library completes
        // the transfer: CHCR's STR cleared, D_STAT set, the DMAC interrupt raised). CHCR's MOD 1 is a source chain from
        // TADR (VIF1 with TTE: each tag's upper words are VIF codes), MOD 0 QWC qwords from MADR (bit 31: the scratchpad).
        void dmaStarted(uint32_t channel, const bozo::libs::IoState::Channel &c)
        {
            if (!g_ram || !g_rt || (channel != 1u && channel != 2u))
                return;
            uint8_t *spr = bozo::port::scratchpad(g_rt);
            const bool chain = ((c.chcr >> 2) & 3u) == 1u;
            ++g_gs.sends;
            if (trace() >= 3)
                std::printf("[cod5:gs] dma ch%u chcr %08x madr %08x qwc %u tadr %08x\n", channel, c.chcr, c.madr, c.qwc, c.tadr);
            if (channel == 1u)
            {
                if (chain)
                    vifChain(g_ram, spr, c.tadr);
                else if (trace())
                    std::printf("[cod5:gs] VIF1 normal transfer madr %08x qwc %u: not read\n", c.madr, c.qwc);
                return;
            }
            if (g_seqFrame)
                std::printf("[cod5:vifseq] GIF chain %08x\n", c.tadr);
            if (chain)
                gifChain(g_ram, spr, c.tadr);
            else
            {
                std::vector<std::array<uint64_t, 2>> qwords(c.qwc);
                for (uint32_t i = 0; i < c.qwc; ++i)
                    std::memcpy(qwords[i].data(), qwordAt(g_ram, spr, c.madr + 16 * i), 16);
                g_vif.post([qwords = std::move(qwords)]() mutable { gsPost([qwords = std::move(qwords)]
                              { gifStream([&](uint32_t i, uint64_t q[2]) { std::memcpy(q, qwords[i].data(), 16); },
                                          static_cast<uint32_t>(qwords.size())); }); });
            }
        }
    } // namespace

    namespace
    {
        // A GIF packet chain a VU1 program kicked (PATH1).
        void vu1Packet(const uint8_t *mem, uint32_t first, uint32_t count)
        {
            // COD5_GS_CALL=<n>: the vertices and triangles of VU1 call n's packets (and whether their batch is skipped).
            static const uint64_t debugCall = [] { const char *e = std::getenv("COD5_GS_CALL"); return e ? std::strtoull(e, nullptr, 10) : ~0ull; }();
            const bool debug = cod5::vu1::callNumber() == debugCall;
            uint64_t *out = batchRecord(kRecPacket | uint64_t(count) << 8 | uint64_t(debug) << 40, 2 + 2ull * count);
            out[0] = cod5::vu1::source();
            out[1] = cod5::vu1::callNumber();
            for (uint32_t done = 0; done < count;) // (at most two pieces: the packets may wrap at VU memory's end)
            {
                const uint32_t at = (first + done) & 0x3ffu, piece = std::min(count - done, 1024u - at);
                std::memcpy(out + 2 + 2ull * done, mem + 16ull * at, 16ull * piece);
                done += piece;
            }
            batchMaybeFull();
        }

        // An XGKICK's packet on the GS stage.
        void drawPacket(const uint8_t *qwords, uint32_t count, bool debug, uint32_t source, uint64_t call)
        {
            g_debugPacket = debug;
            g_kickSource = source;
            g_kickCall = call;
            if (g_debugPacket)
                std::printf("[cod5:gscall] packet of %u qwords, prim %03llx tex0 %016llx%s", count, (unsigned long long)g_gs.prim,
                            (unsigned long long)g_gs.tex0[0], "\n");
            g_fromVu1 = true;
            gifStream([&](uint32_t k, uint64_t q[2]) { std::memcpy(q, qwords + 16u * k, 16); }, count);
            g_fromVu1 = false;
        }
    } // namespace

    void shutdown()
    {
        // (The run ends inside a frame's end, its last frame's work still on the threads: done and the threads ended
        // before the program's statics they use go.)
        g_vif.stop(); // (first: it posts to the GS stage)
        g_gsStage.stop();
    }

    void state(bozo::state::Archive &a)
    {
        syncStages(); // (the frame's DMA chains drawn: the registers as the game left them)
        Gs &gs = g_gs;
        using bozo::state::pod;
        pod(a, gs.prim);
        pod(a, gs.tex0);
        pod(a, gs.tex1);
        pod(a, gs.clamp);
        pod(a, gs.alpha);
        pod(a, gs.test);
        pod(a, gs.zbuf);
        pod(a, gs.frame);
        pod(a, gs.xyoffset);
        pod(a, gs.scissor);
        bozo::state::fields(a, gs.fogcol, gs.texa, gs.prmodecont, gs.prmode, gs.bitbltbuf, gs.trxpos, gs.trxreg, gs.rgba,
                            gs.s, gs.t, gs.q, gs.uv, gs.fog, g_glowBase);
        if (a.loading())
        {
            // The frame being built and the frames waiting to be drawn were the old run's: dropped.
            {
                std::lock_guard<std::mutex> lock(g_readyMutex);
                g_ready.clear();
                g_closed = g_posted;
            }
            g_pending.clear();
            g_held.clear();
            g_shown.clear();
            gs.batch.clear();
            gs.batchOpen = false;
            gs.queued = 0;
            gs.image.clear();
            gs.imaging = false;
            gs.imageLeft = 0;
        }
    }

    void showPicture(std::shared_ptr<const bozo::render::Texture> picture)
    {
        syncStages();
        auto &r = bozo::render::Renderer::instance();
        const bozo::render::Screen s = screen();
        if (!g_open)
            r.beginFrame(s);
        // The game's frame so far is dropped: the movie is the whole frame.
        {
            std::lock_guard<std::mutex> lock(g_readyMutex);
            g_ready.clear();
            g_closed = g_posted;
        }
        g_pending.clear();
        g_held.clear();
        g_shown.clear();
        g_gs.batch.clear();
        g_gs.batchOpen = false;
        Material m;
        m.textured = true;
        m.tex0 = 0x636f64356d6f7669ull;
        m.textureFunction = Material::TextureFunction::Decal;
        m.textureAlpha = false;
        m.gsBlend = false;
        m.blend = Material::Blend::Opaque;
        m.depthTest = false;
        m.depthWrite = false;
        m.clampU = m.clampV = true;
        static const float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        // (in widescreen the 4:3 movie in the middle of the 16:9 picture, black at the sides)
        const float w = s.width * cod5::menu::pictureWidth();
        const float x0 = s.originX + (s.width - w) * 0.5f, y0 = s.originY, x1 = x0 + w, y1 = y0 + s.height;
        Vertex q[6];
        const float xy[6][4] = {{x0, y0, 0, 0}, {x1, y0, 1, 0}, {x0, y1, 0, 1}, {x1, y0, 1, 0}, {x1, y1, 1, 1}, {x0, y1, 0, 1}};
        for (int k = 0; k < 6; ++k)
        {
            q[k].x = xy[k][0];
            q[k].y = xy[k][1];
            q[k].u = xy[k][2];
            q[k].v = xy[k][3];
            q[k].z = 0;
            q[k].rgba = 0x80808080u;
        }
        r.clearClip();
        r.draw(m, kIdentity, q, 6, std::move(picture));
        r.endFrame();
        ++g_frames;
        r.beginFrame(s);
        g_open = true;
    }

    void install(bozo::port::Registry &registry, bozo::libs::Libraries &libraries, uint8_t *ram, Runtime *rt)
    {
        cod5::vu1::setGifSink(vu1Packet);
        g_ram = ram;
        g_rt = rt;
        libraries.dmaStarted = dmaStarted;
        auto &r = bozo::render::Renderer::instance();
        r.setEnabled(true);
        r.setPresentsAlone(true); // the window shows the port's frame
        r.setClearColour(0);
        // The GS's alpha blend in bytes: (Cs - Cd) x As + Cd truncated, as the GS stores it, where the blender rounds to
        // nearest. The race to Bastogne's fog is dozens of faint layers (vertex alpha 5) over each pixel: rounded, each
        // added half a level, and the sky came out brighter than PCSX2's (+16 against +12 over it, the glow after
        // building on it).
        r.setGsAlphaArithmetic(true);
        r.beginFrame(screen());
        g_open = true;
        registry.registerFunction(0x259618, endFrame); // Asura's end of frame (a literal: tools/cod5_overrides_list.py reads it)
        cod5::tex::install(registry);
    }
} // namespace cod5::gs

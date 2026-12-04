// Call of Duty: World at War's native port boundary. No hardware execution or interpreter fallback.
//
// Overrides: each registerFunction(0x...) below is listed for bozo-externals by tools/cod5_overrides_list.py, so a direct
// call reaches the port's function. Native instruction sites: each `case 0x...u: // native site` is replaced by this
// handler, inline.
#include "cod5_port.h"
#include "cod5_gs.h"
#include "cod5_movie.h"
#include "bozo/ee/dispatcher.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace cod5
{
    namespace
    {
        void returnValue(R5900Context *ctx, int64_t v)
        {
            ctx->r[2].ud[0] = static_cast<uint64_t>(v);
            ctx->pc = ctx->r[31].uw[0];
        }

        // The movie DLL (MISC/MPEG_DLL.ASR, an SN Systems relocatable module: docs/RECOMP_NOTES.md) is never loaded: its
        // code would run from wherever the heap put it, which nothing recompiled. 0x245590 loads it for the movie
        // wrapper (0x41fd40..): nothing loaded (0), so the wrapper does not unload it either.
        void movieDllLoad(uint8_t *, R5900Context *ctx, Runtime *) { returnValue(ctx, 0); }

        // Asura_PS2_FMV::Play(path, ...) (0x245450): calls the DLL's PlayInternal through the import the SN linker patches
        // (jal 0 at 0x245540). Played natively instead (runtime/cod5_movie.cpp: the PSS from the disc, FFmpeg's decoder,
        // the port's audio stream) when movies are on, then answered 1 as its own path without the DLL answers.
        void moviePlay(uint8_t *ram, R5900Context *ctx, Runtime *rt)
        {
            const uint32_t path = ctx->r[4].uw[0] & 0x1ffffffu;
            const char *name = path ? reinterpret_cast<const char *>(ram + path) : "(null)";
            const uint32_t ra = ctx->r[31].uw[0];
            if (path && cod5::movie::enabled(rt))
                cod5::movie::play(rt, ctx, name);
            else
                std::printf("[cod5:movie] vblank %llu: %s (skipped)\n", (unsigned long long)bozo::port::vblankCount(rt), name);
            ctx->r[31].uw[0] = ra;
            returnValue(ctx, 1);
        }

        // SDK 3.1's libcdvd has two disc-ready calls: the "OLD DiskReady" (0x4278c8, server 0x8000059a: the map's
        // sceCdDiskReady, answered by BozoEngine) and the "NEW DiskReady" (0x427ae0, server 0x8000059c, falling back to
        // the old one), which the game calls (the boot 0x2426b8, Asura's TOC read 0x2453f8). Answered as BozoEngine answers
        // sceCdDiskReady: the disc image is always ready (2, SCECdComplete).
        void cdDiskReadyNew(uint8_t *, R5900Context *ctx, Runtime *) { returnValue(ctx, 2); }

        // The VIF resets (VIFn_FBRST = 1, VIFn_ERR = 6: libdev's sceDevVif0Reset / sceDevVif1Reset shape), 0x4258f8 called by
        // 0x244828 and 0x425930 by 0x264ee8: there is no VIF FIFO to reset (VIF1's codes are followed natively, VU0's
        // programs run natively).
        void vifReset(uint8_t *, R5900Context *ctx, Runtime *) { ctx->pc = ctx->r[31].uw[0]; }

        // libdev's VU helpers read and write VU0/VU1's control registers (cfc2 / ctc2 FBRST 28, VPU-STAT 29): the status
        // reads 0x425790 (VU0) and 0x4258a0 (VU1) answer idle (0), as do the break helpers built on them (0x425700,
        // 0x425810: 0, nothing stopped); the FBRST setters (0x425760, 0x425870: called with 1 at the VU resets 0x244838 and
        // 0x264ef8) and VU1's reset (0x4257f8) have nothing to set.
        void returnZero(uint8_t *, R5900Context *ctx, Runtime *) { returnValue(ctx, 0); }

        bool nativeInstruction(uint8_t *, R5900Context *, Runtime *, uint32_t pc)
        {
            switch (pc)
            {
            default:
                return false;
            }
        }
    } // namespace

    void install(Runtime &rt, bozo::port::Registry &r, bozo::libs::Libraries &libraries)
    {
        cod5::gs::install(r, libraries, rt.memory.ram(), &rt);
        cod5::installModuleLoads(r);
        cod5::installSif(r, libraries, rt);
        cod5::installVu0(r);
        cod5::installWait(r);
        r.registerFunction(0x245590, movieDllLoad); // the movie DLL's load
        r.registerFunction(0x245450, moviePlay);    // Asura_PS2_FMV::Play
        r.registerFunction(0x427ae0, cdDiskReadyNew); // libcdvd 3.1's new sceCdDiskReady
        r.registerFunction(0x4258f8, vifReset);       // VIF0 reset
        r.registerFunction(0x425930, vifReset);       // VIF1 reset
        r.registerFunction(0x4256e8, vifReset);       // VU0 reset (FBRST |= 2), called after VIF0's by 0x244830
        r.registerFunction(0x4257f8, vifReset);       // VU1 reset (FBRST |= 0x200), called after VIF1's by 0x264ef0
        r.registerFunction(0x425760, vifReset);       // VU0 FBRST bit 2 set/clear
        r.registerFunction(0x425870, vifReset);       // VU1 FBRST bit 10 set/clear
        r.registerFunction(0x425790, returnZero);     // VU0 status (VPU-STAT): idle
        r.registerFunction(0x4258a0, returnZero);     // VU1 status (VPU-STAT): idle
        r.registerFunction(0x425700, returnZero);     // VU0 break: nothing to stop
        r.registerFunction(0x425810, returnZero);     // VU1 break: nothing to stop
        // Native graphics: every GIF/VIF/GS/graphics DMA register access then stops the run unless it is a native site
        // here. Opt-in (COD5_NATIVE_GRAPHICS=1) until Asura's register sites are all replaced (as JC2_Recomp does);
        // meanwhile BozoEngine's I/O library completes them (STR cleared, D_STAT, the DMAC interrupt) and
        // runtime/cod5_gs.cpp reads each started chain (Libraries::dmaStarted).
        if (const char *v = std::getenv("COD5_NATIVE_GRAPHICS"); v && v[0] == '1')
            r.nativeGraphics(&nativeInstruction);
        // No transfer is ever left in flight: the I/O library completes each one as it starts (the movies are native, so
        // the IPU's channel is not used). Asura's deferred renderer (0x257d40..) waits for VIF1 with D_PCR = 2 and BC0F
        // once its queue is empty. The engine's CPCOND0 model forgets completions after a FlushCache, and the game's
        // D_STAT stores clear them. Loading level 2 then reached that wait with VIF1's completion forgotten, and BC0F
        // spun until the watchdog (frame ~13900 after level 1's "Continue to next level"). Level 1 and the front end
        // draw the same with this on.
        r.transfersAlwaysDone();
    }
} // namespace cod5

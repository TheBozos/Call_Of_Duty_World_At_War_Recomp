// The frame limiter's wait. At the end of a game frame 0x14b2f8 holds the frame to its least time (0x14b6c8: 1 / the
// rate at 0x583b50) on the EE clock: `while (elapsed (0x14b610: COP0 Count from the frame's start 0x4e8740, over the
// clock's rate 0x583b20) < least (f20)) yield (0x242288: GetThreadId, ReferThreadStatus, RotateThreadReadyQueue of its
// own priority)`. With nothing else ready the yield gives way to no one: the pass only moves the clock by its own
// checkpoints. That is tens of thousands of passes and three kernel calls each a frame, the most of the game thread's
// time once VU1 and the GS were off it (docs/RECOMP_NOTES.md, Speed).
//
// RotateThreadReadyQueue 0x436610 is answered here as the kernel answers it (bozo::port::rotateReadyQueue, then the
// switch the kernel wants: as EyeToy_Recomp and TMB_Recomp do). The kernel takes that switch after every rotation, but
// with the thread alone ready at its priority (none above) it picks the same thread again. Called from that yield when
// it does, this measures a pass's cycles (the clock between two calls, the same twice) and moves the clock on by whole
// passes, stopping short of three things:
//   - the next event (none is passed, so none comes earlier or later);
//   - the host's next stall advance of the sound (mirrored below);
//   - the frame's least time, by a margin, so the last passes run as they are and the wait ends on the same cycle.
// The game sees the same clock and the same frame: the draw and VU1 hashes are those of the loop run pass by pass, with
// about 99.7% of the passes skipped on level 1 (34 -> 57 game frames/s).
// COD5_WAIT_LOOP=1: every pass run (comparison). COD5_TRACE_WAIT=1: the passes skipped every 600 waits.
#include "cod5_port.h"
#include "bozo/ee/dispatcher.h"
#include "bozo/ee/kernel.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace cod5
{
    namespace
    {
        constexpr uint32_t kYieldReturn = 0x2422acu;   // the yield 0x242288's return from RotateThreadReadyQueue
        constexpr uint32_t kLimiterReturn = 0x14b388u; // the limiter loop's return from the yield
        constexpr uint32_t kFrameStart = 0x4e8740u;    // the Count the elapsed time is from (0x242868)
        constexpr uint32_t kClockRate = 0x583b20u;     // Count's rate (float, 0x14b610's divisor)

        struct
        {
            int32_t thread = 0;
            uint32_t sp = 0, least = 0;
            uint64_t last = 0, delta = 0;
        } g_pass;

        // The host's stall advance (FreeHost::watchdog, advanceLibrariesWhileStalled): at an out-call more than a field
        // after the frame's end, the sound brought to the clock, then a quarter field after each. Mirrored here (the
        // frame's end from cod5::gs, the advances from the audio provider) so that a skip stops short of the next one:
        // it is then taken at the same pass as pass by pass.
        struct
        {
            bool known = false; // a frame ended since the run (or a state) began
            uint64_t frame = 0, stall = 0, field = 0;
        } g_host;

        // Real time (a window): the timers' alarms and DelayThread's wake-ups wait for the host's clock as well as the EE's
        // (libs/timer.cpp hostDue). A wait moved on at once ran the EE clock ahead of the host's: those threads then woke
        // late, in a batch behind the frame (soldiers sped across the farm, the world warped while running). So there the
        // EE clock is never moved past the host's: the wait sleeps until the host's clock has caught up with where it
        // moves the EE's, as the console spends that time. The two clocks are tied once and kept so; when the host
        // falls behind (a slow frame, a disc read), they are tied again where they are instead of the host catching up.
        struct
        {
            bool tied = false;
            uint64_t cycle = 0;
            int64_t ns = 0;
        } g_clocks;

        int64_t hostNs()
        {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count();
        }

        void holdToHost(uint64_t now, uint64_t until)
        {
            const int64_t wall = hostNs();
            const auto at = [](uint64_t cycle)
            {
                return g_clocks.ns + static_cast<int64_t>(static_cast<double>(static_cast<int64_t>(cycle - g_clocks.cycle)) * 1e9 /
                                                          static_cast<double>(bozo::port::kEeClockHz));
            };
            if (!g_clocks.tied || now < g_clocks.cycle || wall - at(now) > 100'000'000 || at(now) - wall > 250'000'000)
                g_clocks = {true, now, wall};
            const int64_t due = at(until);
            for (int64_t left = due - hostNs(); left > 0; left = due - hostNs())
            {
                if (left > 2'000'000)
                    std::this_thread::sleep_for(std::chrono::nanoseconds(left - 1'500'000));
                else
                    std::this_thread::yield();
            }
        }

        struct
        {
            uint64_t waits = 0, passes = 0, skipped = 0, ready = 0, none = 0;
        } g_stats;

        uint32_t word(const uint8_t *ram, uint32_t address)
        {
            uint32_t v;
            std::memcpy(&v, ram + (address & 0x1ffffffu), 4);
            return v;
        }

        // The cycles the wait can move on by now: whole passes, before the next event and short of the least time.
        uint64_t skippable(const uint8_t *ram, R5900Context *ctx, Runtime *rt, uint64_t now, uint64_t pass)
        {
            const uint64_t next = bozo::port::kernel(rt).nextEvent();
            if (next == ~0ull || next <= now + 4 * pass)
                return 0;
            float leastF, rateF;
            const uint32_t least = ctx->fu[20], rateBits = word(ram, kClockRate);
            std::memcpy(&leastF, &least, 4);
            std::memcpy(&rateF, &rateBits, 4);
            if (!std::isfinite(leastF) || !std::isfinite(rateF) || leastF <= 0 || rateF <= 0)
                return 0;
            const uint32_t count = static_cast<uint32_t>(now), start = word(ram, kFrameStart);
            if (count < start)
                return 0; // Count went round: the pass by pass loop takes it
            const double elapsed = count - start, target = static_cast<double>(leastF) * rateF;
            // Short of the least time by a few passes and well over float rounding (the game's sum is in floats).
            const double room = target * (1.0 - 1e-4) - 4.0 * static_cast<double>(pass) - 256.0 - elapsed;
            if (room <= 0)
                return 0;
            uint64_t cycles = static_cast<uint64_t>(room);
            if (static_cast<uint64_t>(count) + cycles + 8 * pass >= (1ull << 31) + start && start < (1u << 31))
                return 0; // near Count's sign: the pass by pass loop takes it
            if (static_cast<uint64_t>(count) + cycles + 8 * pass >= (1ull << 32))
                return 0;
            cycles = std::min(cycles, next - now - 4 * pass);
            if (!g_host.known || now < g_host.frame)
                return 0;
            const uint64_t advance = std::max(g_host.frame + g_host.field + 1, g_host.stall + g_host.field / 4);
            if (advance <= now)
                return 0; // (no sound: the advance is never made)
            cycles = std::min(cycles, advance - 1 - now);
            return cycles / pass * pass;
        }

        void rotateThreadReadyQueue(uint8_t *ram, R5900Context *ctx, Runtime *rt)
        {
            const uint32_t ra = ctx->r[31].uw[0];
            ctx->pc = ra;
            const int32_t self = bozo::port::currentThread(rt);
            ctx->r[2].sd[0] = static_cast<int32_t>(bozo::port::rotateReadyQueue(rt, ctx->r[4].uw[0]));
            // The kernel's switch after a rotation is taken even when the thread it picks next is the same one again (alone
            // ready at its priority, none above): then the wait gives way to no one.
            const bool gave = bozo::port::transfer(rt, ctx);
            if (ra != kYieldReturn || (gave && bozo::port::kernel(rt).best() != self))
                return;
            static const bool skip = std::getenv("COD5_WAIT_LOOP") == nullptr;
            const uint32_t sp = ctx->r[29].uw[0];
            if (!skip || word(ram, sp + 0x30u) != kLimiterReturn)
                return;
            const int32_t thread = self;
            const uint64_t now = bozo::port::now(rt);
            ++g_stats.passes;
            const bool same = g_pass.thread == thread && g_pass.sp == sp && g_pass.least == ctx->fu[20] && now > g_pass.last;
            const uint64_t delta = same ? now - g_pass.last : 0;
            if (!same || delta > 100000)
            {
                ++g_stats.waits; // a wait's first pass (or another thread's)
                static const bool trace = std::getenv("COD5_TRACE_WAIT") != nullptr;
                if (trace && g_stats.waits % 600 == 0)
                    std::printf("[cod5:wait] %llu waits: %llu passes run, %llu skipped (pass %llu cycles; %llu refused: no switch or a timer poll, %llu: no room)\n",
                                static_cast<unsigned long long>(g_stats.waits), static_cast<unsigned long long>(g_stats.passes),
                                static_cast<unsigned long long>(g_stats.skipped), static_cast<unsigned long long>(g_pass.delta), static_cast<unsigned long long>(g_stats.ready),
                                static_cast<unsigned long long>(g_stats.none));
                if (trace && g_stats.waits % 600 == 0)
                    std::fflush(stdout);
                g_pass = {thread, sp, ctx->fu[20], now, 0};
                return;
            }
            g_pass.last = now;
            if (delta != g_pass.delta)
            {
                g_pass.delta = delta;
                return;
            }
            if (!gave || bozo::port::dispatcher(rt).timerPending() != 0)
            {
                ++g_stats.ready;
                return; // (no switch asked: the kernel's state is not the one measured); T0's poll cycles a checkpoint takes
            }
            const uint64_t cycles = skippable(ram, ctx, rt, now, delta);
            if (cycles == 0)
            {
                ++g_stats.none;
                return;
            }
            static const bool realTime = bozo::port::realTime(rt);
            if (realTime)
                holdToHost(now, now + cycles);
            bozo::port::accountCycles(rt, ctx, cycles);
            g_pass.last = now + cycles;
            g_stats.skipped += cycles / delta;
        }
    } // namespace

    void waitFrameEnd(Runtime *rt)
    {
        g_host.known = true;
        g_host.frame = bozo::port::now(rt);
        g_host.field = bozo::port::kernel(rt).field();
    }

    void waitAudioAdvance(uint64_t cycle)
    {
        if (g_host.known && cycle > g_host.frame + g_host.field)
            g_host.stall = cycle;
    }

    void installWait(bozo::port::Registry &r)
    {
        r.registerFunction(0x436610, rotateThreadReadyQueue); // RotateThreadReadyQueue (a literal: tools/cod5_overrides_list.py reads it)
    }
} // namespace cod5

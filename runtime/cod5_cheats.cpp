// Test cheats, off unless asked for.
//
// COD5_CHEATS=<name>[,...]: the game's own developer cheats, switched on each frame. Asura's developer console
// (compiled in, not reachable on a retail PS2) toggles them as bytes of the profile options at 0x52e200 (a static
// global): + 0xe88 "God mode" (the damage functions 0x340a.. and 0x342d.. return early while it is set), + 0xe89 "God
// mode for friendlies", + 0xe8a "Infinate Ammo" (sic). Found from the console's UTF-16 texts at 0x4c4d28.. and the
// toggles that print them (0x318.., cod5_028). Names: god, friends, ammo.
//
// COD5_CONSOLE=<frame>:<command>[,...]: one of the developer console's commands, run at the end of that frame. Each is
// a function of the game's taking one argument (non-zero: print its help) that does what the console would; they are
// found by their help texts (UTF-16 at 0x4c3390..: "Set the objective system as mission success" ...). They run at
// Asura's end of frame (the port's override of 0x259618, cod5_gs.cpp), before it, on a copy of the game thread's
// context (BozoEngine kernel.md section 3b: guest code on an override's own context; a call inside that blocks
// faults). Commands: MissionSuccess (checked: level 1 ends, "Mission Successful", the save and "Continue to next
// level"), and, not checked yet, MissionCutscene (skip to the end of mission cutscene), Checkpoint (a checkpoint save),
// Respawn, Restart. (FlyCam, 0x317ad0, changes nothing seen: it is left out.)
//
// COD5_POKE=<frame>:<addr>=<value>[,...]: a 32-bit word of the game's RAM written at the end of that frame. The value
// is hex, or a float with an f in front (f-445.5). The address may follow pointers: 5980c0>70>14 is the word at
// [[0x5980c0] + 0x70] + 0x14.
#include "cod5_cheats.h"
#include "cod5_functions.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace cod5::cheats
{
    namespace
    {
        constexpr uint32_t kRam = 32u << 20;

        uint32_t read32(const uint8_t *ram, uint32_t a)
        {
            uint32_t v;
            std::memcpy(&v, ram + (a & (kRam - 4)), 4);
            return v;
        }

        // "5980c0>70>14": the first number an address, each one after it an offset from the word read there.
        // 0 when a pointer on the way is null or outside RAM.
        uint32_t resolve(const uint8_t *ram, const std::string &path)
        {
            const char *s = path.c_str();
            char *end = nullptr;
            uint32_t a = static_cast<uint32_t>(std::strtoul(s, &end, 16));
            while (*end == '>')
            {
                const uint32_t p = read32(ram, a) & 0x1ffffffu;
                if (!p || p >= kRam)
                    return 0;
                a = p + static_cast<uint32_t>(std::strtoul(end + 1, &end, 16));
            }
            return a < kRam - 4 ? (a & ~3u) : 0;
        }

        constexpr uint32_t kProfileOptions = 0x52e200u;

        struct Cheat
        {
            const char *name;
            uint32_t offset;
        };
        constexpr Cheat kCheats[] = {{"god", 0xe88u}, {"friends", 0xe89u}, {"ammo", 0xe8au}};

        // The bytes COD5_CHEATS asks for.
        std::vector<uint32_t> cheats()
        {
            std::vector<uint32_t> out;
            const char *e = std::getenv("COD5_CHEATS");
            if (!e)
                return out;
            const std::string all = std::string(",") + e + ",";
            for (const Cheat &c : kCheats)
                if (all.find(std::string(",") + c.name + ",") != std::string::npos)
                {
                    out.push_back(kProfileOptions + c.offset);
                    std::printf("[cod5:cheats] %s on\n", c.name);
                }
            return out;
        }

        struct Command
        {
            const char *name;
            void (*run)(uint8_t *, R5900Context *, Runtime *);
        };
        const Command kCommands[] = {
            {"Restart", func_0x3169b0},        {"Respawn", func_0x316ef8},
            {"Checkpoint", func_0x316f40},     {"MissionSuccess", func_0x3171f8},
            {"MissionCutscene", func_0x317690},
        };

        struct Queued
        {
            uint64_t frame;
            const Command *command;
        };

        std::vector<Queued> queued()
        {
            std::vector<Queued> out;
            const char *e = std::getenv("COD5_CONSOLE");
            if (!e)
                return out;
            std::string all = e;
            for (size_t at = 0; at < all.size();)
            {
                size_t comma = all.find(',', at);
                if (comma == std::string::npos)
                    comma = all.size();
                const std::string one = all.substr(at, comma - at);
                at = comma + 1;
                const size_t colon = one.find(':');
                if (colon == std::string::npos)
                    continue;
                const std::string name = one.substr(colon + 1);
                const Command *found = nullptr;
                for (const Command &c : kCommands)
                    if (name == c.name)
                        found = &c;
                if (!found)
                {
                    std::fprintf(stderr, "[cod5:console] unknown command %s\n", name.c_str());
                    continue;
                }
                out.push_back({std::strtoull(one.c_str(), nullptr, 10), found});
            }
            return out;
        }

        uint64_t g_frame = 0; // the frame apply() saw last

        struct Poke
        {
            uint64_t frame;
            std::string address;
            uint32_t value;
        };

        std::vector<Poke> pokes()
        {
            std::vector<Poke> out;
            const char *e = std::getenv("COD5_POKE");
            if (!e)
                return out;
            std::string all = e;
            for (size_t at = 0; at < all.size();)
            {
                size_t comma = all.find(',', at);
                if (comma == std::string::npos)
                    comma = all.size();
                const std::string one = all.substr(at, comma - at);
                at = comma + 1;
                const size_t colon = one.find(':'), eq = one.find('=');
                if (colon == std::string::npos || eq == std::string::npos || eq < colon)
                    continue;
                Poke p;
                p.frame = std::strtoull(one.c_str(), nullptr, 10);
                p.address = one.substr(colon + 1, eq - colon - 1);
                const std::string v = one.substr(eq + 1);
                if (!v.empty() && v[0] == 'f')
                {
                    const float f = std::strtof(v.c_str() + 1, nullptr);
                    std::memcpy(&p.value, &f, 4);
                }
                else
                    p.value = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 16));
                out.push_back(p);
            }
            return out;
        }
    }

    namespace
    {
        std::atomic<bool> g_toggles[kToggles];
        std::atomic<bool> g_clear[kToggles];
        std::atomic<bool> g_complete{false};
    }

    bool toggle(int which) { return which >= 0 && which < kToggles && g_toggles[which].load(); }

    void setToggle(int which, bool on)
    {
        if (which < 0 || which >= kToggles)
            return;
        g_toggles[which] = on;
        if (!on)
            g_clear[which] = true;
        std::printf("[cod5:cheats] %s %s (menu)\n", kCheats[which].name, on ? "on" : "off");
    }

    void completeMission() { g_complete = true; }

    void endFrame(uint8_t *ram, R5900Context *ctx, Runtime *rt)
    {
        if (g_complete.exchange(false))
            for (const Command &c : kCommands)
                if (std::strcmp(c.name, "MissionSuccess") == 0)
                {
                    R5900Context copy = *ctx;
                    copy.r[4].ud[0] = 0;
                    copy.r[31].ud[0] = ctx->pc;
                    c.run(ram, &copy, rt);
                    std::printf("[cod5:console] frame %llu MissionSuccess (menu) -> %u\n", (unsigned long long)(g_frame + 1),
                                copy.r[2].uw[0]);
                }
        static const std::vector<Queued> list = queued();
        for (const Queued &q : list)
            if (q.frame == g_frame + 1)
            {
                R5900Context copy = *ctx;
                copy.r[4].ud[0] = 0;          // a0: run it (not its help)
                copy.r[31].ud[0] = ctx->pc;   // ra: back here (the copy is dropped)
                q.command->run(ram, &copy, rt);
                std::printf("[cod5:console] frame %llu %s -> %u\n", (unsigned long long)(g_frame + 1), q.command->name,
                            copy.r[2].uw[0]);
            }
    }

    void apply(uint8_t *ram, uint64_t frame)
    {
        g_frame = frame;
        static const std::vector<uint32_t> on = cheats();
        for (const uint32_t a : on)
            ram[a] = 1;
        for (int k = 0; k < kToggles; ++k)
        {
            const uint32_t a = kProfileOptions + kCheats[k].offset;
            if (g_toggles[k].load())
                ram[a] = 1;
            else if (g_clear[k].exchange(false) && std::find(on.begin(), on.end(), a) == on.end())
                ram[a] = 0;
        }
        static const std::vector<Poke> list = pokes();
        for (const Poke &p : list)
            if (p.frame == frame)
                if (const uint32_t a = resolve(ram, p.address))
                {
                    std::memcpy(ram + a, &p.value, 4);
                    std::printf("[cod5:poke] frame %llu %06x = %08x\n", (unsigned long long)frame, a, p.value);
                }
    }
}

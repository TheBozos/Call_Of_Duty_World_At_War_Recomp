// Call of Duty: World at War on BozoEngine: the headless runner (cod5-headless) and the window (codwaw).
// The headless runner prints what is not native yet: the end reason, unknown device accesses by site, library calls by
// name (COD5_CALL_STATS=1). Each stop is the next thing to name or answer.
#include "bozo/app/frame_pacer.h"
#if defined(__linux__)
#include <unistd.h>
#endif
#include "bozo/audio/wav.h"
#include "bozo/ee/dispatcher.h"
#include "bozo/host/free_host.h"
#include "bozo/port.h"
#include "cod5_cheats.h"
#include "cod5_crash.h"
#include "cod5_gs.h"
#include "cod5_menu.h"
#include "cod5_functions.h"
#include "cod5_vu1.h"
#include "cod5_port.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <string>
#include <vector>
#ifdef COD5_WITH_WINDOW
#include "bozo/app/app.h"
#include "bozo/app/audio_device.h"
#include "bozo/app/device_pad.h"
#include "bozo/app/window.h"
#include "bozo/app/input_bindings.h"
#include "bozo/app/video_settings.h"
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_video.h>
#include <cmath>
#include <mutex>
#include <SDL3/SDL_scancode.h>
#include <SDL3/SDL_keyboard.h>

namespace
{
    // The keyboard and mouse as a PC shooter's, written to input.ini the first time (the file is the player's after).
    // The game's own hints name its buttons (ENVS/SP/*.PS2: icons 0xe801..0xe814): Cross jump / mantle, Circle duck
    // (hold: prone), Square reload / use, Triangle change weapon, L1 aim down the sights, R1 shoot, L2 smoke grenade,
    // R2 frag grenade (hold: cook), L3 run, R3 melee. The movement keys push the left stick only (the D-pad stays on the
    // arrows, for the menus). The mouse aims directly (MouseAim below), held by the window.
    void shooterControls()
    {
        namespace in = bozo::app::input;
        if (std::filesystem::exists(in::configPath()))
            return;
        in::Config &c = in::config(); // the defaults (the gamepads' bindings are kept)
        {
            std::lock_guard<std::mutex> lock(in::configMutex());
            in::Profile &p = c.players[0];
            for (auto &bindings : p.actions)
                bindings.erase(std::remove_if(bindings.begin(), bindings.end(),
                                              [](const in::Binding &b)
                                              {
                                                  return b.source == in::Source::Key || b.source == in::Source::MouseButton ||
                                                         b.source == in::Source::MouseWheel || b.source == in::Source::MouseMove;
                                              }),
                               bindings.end());
            auto key = [&](int action, int code) { p.actions[action].push_back({in::Source::Key, code, 1}); };
            auto button = [&](int action, int code) { p.actions[action].push_back({in::Source::MouseButton, code, 1}); };
            key(in::LeftStickUp, SDL_SCANCODE_W);
            key(in::LeftStickDown, SDL_SCANCODE_S);
            key(in::LeftStickLeft, SDL_SCANCODE_A);
            key(in::LeftStickRight, SDL_SCANCODE_D);
            key(in::Up, SDL_SCANCODE_UP);
            key(in::Down, SDL_SCANCODE_DOWN);
            key(in::Left, SDL_SCANCODE_LEFT);
            key(in::Right, SDL_SCANCODE_RIGHT);
            button(in::R1, SDL_BUTTON_LEFT);    // shoot
            button(in::L1, SDL_BUTTON_RIGHT);   // aim down the sights
            button(in::R3, SDL_BUTTON_MIDDLE);  // melee
            key(in::R3, SDL_SCANCODE_V);
            key(in::Cross, SDL_SCANCODE_SPACE); // jump, mantle; select in the menus
            key(in::Circle, SDL_SCANCODE_C);    // duck (hold: prone)
            key(in::Circle, SDL_SCANCODE_LCTRL);
            key(in::Square, SDL_SCANCODE_R);    // reload
            key(in::Square, SDL_SCANCODE_F);    // use
            key(in::Triangle, SDL_SCANCODE_1);  // change weapon
            key(in::Triangle, SDL_SCANCODE_2);
            key(in::Triangle, SDL_SCANCODE_BACKSPACE); // back in the menus
            p.actions[in::Triangle].push_back({in::Source::MouseWheel, 0, 1});
            p.actions[in::Triangle].push_back({in::Source::MouseWheel, 0, -1});
            key(in::R2, SDL_SCANCODE_G);        // frag grenade (hold: cook)
            key(in::L2, SDL_SCANCODE_Q);        // smoke grenade
            key(in::L3, SDL_SCANCODE_LSHIFT);   // run
            key(in::Start, SDL_SCANCODE_RETURN); // "Press START", pause
            key(in::Start, SDL_SCANCODE_ESCAPE);
            key(in::Select, SDL_SCANCODE_TAB);
            key(in::FastForward, SDL_SCANCODE_GRAVE);
            c.mouse.capture = true;
        }
        in::save();
        std::printf("[cod5] keyboard and mouse: a shooter's controls written to %s\n", in::configPath().c_str());
    }

    // The mouse aims as on a PC: its motion turns the player's view directly instead of pushing the right stick (whose
    // turn is a rate with the game's acceleration). The view's angles: the object [0x5980c0], pitch at + 0x10 and yaw at
    // + 0x14, radians. Found by RAM diffs of runs turning right, left and up from the same state; a yaw written there
    // between frames turns the view at once and stays. Pitch: the stick holds it to -1.3 .. 1.3 (down .. up); yaw grows
    // to the right. Motion counts only while the window holds the mouse (relative mode: captured, no settings window).
    // input.ini's [mouse] sensitivity scales it, invert_y flips it. COD5_MOUSE_AIM=0: off.
    class MouseAim
    {
    public:
        static constexpr uint32_t kViewPointer = 0x5980c0;
        static constexpr uint32_t kControlBlocked = 0x4d8f38;
        static constexpr float kRadiansPerPixel = 0.0022f; // ~0.126 degrees a count (a PC shooter's at sensitivity 1)
        static constexpr float kPitchLimit = 1.3f;

        static MouseAim &instance()
        {
            static MouseAim aim;
            return aim;
        }
        // Game thread, each frame end: the motion so far onto the view.
        void apply(uint8_t *ram)
        {
            static const bool off = std::getenv("COD5_MOUSE_AIM") && std::getenv("COD5_MOUSE_AIM")[0] == '0';
            if (off)
                return;
            if (!watching_)
            {
                // The window's thread made SDL ready before the game started.
                watching_ = SDL_AddEventWatch(&MouseAim::watch, this);
                return;
            }
            float dx, dy;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                dx = dx_;
                dy = dy_;
                dx_ = dy_ = 0;
            }
            if (dx == 0 && dy == 0)
                return;
            // The player's control is off (the word at 0x4d8f38: 1 through the opening cutscene and while paused, 0 in
            // play; found by RAM diffs of a paused run): the motion is dropped, as the stick would be.
            uint32_t blocked;
            std::memcpy(&blocked, ram + kControlBlocked, 4);
            if (blocked)
                return;
            uint32_t object;
            std::memcpy(&object, ram + kViewPointer, 4);
            object &= 0x1fffffcu;
            if (!object || object >= 0x2000000u - 0x18u)
                return;
            float sensitivity = 1.0f;
            bool invert = false;
            {
                namespace in = bozo::app::input;
                in::Config &c = in::config();
                std::lock_guard<std::mutex> lock(in::configMutex());
                sensitivity = c.mouse.sensitivity;
                invert = c.mouse.invertY;
            }
            float pitch, yaw;
            std::memcpy(&pitch, ram + object + 0x10, 4);
            std::memcpy(&yaw, ram + object + 0x14, 4);
            if (!std::isfinite(pitch) || !std::isfinite(yaw) || std::fabs(pitch) > 2.0f || std::fabs(yaw) > 100.0f)
                return; // not a view (no level loaded)
            const float k = kRadiansPerPixel * sensitivity;
            yaw += dx * k;
            pitch += (invert ? dy : -dy) * k;
            pitch = std::clamp(pitch, -kPitchLimit, kPitchLimit);
            constexpr float kPi = 3.14159265f;
            while (yaw > kPi)
                yaw -= 2 * kPi;
            while (yaw <= -kPi)
                yaw += 2 * kPi;
            std::memcpy(ram + object + 0x10, &pitch, 4);
            std::memcpy(ram + object + 0x14, &yaw, 4);
        }

    private:
        static bool SDLCALL watch(void *self, SDL_Event *event)
        {
            if (event->type != SDL_EVENT_MOUSE_MOTION)
                return true;
            SDL_Window *window = SDL_GetWindowFromID(event->motion.windowID);
            if (!window || !SDL_GetWindowRelativeMouseMode(window))
                return true;
            auto *aim = static_cast<MouseAim *>(self);
            std::lock_guard<std::mutex> lock(aim->mutex_);
            aim->dx_ += event->motion.xrel;
            aim->dy_ += event->motion.yrel;
            return true;
        }

        std::mutex mutex_;
        float dx_ = 0, dy_ = 0;
        bool watching_ = false;
    };

    // The hints' button icons as the keys that press those buttons. The game's texts (ENVS/SP/*.PS2, UTF-16) draw a
    // button as a character 0xe801..0xe814 followed by spaces that keep its width ("Press <0xe801>   to jump"). About once
    // a second the loaded texts are searched for them and each is written over, in place, with the name of the first key
    // or mouse button input.ini binds to that button ("Press Spc to jump"): the name takes the icon and its spaces but
    // the last, shortened when it does not fit, and the rest of the text moves up. An icon with no room for any name
    // (at the end of a text: "Continue" and the Cross icon) stays. COD5_KEY_HINTS=0: the PS2 icons.
    class KeyHints
    {
    public:
        void apply(uint8_t *ram)
        {
            static const bool off = [] { const char *v = std::getenv("COD5_KEY_HINTS"); return v && v[0] == '0'; }();
            if (off || frames_++ % 60 != 0)
                return;
            constexpr uint32_t kRam = 32u << 20;
            uint32_t rewritten = 0;
            for (uint32_t a = 0x100000; a + 4 < kRam;)
            {
                const void *found = std::memchr(ram + a + 1, 0xe8, kRam - a - 1);
                if (!found)
                    break;
                const uint32_t hi = static_cast<uint32_t>(static_cast<const uint8_t *>(found) - ram);
                a = hi + 1;
                const uint32_t at = hi - 1;
                if (at & 1)
                    continue;
                const int action = button(0xe800u | ram[at]);
                if (action < 0 || at < 4)
                    continue;
                const uint16_t before = read16(ram, at - 2);
                if (before != 0x20 && before != 0)
                    continue;
                uint32_t spaces = 0;
                while (spaces < 8 && at + 2 + spaces * 2 + 1 < kRam && read16(ram, at + 2 + spaces * 2) == 0x20)
                    ++spaces;
                const uint16_t after = read16(ram, at + 2 + spaces * 2);
                if (!spaces && after != 0)
                    continue;
                if (after != 0 && (after < 0x20 || after > 0x7e)) // text follows (the hints' own words)
                    continue;
                const uint32_t room = std::max<uint32_t>(1u, spaces); // the icon and its spaces, the last one kept
                const std::string name = label(action, room);
                if (name.empty())
                    continue;
                for (uint32_t k = 0; k < name.size(); ++k)
                    write16(ram, at + k * 2, static_cast<uint8_t>(name[k]));
                // The rest of the text moved up to one space after the name (the text only gets shorter: its end is
                // zeroed), so no gap is left where the icon was wider than the name.
                const uint32_t from = at + 2 + spaces * 2, to = at + static_cast<uint32_t>(name.size()) * 2 + (spaces ? 2u : 0u);
                if (spaces)
                    write16(ram, to - 2, 0x20);
                uint32_t end = from;
                while (end + 1 < kRam && read16(ram, end) != 0)
                    end += 2;
                if (to < from)
                {
                    std::memmove(ram + to, ram + from, end - from);
                    std::memset(ram + to + (end - from), 0, from - to);
                }
                ++rewritten;
            }
            if (rewritten && !reported_)
            {
                reported_ = true;
                std::printf("[cod5] hints: %u button icons shown as keys\n", rewritten);
            }
        }

    private:
        static uint16_t read16(const uint8_t *ram, uint32_t a) { return static_cast<uint16_t>(ram[a] | ram[a + 1] << 8); }
        static void write16(uint8_t *ram, uint32_t a, uint16_t v)
        {
            ram[a] = static_cast<uint8_t>(v);
            ram[a + 1] = static_cast<uint8_t>(v >> 8);
        }
        // The icon's button (docs/RECOMP_NOTES.md: Keyboard and mouse), -1 for the others.
        static int button(uint32_t icon)
        {
            namespace in = bozo::app::input;
            switch (icon)
            {
            case 0xe801: return in::Cross;
            case 0xe802: return in::Circle;
            case 0xe803: return in::Square;
            case 0xe804: return in::Triangle;
            case 0xe809: return in::L1;
            case 0xe810: return in::L2;
            case 0xe811: return in::L3;
            case 0xe812: return in::R1;
            case 0xe813: return in::R2;
            case 0xe814: return in::R3;
            default: return -1;
            }
        }
        // The first key or mouse button player 1 has on the action, in at most `room` characters (its short form, or
        // the next binding's, when the name does not fit; empty when none does).
        static std::string label(int action, uint32_t room)
        {
            namespace in = bozo::app::input;
            std::vector<std::pair<std::string, std::string>> names; // (name, short name)
            in::Config &config = in::config(); // (loads it under the lock itself)
            {
                std::lock_guard<std::mutex> lock(in::configMutex());
                for (const in::Binding &b : config.players[0].actions[action])
                {
                    if (b.source == in::Source::MouseButton)
                        names.push_back(b.code == SDL_BUTTON_LEFT    ? std::pair<std::string, std::string>{"LMB", "LMB"}
                                        : b.code == SDL_BUTTON_RIGHT ? std::pair<std::string, std::string>{"RMB", "RMB"}
                                        : b.code == SDL_BUTTON_MIDDLE ? std::pair<std::string, std::string>{"MMB", "MMB"}
                                                                      : std::pair<std::string, std::string>{"M" + std::to_string(b.code), "M"});
                    else if (b.source == in::Source::Key)
                    {
                        std::string n = SDL_GetScancodeName(static_cast<SDL_Scancode>(b.code));
                        for (const char *side : {"Left ", "Right "})
                            if (n.rfind(side, 0) == 0)
                                n.erase(0, std::strlen(side));
                        if (n == "Return")
                            n = "Enter";
                        const std::string s = n == "Space" ? "Spc" : n == "Shift" ? "Shf" : n == "Enter" ? "Ent" : n.substr(0, 3);
                        names.push_back({n, s});
                    }
                    else if (b.source == in::Source::MouseWheel)
                        names.push_back({"Wheel", "Whl"});
                }
            }
            for (const auto &[name, brief] : names) // the full name where it fits, else the next binding's
                if (!name.empty() && name.size() <= room)
                    return name;
            for (const auto &[name, brief] : names)
                if (!brief.empty() && brief.size() <= room)
                    return brief;
            return {}; // (none fits: the icon stays, rather than a name cut short)
        }

        uint64_t frames_ = 0;
        bool reported_ = false;
    };
}
#endif

int main(int argc, char **argv)
{
#if defined(COD5_WITH_WINDOW) && defined(__linux__)
    // WSL: its X server has no DRI3, so Mesa draws on the CPU (llvmpipe) unless told to use the GPU through Direct3D 12
    // (/dev/dxg). llvmpipe also left black wedges in level 6's sky. A GALLIUM_DRIVER of the player's own is kept.
    if (access("/dev/dxg", F_OK) == 0)
        setenv("GALLIUM_DRIVER", "d3d12", 0);
#endif
    cod5::installCrashTrace();
    bozo::host::FreeOptions options;
    options.framePeriodCycles = 294912000 / 60;
    bool window = false;
#ifdef COD5_WITH_WINDOW
    window = true;
    bozo::app::setIdentity({"Call of Duty: World at War", "Call_Of_Duty_World_At_War_Recomp", "cod5-recomp", "SLUS_217.46"});
    bozo::app::WindowOptions windowOptions;
    windowOptions.title = "Call of Duty: World at War - BozoEngine";
    windowOptions.width = 960;
    windowOptions.height = 720;
#endif
    options.elf = COD5_DEFAULT_ELF;
    options.iso = COD5_DEFAULT_ISO;
    options.symbolMap = COD5_SYMBOL_MAP;
    options.frames = window ? 0 : 600;
    options.printGameOutput = true;
    // The IOP modules advance while no frame ends (a boot that waits on an RPC server before its first frame).
    options.advanceLibrariesWhileStalled = true;
    std::string wav, dumpRam;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--frames" && i + 1 < argc)
            options.frames = std::stoul(argv[++i]);
        else if (a == "--pad-script" && i + 1 < argc)
            options.padScript = argv[++i];
        else if (a == "--card-dir" && i + 1 < argc)
            options.cardDir = argv[++i];
        else if (a == "--elf" && i + 1 < argc)
            options.elf = argv[++i];
        else if (a == "--iso" && i + 1 < argc)
            options.iso = argv[++i];
        else if (a == "--wav" && i + 1 < argc)
            wav = argv[++i];
        else if (a == "--headless")
            window = false;
        else if (a == "--profile-io")
            options.profileIo = true;
        else if (a == "--quiet")
            options.printGameOutput = false;
        else if (a == "--mute")
            options.sound = false;
        else if (a == "--dump-ram" && i + 1 < argc)
            dumpRam = argv[++i];
        else if (a == "--load-state" && i + 1 < argc)
            options.loadState = argv[++i];
        else if (a == "--save-state" && i + 1 < argc)
            options.saveState = argv[++i];
        else if (a == "--save-state-at" && i + 1 < argc)
            options.saveStateFrame = std::stoul(argv[++i]);
#ifdef COD5_WITH_WINDOW
        else if (a == "--no-vsync")
            windowOptions.vsync = false;
        else if (a == "--hidden") // no window on the desktop and no sound: captures from the offscreen picture
            windowOptions.hidden = true;
        else if (a == "--fullscreen")
            windowOptions.fullscreen = true;
        else if (a == "--capture-dir" && i + 1 < argc)
            windowOptions.captureDir = argv[++i];
        else if (a == "--capture-frame" && i + 1 < argc)
            windowOptions.captureFrames.push_back(std::stoull(argv[++i]));
#endif
        else
        {
            std::fprintf(stderr, "Usage: codwaw [--frames N] [--headless] [--elf FILE] [--iso FILE] [--card-dir DIR]\n"
                                 "             [--pad-script FILE] [--wav FILE] [--profile-io] [--quiet] [--mute]\n"
                                 "             [--dump-ram FILE] [--load-state FILE] [--save-state FILE --save-state-at N]\n"
                                 "             [--fullscreen] [--no-vsync] [--hidden] [--capture-dir DIR --capture-frame N]\n");
            return a == "--help" ? 0 : 2;
        }
    }
    options.realTime = window;
    options.gameTag = "SLUS-21746"; // a save state loads only into this game
    bozo::host::FreeHost host(options);
    bozo::ee::Dispatcher d(host);
    cod5::installAudio(host.libraries(), d.runtime().memory.ram());
    d.setFunctions(cod5_function_table, cod5_function_count, cod5_resume_table, cod5_resume_count);
    bozo::port::Registry registry;
    cod5::install(d.runtime(), registry, host.libraries());
    cod5::installState(*host.stateSections());
    std::string error;
    if (!host.setUp(d, cod5_external_table, cod5_external_count, &registry, error))
    {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 2;
    }

    bozo::app::FramePacer pacer;
    pacer.setPaced(window);
    // COD5_THREADS_AT=<frame>: every thread's state and pc at that frame (where a loop spins).
    const uint64_t threadsAt = std::getenv("COD5_THREADS_AT") ? std::strtoull(std::getenv("COD5_THREADS_AT"), nullptr, 0) : 0;
    host.onFrame = [&](uint64_t f, const R5900Context *ctx)
    {
        if (threadsAt && f == threadsAt)
            for (const auto &[id, t] : d.kernel().threads())
                std::printf("[cod5:threads] %d state=%u wait=%u object=%u entry=%x pc=%x %s\n", id, unsigned(t->state),
                            t->waitReason, t->waitObject, t->entry, t->frames.empty() ? 0 : t->frames.front()->ctx.pc,
                            host.functionAt(t->frames.empty() ? 0 : t->frames.front()->ctx.pc).c_str());
#ifdef COD5_WITH_WINDOW
        if (window && !windowOptions.hidden && options.padScript.empty())
            MouseAim::instance().apply(d.runtime().memory.ram());
        // (in a hidden window only when asked, COD5_KEY_HINTS=1: captures keep the game's own texts)
        static const bool hintsHidden = [] { const char *v = std::getenv("COD5_KEY_HINTS"); return v && v[0] == '1'; }();
        if (window && (!windowOptions.hidden || hintsHidden))
        {
            static KeyHints hints;
            hints.apply(d.runtime().memory.ram());
        }
#endif
        cod5::cheats::apply(d.runtime().memory.ram(), f);
        cod5::menu::frame(d.runtime().memory.ram(), window, f);
        // COD5_WATCH=<addr>[,<addr>...]: a 32-bit word of the game's RAM each, logged when it changes (at frame ends).
        static const std::vector<uint32_t> watch = []
        {
            std::vector<uint32_t> out;
            if (const char *s = std::getenv("COD5_WATCH"))
                for (char *end = nullptr; *s; s = *end ? end + 1 : end)
                    out.push_back(static_cast<uint32_t>(std::strtoul(s, &end, 16)) & 0x1fffffcu);
            return out;
        }();
        if (!watch.empty())
        {
            static std::vector<uint32_t> last(watch.size(), 0xdeadbeefu);
            const uint8_t *ram = d.runtime().memory.ram();
            for (size_t k = 0; k < watch.size(); ++k)
            {
                uint32_t v;
                std::memcpy(&v, ram + watch[k], 4);
                if (v != last[k])
                    std::printf("[cod5:watch] frame %llu %06x = %08x\n", (unsigned long long)f, watch[k], v);
                last[k] = v;
            }
        }
        pacer.frameEnd();
        if (f % 60 == 0)
            std::printf("[cod5] frame=%llu pc=%x cycles=%llu\n", (unsigned long long)f, ctx->pc,
                        (unsigned long long)d.now());
    };
    bozo::audio::WavWriter recording;
    if (!wav.empty() && !recording.open(wav))
    {
        std::fprintf(stderr, "cannot open WAV %s\n", wav.c_str());
        return 2;
    }
#ifdef COD5_WITH_WINDOW
    bozo::app::DevicePad devices;
    bozo::app::AudioOptions audioOptions;
    bozo::app::AudioDevice audio(audioOptions);
    if (window && options.padScript.empty())
    {
        host.libraries().pad.input = &devices;
        if (!windowOptions.hidden)
            cod5::menu::installMouse(&devices);
    }
#endif
    // The port's options in the game's menus (cod5_menu.cpp): the fonts read from the disc, the pad wrapped, the video
    // settings' rows in a shown window, and Quit Game.
    {
        cod5::menu::Host menuHost;
        menuHost.quit = [&] { host.requestStop(); };
#ifdef COD5_WITH_WINDOW
        menuHost.video = window;
        if (window && !windowOptions.hidden && bozo::app::configured())
            menuHost.settings = (bozo::app::userDirectory() / "cod5.ini").string();
#endif
        cod5::menu::install(&d.runtime(), std::move(menuHost));
        cod5::menu::installPad(host.libraries().pad);
    }
    host.onAudio = [&](uint64_t, const int16_t *pcm, size_t count)
    {
        if (recording.isOpen())
            recording.write(pcm, count);
#ifdef COD5_WITH_WINDOW
        if (window && !windowOptions.hidden)
            audio.push(pcm, count);
#endif
    };
    auto run = [&]()
    {
#ifdef COD5_WITH_WINDOW
        if (window && !windowOptions.hidden)
            audio.open();
#endif
        uint64_t frames = 0;
        try
        {
            frames = host.run();
        }
        catch (const std::exception &e)
        {
            cod5::gs::shutdown();
            std::fprintf(stderr, "[cod5] native failure: %s\n", e.what());
            return 1;
        }
        cod5::gs::shutdown();
        if (const char *vu1 = std::getenv("COD5_DUMP_VU1"))
            cod5::vu1::dumpMemory(vu1);
        if (!dumpRam.empty())
            if (FILE *f = std::fopen(dumpRam.c_str(), "wb"))
            {
                std::fwrite(d.runtime().memory.ram(), 1, bozo::kFlatBytes, f); // RAM, then the scratchpad and VU0 data memory
                std::fclose(f);
            }
        std::printf("[cod5] frames=%llu end=%s\n", (unsigned long long)frames, host.endReason().c_str());
        const auto &stats = host.stats();
        std::printf("[cod5] compatibility: %llu register accesses, %llu unknown; %llu native VU0 calls\n",
                    (unsigned long long)stats.ioAccesses, (unsigned long long)stats.ioUnknown,
                    (unsigned long long)stats.vu0Calls);
        std::printf("[cod5] calls: %llu kernel, %llu library, %llu port overrides\n",
                    (unsigned long long)stats.kernelCalls, (unsigned long long)stats.libraryCalls,
                    (unsigned long long)stats.overrideCalls);
        for (const auto &[name, count] : stats.unanswered)
            std::printf("[cod5:unanswered] %10llu %s\n", (unsigned long long)count, name.c_str());
        if (std::getenv("COD5_CALL_STATS"))
        {
            std::vector<std::pair<uint64_t, std::string>> byName;
            for (const auto &[name, count] : stats.libraryByName)
                byName.emplace_back(count, name);
            std::sort(byName.rbegin(), byName.rend());
            for (const auto &[count, name] : byName)
                std::printf("[cod5:lib] %10llu %s\n", (unsigned long long)count, name.c_str());
        }
        for (const auto &[site, counts] : stats.ioSites)
            std::printf("[cod5:io] pc=%08x address=%08x reads=%llu writes=%llu %s\n", site.first, site.second,
                        (unsigned long long)counts[0], (unsigned long long)counts[1],
                        host.functionAt(site.first).c_str());
        return host.endReason().rfind("FAULT:", 0) == 0 ? 1 : 0;
    };
    int result;
#ifdef COD5_WITH_WINDOW
    if (window)
    {
        if (windowOptions.hidden && !std::getenv("PS2X_VIDEO_CONFIG"))
        {
            const std::string none = (std::filesystem::temp_directory_path() / "cod5_no_video.ini").string();
#ifdef _WIN32
            _putenv_s("PS2X_VIDEO_CONFIG", none.c_str());
#else
            setenv("PS2X_VIDEO_CONFIG", none.c_str(), 1);
#endif
        }
        // Offscreen captures follow pad scripts that count frames from boot: the movies are skipped there too.
        if (windowOptions.hidden && !std::getenv("COD5_MOVIES"))
#ifdef _WIN32
            _putenv_s("COD5_MOVIES", "0");
#else
            setenv("COD5_MOVIES", "0", 1);
#endif
        if (!windowOptions.hidden || std::getenv("COD5_WRITE_CONTROLS")) // (the variable: a hidden run writes them too)
            shooterControls();
        bozo::app::video::loadAtStartup(windowOptions.width, windowOptions.height);
        if (windowOptions.fullscreen)
            bozo::app::video::edited().mode = bozo::app::video::WindowMode::Borderless;
        windowOptions.videoSettings = true;
        bozo::app::Game game;
        game.run = run;
        game.stop = [&] { host.requestStop(); };
        game.framesEnded = [&] { return host.framesEnded(); };
        game.saveState = [&](int slot) { host.requestSave(bozo::app::stateSlotPath(slot)); };
        game.loadState = [&](int slot) { host.requestLoad(bozo::app::stateSlotPath(slot)); };
        host.onStateMessage = [](bool, const std::string &message) { bozo::app::notify(message); };
        result = bozo::app::runWindow(windowOptions, game, &devices);
    }
    else
#endif
        result = run();
    recording.close();
    return result;
}

// Call of Duty: World at War on BozoEngine: the headless runner (cod5-headless) and the window (codwaw).
// The headless runner prints what is not native yet: the end reason, unknown device accesses by site, library calls by
// name (COD5_CALL_STATS=1). Each stop is the next thing to name or answer.
#include "bozo/app/frame_pacer.h"
#include "bozo/audio/wav.h"
#include "bozo/ee/dispatcher.h"
#include "bozo/host/free_host.h"
#include "bozo/port.h"
#include "cod5_functions.h"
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
#include "bozo/app/video_settings.h"
#endif

int main(int argc, char **argv)
{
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
        host.libraries().pad.input = &devices;
#endif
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
            std::fprintf(stderr, "[cod5] native failure: %s\n", e.what());
            return 1;
        }
        if (!dumpRam.empty())
            if (FILE *f = std::fopen(dumpRam.c_str(), "wb"))
            {
                std::fwrite(d.runtime().memory.ram(), 1, 0x2000000u, f);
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

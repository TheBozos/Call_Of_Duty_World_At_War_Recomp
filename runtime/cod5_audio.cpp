// Call of Duty: World at War's IOP modules: Sony's LIBSD and SDRDRV and Rebellion's STREAM.IRX ("multi_streamer", the
// .MIC streams), statically compiled from the player's disc (tools/cod5_bozo_audio.py) and run by BozoEngine's native
// IRX host. The game reaches them through SIF RPC as on the console's IOP; no IOP is modelled. From Amplitude_Recomp's
// runtime/amp_audio.cpp.
#include "cod5_movie.h"
#include "cod5_gs.h"
#include "cod5_vu1.h"
#include "cod5_audio_modules.h"
#include "cod5_port.h"
#include "bozo/audio/mixer.h"
#include "bozo/libs/guest.h"
#include "bozo/libs/libraries.h"
#include "bozo/port.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace cod5
{
    namespace
    {
        std::unique_ptr<bozo::native::irx::CompiledLibraries> sound;
        bozo::libs::Libraries *g_libraries = nullptr;

        // The game reads each IRX itself (0x240900: memalign, its file read, sceSifAllocIopHeap, sceSifSetDma to the IOP
        // heap) and starts it with sceSifLoadModuleBuffer(iop address): no name reaches the module loader. The bytes the
        // game sends to IOP memory are kept here by destination, from an ELF header on, so the load can name the module
        // by its .iopmod name.
        struct SentImage
        {
            uint32_t address = 0;
            std::vector<uint8_t> bytes;
        };
        std::vector<SentImage> g_sent;

        void keepSent(uint32_t address, const uint8_t *bytes, uint32_t count)
        {
            if (count >= 4 && bytes[0] == 0x7f && bytes[1] == 'E' && bytes[2] == 'L' && bytes[3] == 'F')
            {
                std::erase_if(g_sent, [&](const SentImage &s) { return s.address == address; });
                g_sent.push_back({address, std::vector<uint8_t>(bytes, bytes + count)});
                if (g_sent.size() > 16)
                    g_sent.erase(g_sent.begin());
                return;
            }
            for (SentImage &s : g_sent) // a later piece of the same image
                if (address == s.address + s.bytes.size() && s.bytes.size() + count <= 0x100000u)
                {
                    s.bytes.insert(s.bytes.end(), bytes, bytes + count);
                    return;
                }
        }

        // The disc's modules by the name in their .iopmod section (IRX/*.IRX).
        struct KnownModule
        {
            const char *iopmod, *file;
        };
        constexpr KnownModule kModules[] = {
            {"Sound_Device_Library", "LIBSD.IRX"}, {"sdr_driver", "SDRDRV.IRX"},   {"multi_streamer", "STREAM.IRX"},
            {"padman", "PADMAN.IRX"},              {"sio2man", "SIO2MAN.IRX"},     {"mcman", "MCMAN.IRX"},
            {"mcserv", "MCSERV.IRX"},              {"cdvd_st_driver", "CDVDSTM.IRX"},
        };

        std::string moduleAt(uint32_t address)
        {
            for (const SentImage &s : g_sent)
                if (s.address == address)
                    for (const KnownModule &m : kModules)
                    {
                        const std::string name = m.iopmod;
                        auto at = std::search(s.bytes.begin(), s.bytes.end(), name.begin(), name.end());
                        if (at != s.bytes.end() && (at + name.size() == s.bytes.end() || *(at + name.size()) == 0))
                            return m.file;
                    }
            return {};
        }

        int32_t loadByName(const std::string &file, const std::vector<std::string> &arguments)
        {
            // Answered at their EE APIs by BozoEngine's native pad, memory-card and CD stream libraries.
            if (file == "SIO2MAN.IRX" || file == "PADMAN.IRX" || file == "MCMAN.IRX" || file == "MCSERV.IRX" ||
                file == "CDVDSTM.IRX")
                return 1;
            if (file == "LIBSD.IRX" || file == "SDRDRV.IRX" || file == "STREAM.IRX")
                return sound->startImage(file + ";1", arguments);
            return -1;
        }

        // sceSifLoadModuleBuffer(iop address, args length, args): the module named from the bytes sent there.
        void loadModuleBuffer(uint8_t *ram, R5900Context *ctx, Runtime *)
        {
            const uint32_t address = ctx->r[4].uw[0], length = ctx->r[5].uw[0], args = ctx->r[6].uw[0] & 0x1ffffffu;
            std::vector<std::string> arguments;
            for (uint32_t at = 0; args && at < length && at < 0x400;)
            {
                std::string a(reinterpret_cast<const char *>(ram + args + at));
                at += static_cast<uint32_t>(a.size()) + 1;
                if (!a.empty())
                    arguments.push_back(a);
            }
            const std::string file = moduleAt(address);
            const int32_t result = file.empty() ? -1 : loadByName(file, arguments);
            std::printf("[cod5:iop] load buffer %x: %s -> %d\n", address, file.empty() ? "(not recognised)" : file.c_str(), result);
            ctx->r[2].ud[0] = static_cast<uint64_t>(static_cast<int64_t>(result));
            ctx->pc = ctx->r[31].uw[0];
        }
    }

    // COD5_TRACE_RPC=1: every call the game makes to the IOP modules' RPC servers (service, command, send bytes' first
    // words), from frame COD5_TRACE_RPC_FROM on (each server wrapped once, when the trace first sees it).
    void traceRpc()
    {
        static const bool on = std::getenv("COD5_TRACE_RPC") != nullptr;
        static const uint64_t from = std::getenv("COD5_TRACE_RPC_FROM") ? std::strtoull(std::getenv("COD5_TRACE_RPC_FROM"), nullptr, 10) : 0;
        static std::set<uint32_t> wrapped;
        if (!on || !g_libraries)
            return;
        for (auto &[service, handler] : g_libraries->sif.servers)
            if (wrapped.insert(service).second && (std::printf("[cod5:rpc] server %x\n", service), true))
                handler = [service, from, inner = handler](bozo::libs::Libraries &l, bozo::libs::Guest &g,
                                                          const bozo::libs::NativeRpcRequest &r)
                {
                    if (l.framesEnded >= from && service != 0x80000701u) // (not libsdr's sound calls)
                    {
                        std::printf("[cod5:rpc] frame %llu %x/%x send %x (%u) receive %x (%u):", (unsigned long long)l.framesEnded,
                                    service, r.command, r.send, r.sendBytes, r.receive, r.receiveBytes);
                        for (uint32_t i = 0; i < r.sendBytes && i < 64; i += 4)
                            std::printf(" %08x", g.read32(r.send + i));
                        std::printf("\n");
                    }
                    inner(l, g, r);
                };
    }

    void installModuleLoads(bozo::port::Registry &r)
    {
        r.registerFunction(0x43c328, loadModuleBuffer); // sceSifLoadModuleBuffer
    }

    void installAudio(bozo::libs::Libraries &libraries, uint8_t *)
    {
        sound = std::make_unique<bozo::native::irx::CompiledLibraries>(libraries, kCod5AudioHeapStart);
        g_libraries = &libraries;
        addCod5AudioImages(*sound);
        // STREAM.IRX reads the .MIC streams and level data itself through cdvdman (read, sync, error, callback...): the
        // native disc file backend reads the disc image for it.
        sound->useNativeDiscFiles();
        // The IOP's clock moves with its timers and the EE, not with the modules' instruction counts (as BoFDQ's).
        sound->useWorkFreeClock();
        libraries.audioProvider = [](uint64_t cycle)
        {
            traceRpc();
            cod5::waitAudioAdvance(cycle);
            return sound->advanceTo(cycle);
        };
        libraries.sif.transfer = [](uint32_t address, const uint8_t *bytes, uint32_t count)
        {
            // COD5_TRACE_SIF=<most>: the SIF DMA transfers into the IOP's memory (address, size, first bytes).
            static const char *trace = std::getenv("COD5_TRACE_SIF");
            static int traced = 0;
            if (trace && traced < std::atoi(trace))
            {
                ++traced;
                std::printf("[cod5:sif] %x <- %u bytes:", address, count);
                for (uint32_t i = 0; i < count && i < 32; ++i)
                    std::printf(" %02x", bytes[i]);
                std::printf("\n");
            }
            keepSent(address, bytes, count);
            sound->writeBuffer(address, bytes, count);
        };
        libraries.sif.allocateBuffer = [](uint32_t bytes) { return sound->allocateBuffer(bytes); };
        libraries.sif.freeBuffer = [](uint32_t address) { return sound->freeBuffer(address); };
        libraries.sif.resetProvider = [] { sound->reset(); };
        libraries.sif.moduleLoaderWithArguments = [](const std::string &path, const std::vector<std::string> &arguments)
        {
            auto name = path.substr(path.find_last_of("/\\:") + 1);
            if (const auto version = name.find(';'); version != std::string::npos)
                name.resize(version);
            for (char &c : name)
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            const int32_t result = loadByName(name, arguments);
            std::printf("[cod5:iop] load %s -> %d\n", path.c_str(), result);
            return result;
        };
    }

    void installState(bozo::state::Sections &sections)
    {
        // The sound, then the drawing's state: the GS registers (its stages drained first), GS memory and the CLUT
        // buffer, VU1. States from before the drawing's parts (the sound alone) still load: the drawing starts empty.
        sections.add({"cod5",
                      [](bozo::state::Archive &a) {
                          sound->serialize(a);
                          if (a.loading() && a.sectionLeft() == 0)
                              return;
                          a.begin("gs");
                          cod5::gs::state(a);
                          a.end();
                          a.begin("tex");
                          cod5::tex::state(a);
                          a.end();
                          a.begin("vu1");
                          cod5::vu1::state(a);
                          a.end();
                      },
                      [] {
                          if (cod5::movie::playing()) // its loop is native code inside Play: nothing to resume it from
                              return std::string("a movie is playing");
                          return sound ? sound->unsaveable() : std::string();
                      }});
    }
} // namespace cod5

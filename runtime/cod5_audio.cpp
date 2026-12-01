// Call of Duty: World at War's IOP modules: Sony's LIBSD and SDRDRV and Rebellion's STREAM.IRX ("multi_streamer", the
// .MIC streams), statically compiled from the player's disc (tools/cod5_bozo_audio.py) and run by BozoEngine's native
// IRX host. The game reaches them through SIF RPC as on the console's IOP; no IOP is modelled. From Amplitude_Recomp's
// runtime/amp_audio.cpp.
#include "cod5_audio_modules.h"
#include "cod5_port.h"
#include "bozo/audio/mixer.h"
#include "bozo/libs/guest.h"
#include "bozo/libs/libraries.h"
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
    }

    void installAudio(bozo::libs::Libraries &libraries, uint8_t *)
    {
        sound = std::make_unique<bozo::native::irx::CompiledLibraries>(libraries, kCod5AudioHeapStart);
        g_libraries = &libraries;
        addCod5AudioImages(*sound);
        libraries.audioProvider = [](uint64_t cycle) { return sound->advanceTo(cycle); };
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
            std::printf("[cod5:iop] load %s\n", path.c_str());
            // Answered at their EE APIs by BozoEngine's native pad, memory-card and CD stream libraries.
            if (name == "SIO2MAN.IRX" || name == "PADMAN.IRX" || name == "MCMAN.IRX" || name == "MCSERV.IRX" ||
                name == "CDVDSTM.IRX")
                return 1;
            if (name == "LIBSD.IRX" || name == "SDRDRV.IRX" || name == "STREAM.IRX")
                return sound->startImage(name + ";1", arguments);
            std::printf("[cod5:iop] module load not answered: %s\n", path.c_str());
            return -1;
        };
    }

    void installState(bozo::state::Sections &sections)
    {
        sections.add({"cod5", [](bozo::state::Archive &a) { sound->serialize(a); },
                      [] { return sound ? sound->unsaveable() : std::string(); }});
    }
} // namespace cod5

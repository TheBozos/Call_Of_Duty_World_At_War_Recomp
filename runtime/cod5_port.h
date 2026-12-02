// Call of Duty: World at War's native port boundary.
#pragma once
#include "bozo/libs/libraries.h"
#include "bozo/port.h"
#include "bozo/state.h"
#include <cstdint>
#include <string>

namespace cod5
{
    // The port's overrides and native instruction sites (runtime/cod5_port.cpp), the drawing (runtime/cod5_gs.cpp).
    void install(Runtime &rt, bozo::port::Registry &registry, bozo::libs::Libraries &libraries);
    // The IOP modules (runtime/cod5_audio.cpp): module loads, SIF transfers, the sound and stream servers.
    void installAudio(bozo::libs::Libraries &libraries, uint8_t *eeRam);
    // sceSifLoadModuleBuffer: the module named from the bytes the game sent to IOP memory.
    void installModuleLoads(bozo::port::Registry &registry);
    // The game's EE RPC servers the IOP modules call (runtime/cod5_sif.cpp).
    void installSif(bozo::port::Registry &registry, bozo::libs::Libraries &libraries);
    // The port's save-state section: the IOP modules' host.
    void installState(bozo::state::Sections &sections);
} // namespace cod5

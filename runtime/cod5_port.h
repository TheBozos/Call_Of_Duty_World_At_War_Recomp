// Call of Duty: World at War's native port boundary.
#pragma once
#include "bozo/libs/libraries.h"
#include "bozo/port.h"
#include "bozo/state.h"
#include <cstdint>
#include <string>

namespace cod5
{
    // The port's overrides and native instruction sites (runtime/cod5_port.cpp).
    void install(Runtime &rt, bozo::port::Registry &registry);
    // The IOP modules (runtime/cod5_audio.cpp): module loads, SIF transfers, the sound and stream servers.
    void installAudio(bozo::libs::Libraries &libraries, uint8_t *eeRam);
    // The port's save-state section: the IOP modules' host.
    void installState(bozo::state::Sections &sections);
} // namespace cod5

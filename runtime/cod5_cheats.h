// Test cheats, off unless asked for (COD5_CHEATS, COD5_POKE): see cod5_cheats.cpp.
#pragma once
#include <cstdint>

#include "bozo/context.h"

namespace cod5::cheats
{
    // Game thread, each frame end.
    // Asura's end of frame (the port's override), before the game's: COD5_CONSOLE's commands.
    void endFrame(uint8_t *ram, R5900Context *ctx, Runtime *rt);

    void apply(uint8_t *ram, uint64_t frame);
}

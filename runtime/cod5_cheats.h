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

    // The in-game Cheats page (runtime/cod5_menu.cpp), any thread: the developer toggles (0 god mode, 1 god mode for
    // friendlies, 2 infinite ammo), set each frame while on and cleared once when switched off; and the mission
    // completed at the next end of frame (the console's MissionSuccess).
    constexpr int kToggles = 3;
    bool toggle(int which);
    void setToggle(int which, bool on);
    void completeMission();
}

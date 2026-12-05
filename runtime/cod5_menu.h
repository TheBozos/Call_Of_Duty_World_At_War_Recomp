// The port's options inside the game's own menus (runtime/cod5_menu.cpp): video settings on the Video Options page,
// a Cheats page and Quit Game, in the main menu's OPTIONS and in the pause menu, drawn as the game draws its rows.
#pragma once
#include "cod5_gs.h"
#include "bozo/libs/libraries.h"
#include "bozo/port.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace cod5::menu
{
    struct Host
    {
        std::function<void()> quit; // Quit Game's Yes: the run ends (the window closes)
        bool video = false;         // a window: the video settings' rows (a hidden or headless run has none)
        std::string settings;       // the port's own settings file (cod5.ini: the frame rate), empty: not saved
    };

    // Before the run: the game's fonts' glyph tables read from the disc (the rows are off without them), and the host.
    void install(Runtime *rt, Host host);
    // After the host set its pad input (a script or the PC's devices): the pad wrapped, so that the port's rows take it.
    void installPad(bozo::libs::PadState &pad);
    // GS stage thread, at a frame's close: the game's menu read from its text draws, changed where the port's rows take
    // the cursor, and the port's rows added; in widescreen, the front end's draws narrowed to their 4:3 shapes.
    void filterFrame(std::vector<cod5::gs::Draw> &draws);
    // The width a 4:3 picture takes in the frame (a movie's): 1, or 3/4 in widescreen (the window shows the frame at 16:9).
    float pictureWidth();
    // Game thread, each frame end: the game's Display Mode (Widescreen) shown at 16:9, kept in step with the video
    // settings' widescreen.
    // Also the mouse's time (the front end, a pause or a cutscene: the cursor free for the menus) and COD5_MOUSE_SCRIPT.
    void frame(uint8_t *ram, bool window, uint64_t gameFrame);
    // A shown window's devices (bozo::app::DevicePad *): the mouse in the menus (clicks on rows, values, the footer),
    // the cursor freed while a menu can have it.
    void installMouse(void *devices);
} // namespace cod5::menu

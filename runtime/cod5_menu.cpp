// The port's options inside the game's own menus, drawn as the game draws its rows.
//
// Asura's front end is data (GUIMENU/*.GUI: pages of text, image and list widgets), so the port does not add widgets
// to it. It reads the menu from what the game draws instead: each character is a quad of the font texture, and the
// fonts' glyph tables (FONTS/NTSC_FON.ASR: Verdana_20 for rows, Times New Roman_20_Bold for titles; per glyph its
// u, v and width in a 512 x 512 texture, read from the disc) turn each quad back into its character. A frame's lines
// give the page (its title), its rows, the row the game has selected (the highlight bar behind it) and where they
// are. The port's rows are then drawn below the game's with the game's own pieces: copies of its glyph draws (the
// same texture, the shadow at +1.5, +1.5 and alpha 0x50, the advance width x scale + 1.5), its bullet and its bar.
//
// - OPTIONS (the main menu): Cheats and Quit Game after Credits (the dark panel stretched to hold them).
// - Options (the pause menu): Cheats after Video Options.
// - Paused: Quit Game after Quit To Menu.
// - Video Options (both): the game's own Display Mode (Normal / Widescreen: in levels the game draws its 3D wider and
//   its HUD and pause menu narrower, for a 16:9 screen; the window then shows the picture at 16:9, the front end's
//   draws narrowed here, which the game leaves at 4:3, and the movies at 4:3 in the middle), then the window's settings:
//   resolution, display, render scale, anti-aliasing, texture filtering, texture upscale, the game's frame rate (30
//   or 60), sync to monitor and pause when unfocused (applied and saved at once).
// - Cheats: god mode, god mode for friendlies, infinite ammo (the developer console's toggles) and, in the pause
//   menu, Complete Mission.
// - Quit Game: No / Yes.
//
// Input: the pad is wrapped. With the game's cursor on its last row, a newly pressed Down is kept from the game and
// moves to the port's first row; while the port has the cursor the game reads an idle pad. Up from the port's first
// row gives it back. Triangle (or Circle) leaves a page of the port's, or gives the pad back to the game on the
// game's page (and goes to the game: its Back). COD5_MENU_TRACE=1 prints each frame's menu as read.
//
// The mouse: every screen's rows, values, footer and "Press START button" take the cursor and its clicks, read from the
// screen's text and sent to the game as the pad's presses (the section "The mouse in the menus" below).
#include "cod5_menu.h"
#include "cod5_cheats.h"

#ifdef COD5_WITH_WINDOW
#include "bozo/app/video_settings.h"
#include "bozo/app/device_pad.h"
#include "bozo/app/window.h"

#include <SDL3/SDL.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace cod5::menu
{
    namespace
    {
        using bozo::render::Vertex;
        using cod5::gs::Draw;

        constexpr float kOriginX = 1792.0f, kOriginY = 1824.0f; // Asura's 512 x 448 frame in GS coordinates
        constexpr uint32_t kWidescreen = 0x52e994u;               // the profile's Display Mode (0 Normal, 1 Widescreen)

        // ---- The fonts ----------------------------------------------------------------------------------------------

        enum Font
        {
            kVerdana,
            kTimes,
            kFonts
        };
        struct Glyph
        {
            float u = 0, v = 0, w = 0; // texels in the 512 x 512 texture: left, top, width
        };
        struct FontTable
        {
            std::map<uint32_t, Glyph> byChar;
            std::map<uint64_t, uint32_t> byPlace; // (u * 2, v * 2) -> character
            float cell = 32;                      // the glyph quads' height in texels
        };
        FontTable g_fonts[kFonts];
        bool g_haveFonts = false;
        Host g_host;

        uint64_t placeKey(float u, float v)
        {
            return (static_cast<uint64_t>(std::lround(u * 2.0f)) << 32) | static_cast<uint32_t>(std::lround(v * 2.0f));
        }

        bool readDisc(Runtime *rt, const std::string &path, std::vector<uint8_t> &out)
        {
            bozo::libs::CdState &cd = bozo::port::libraries(rt).cd;
            if (!cd.disc.isOpen())
            {
                std::string error;
                if (cd.imagePath.empty() || !cd.disc.open(cd.imagePath, error))
                    return false;
            }
            uint32_t lbn = 0, bytes = 0;
            if (!cd.disc.findFile(path, lbn, bytes))
                return false;
            const uint32_t sectors = (bytes + bozo::libs::kSectorBytes - 1) / bozo::libs::kSectorBytes;
            out.resize(static_cast<size_t>(sectors) * bozo::libs::kSectorBytes);
            if (!cd.disc.read(lbn, sectors, out.data()))
                return false;
            out.resize(bytes);
            return true;
        }

        // NTSC_FON.ASR: Asura chunks (tag, size, ...) from offset 8. A FONT chunk: its name at + 0x10, at + 0xf4 the
        // glyph count, then 16 bytes a glyph from + 0xf8: u, v, width (floats: u and v over 512), the character (u16).
        bool loadFonts(Runtime *rt)
        {
            std::vector<uint8_t> d;
            if (!readDisc(rt, "FONTS/NTSC_FON.ASR", d))
                return false;
            int found = 0;
            for (size_t at = 8; at + 8 <= d.size();)
            {
                uint32_t size;
                std::memcpy(&size, d.data() + at + 4, 4);
                if (size < 8 || at + size > d.size())
                    break;
                if (std::memcmp(d.data() + at, "FONT", 4) == 0 && size >= 0xf8)
                {
                    const char *name = reinterpret_cast<const char *>(d.data() + at + 0x10);
                    const int font = std::strncmp(name, "Verdana_20", 10) == 0               ? kVerdana
                                     : std::strncmp(name, "Times New Roman_20_Bold", 23) == 0 ? kTimes
                                                                                                : -1;
                    if (font >= 0)
                    {
                        uint32_t count;
                        std::memcpy(&count, d.data() + at + 0xf4, 4);
                        FontTable &t = g_fonts[font];
                        t.cell = font == kTimes ? 31.0f : 32.0f;
                        for (uint32_t k = 0; k < count && 0xf8 + 16 * (k + 1) <= size; ++k)
                        {
                            const uint8_t *g = d.data() + at + 0xf8 + 16 * k;
                            float u, v, w;
                            uint16_t ch;
                            std::memcpy(&u, g, 4);
                            std::memcpy(&v, g + 4, 4);
                            std::memcpy(&w, g + 8, 4);
                            std::memcpy(&ch, g + 12, 2);
                            Glyph glyph{u * 512.0f, v * 512.0f, w};
                            t.byChar[ch] = glyph;
                            t.byPlace[placeKey(glyph.u, glyph.v)] = ch;
                        }
                        ++found;
                    }
                }
                at += size;
            }
            return found == kFonts;
        }

        // ---- What the game drew -------------------------------------------------------------------------------------

        struct Quad
        {
            float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, u0 = 1e9f, v0 = 1e9f, u1 = -1e9f, v1 = -1e9f;
            uint32_t rgba = 0;
        };

        // The bounds of a draw's quad k (vertices 6k .. 6k + 5).
        Quad quadOf(const Draw &d, size_t k)
        {
            Quad q;
            for (size_t i = 6 * k; i < 6 * k + 6 && i < d.vertices.size(); ++i)
            {
                const Vertex &v = d.vertices[i];
                q.x0 = std::min(q.x0, v.x - kOriginX), q.x1 = std::max(q.x1, v.x - kOriginX);
                q.y0 = std::min(q.y0, v.y - kOriginY), q.y1 = std::max(q.y1, v.y - kOriginY);
                q.u0 = std::min(q.u0, v.u), q.u1 = std::max(q.u1, v.u);
                q.v0 = std::min(q.v0, v.v), q.v1 = std::max(q.v1, v.v);
                q.rgba = v.rgba;
            }
            return q;
        }
        // The face of a glyph draw: its last quad (a 12-vertex draw is the shadow, then the face).
        Quad faceOf(const Draw &d) { return quadOf(d, d.vertices.size() / 6 - 1); }

        bool isShadow(uint32_t rgba) { return (rgba & 0xffffffu) == 0; } // the black copy at +1.5, +1.5

        // The character drawn by a quad of a font texture: the glyph at its texture place and width (the title's v
        // is a texel or so below the table's).
        bool glyphAt(int font, float u, float v, float w, uint32_t &ch)
        {
            const FontTable &t = g_fonts[font];
            const auto exact = t.byPlace.find(placeKey(u, v));
            if (exact != t.byPlace.end() && std::fabs(t.byChar.at(exact->second).w - w) <= 1.0f)
                return ch = exact->second, true;
            for (const auto &[c, g] : t.byChar)
                if (std::fabs(g.u - u) <= 1.0f && std::fabs(g.v - v) <= 1.5f && std::fabs(g.w - w) <= 1.0f)
                    return ch = c, true;
            return false;
        }

        struct Line
        {
            std::string text;  // as drawn, a space where the gap is a space's
            std::string key;   // the text without spaces
            int font = kVerdana;
            float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            float scaleX = 0.5f, scaleY = 0.5833f;
            uint32_t face = 0;
            std::vector<size_t> draws; // its glyph draws
        };

        struct Bar
        {
            size_t draw = 0;
            float y0 = 0, y1 = 0;
        };

        struct Seen
        {
            std::vector<Line> lines;
            std::vector<Bar> bars;          // untextured strips 15 to 35 lines high, 200 or more wide: a row's highlight
            std::vector<size_t> bullets;    // small textured squares (13 x 12) left of a row
            size_t last = 0;                // the last glyph draw (the port's draws go after it)
            bool any = false;
        };

        // A glyph's face quad as read: lines are made of these, by font and height, sorted along x (a draw may hold
        // several: the GS stage joins draws of one state, so "ss" is one draw).
        struct Seen1
        {
            int font = 0;
            uint32_t ch = 0;
            Quad q;
            float tw = 0, th = 0; // its texels
            size_t draw = 0;
        };

        Seen readFrame(const std::vector<Draw> &draws)
        {
            Seen s;
            std::vector<Seen1> glyphs;
            for (size_t i = 0; i < draws.size(); ++i)
            {
                const Draw &d = draws[i];
                const size_t n = d.vertices.size();
                if (!d.material.textured)
                {
                    // (one quad, or up to four in one draw: the pause menu's Video Options draws its bar as four, the
                    // last of them the whole strip)
                    if (n >= 6 && n <= 24 && n % 6 == 0)
                    {
                        const Quad q = faceOf(d);
                        const float h = q.y1 - q.y0, w = q.x1 - q.x0;
                        if (h >= 15 && h <= 35 && w >= 200)
                            s.bars.push_back({i, q.y0, q.y1});
                    }
                    continue;
                }
                if (n < 6 || n % 6 != 0 || !d.texture)
                    continue;
                if (d.texture->width != 512 || d.texture->height != 512)
                {
                    const Quad q = faceOf(d);
                    const float h = q.y1 - q.y0, w = q.x1 - q.x0;
                    if (n == 6 && h >= 10 && h <= 14 && w >= 11 && w <= 15)
                        s.bullets.push_back(i);
                    continue;
                }
                for (size_t k = 0; k < n / 6; ++k)
                {
                    const Quad q = quadOf(d, k);
                    const float h = q.y1 - q.y0;
                    if (isShadow(q.rgba) || h < 8 || h > 60)
                        continue;
                    const float u = q.u0 * 512.0f, v = q.v0 * 512.0f, tw = (q.u1 - q.u0) * 512.0f;
                    int font = -1;
                    uint32_t ch = 0, c = 0;
                    for (int f = 0; f < kFonts; ++f)
                        if (glyphAt(f, u, v, tw, c) && (font < 0 || (f == kTimes && h > 30.0f)))
                            font = f, ch = c;
                    if (font >= 0)
                        glyphs.push_back({font, ch, q, tw, (q.v1 - q.v0) * 512.0f, i});
                }
            }
            // Lines: one font, one top and height, along x with gaps under a glyph's height.
            std::stable_sort(glyphs.begin(), glyphs.end(), [](const Seen1 &a, const Seen1 &b)
                             { return std::lround(a.q.y0) != std::lround(b.q.y0) ? a.q.y0 < b.q.y0 : a.q.x0 < b.q.x0; });
            std::vector<bool> used(glyphs.size(), false);
            for (size_t a = 0; a < glyphs.size(); ++a)
            {
                if (used[a])
                    continue;
                std::vector<size_t> members;
                for (size_t b = a; b < glyphs.size(); ++b)
                    if (!used[b] && glyphs[b].font == glyphs[a].font && std::fabs(glyphs[b].q.y0 - glyphs[a].q.y0) < 1.0f &&
                        std::fabs(glyphs[b].q.y1 - glyphs[a].q.y1) < 1.0f)
                        members.push_back(b);
                std::sort(members.begin(), members.end(), [&](size_t x, size_t y) { return glyphs[x].q.x0 < glyphs[y].q.x0; });
                Line *line = nullptr;
                float lastX1 = 0;
                for (const size_t m : members)
                {
                    const Seen1 &g = glyphs[m];
                    const float h = g.q.y1 - g.q.y0;
                    if (line && g.q.x0 - lastX1 >= h)
                        line = nullptr; // (another line at the same height: a value right of its label)
                    if (!line)
                    {
                        s.lines.emplace_back();
                        line = &s.lines.back();
                        line->font = g.font;
                        line->x0 = g.q.x0, line->y0 = g.q.y0, line->y1 = g.q.y1;
                        line->face = g.q.rgba;
                        line->scaleX = (g.q.x1 - g.q.x0) / std::max(1.0f, g.tw);
                        line->scaleY = h / std::max(1.0f, g.th);
                    }
                    else if (g.q.x0 - lastX1 > 0.2f * h)
                        line->text += ' ';
                    used[m] = true;
                    line->text += g.ch < 128 ? static_cast<char>(g.ch) : '?';
                    if (g.ch != ' ')
                        line->key += g.ch < 128 ? static_cast<char>(g.ch) : '?';
                    line->x1 = g.q.x1;
                    if (line->draws.empty() || line->draws.back() != g.draw)
                        line->draws.push_back(g.draw);
                    lastX1 = g.q.x1;
                    s.last = std::max(s.last, g.draw);
                    s.any = true;
                }
            }
            for (Line &l : s.lines)
            {
                std::sort(l.draws.begin(), l.draws.end());
                l.draws.erase(std::unique(l.draws.begin(), l.draws.end()), l.draws.end());
            }
            return s;
        }

        // ---- The pages ----------------------------------------------------------------------------------------------

        enum class Page
        {
            None,
            MainOptions,  // the main menu's OPTIONS list
            PauseOptions, // the pause menu's Options list
            Paused,       // the pause menu
            Video,        // Video Options (either)
        };

        struct View
        {
            Page page = Page::None;
            bool centred = false; // the pause menu's style (centred rows, no bullets)
            int rows = 0, selected = -1;
            uint64_t frame = 0;
        };

        // The port's cursor and its pages (the game thread's, read by the GS thread to draw).
        enum class Mode
        {
            Game,   // the game has the pad
            Rows,   // the port's rows under the game's
            Cheats, // the Cheats page
            Quit,   // Quit Game's page
        };
        struct Ui
        {
            Mode mode = Mode::Game;
            Page page = Page::None; // the page the port's cursor is on
            int row = 0;
        };

        std::mutex g_lock;
        View g_view;
        Ui g_ui;
        std::atomic<uint64_t> g_frames{0};

        // The mouse in the menus (g_lock): the cursor and its clicks in the frame's coordinates as shown (512 x 448;
        // the window's thread maps them, COD5_MOUSE_SCRIPT gives them in a test), and the presses the GS thread asks
        // the game for (MenuPad sends them, each held a few frames).
        struct Click
        {
            float x = 0, y = 0;
            int button = 0; // 1 left, 3 right, 4 wheel up, 5 wheel down
            uint64_t frame = 0; // g_frames when it came (an old one is dropped)
        };
        struct Mouse
        {
            bool inside = false;
            float x = 0, y = 0;
            uint64_t moved = 0; // counts motions
            std::vector<Click> clicks;
        };
        Mouse g_mouse;
        std::vector<uint16_t> g_inject;
        std::atomic<bool> g_injecting{false}; // a press queued or still held (MenuPad's)
        std::atomic<bool> g_held{false}; // the game thread's: a menu's time (the cursor free, its clicks the menus')

        // The game's frame rate: Asura's limiter holds each frame to 1 / the float at 0x583b50 (30 in every level). The
        // game moves by the time measured, so at 60 it runs at the same speed, twice as smooth (walking holds the same
        // pace; cutscenes keep their own 30). Saved in cod5.ini (frame_rate = 30 or 60).
        constexpr uint32_t kFrameRate = 0x583b50u;
        std::atomic<bool> g_rate60{false};
        std::atomic<bool> g_rateChanged{false}; // the game thread writes the rate at its next frame end

        void saveSettings()
        {
            if (g_host.settings.empty())
                return;
            if (FILE *f = std::fopen(g_host.settings.c_str(), "wb"))
            {
                std::fprintf(f, "# Call of Duty: World at War - Final Fronts (the port's own settings)%c", 10);
                std::fprintf(f, "# frame_rate: 30 (the console's) or 60 (the game moves by the time measured: the same speed)%c", 10);
                std::fprintf(f, "frame_rate = %d%c", g_rate60.load() ? 60 : 30, 10);
                std::fclose(f);
            }
        }

        void loadSettings()
        {
            if (g_host.settings.empty())
                return;
            FILE *f = std::fopen(g_host.settings.c_str(), "rb");
            if (!f)
                return;
            char line[256];
            while (std::fgets(line, sizeof line, f))
            {
                int rate = 0;
                if (std::sscanf(line, " frame_rate = %d", &rate) == 1)
                    g_rate60 = rate >= 60;
            }
            std::fclose(f);
            g_rateChanged = true;
        }

        void setRate60(bool on)
        {
            g_rate60 = on;
            g_rateChanged = true;
            saveSettings();
            std::printf("[cod5:menu] frame rate %d%c", on ? 60 : 30, 10);
        }

        // The video settings' rows.
        struct Choice
        {
            std::string label;
            std::vector<std::string> values;
            int value = 0;
        };

#ifdef COD5_WITH_WINDOW
        namespace video = bozo::app::video;
        const float kScales[] = {0.5f, 0.75f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f};
        const int kSamples[] = {0, 2, 4, 8};
        const int kSmoothing[] = {0, 1, 2, 4, 8, 16};

        template <typename T, size_t N> int nearest(T value, const T (&table)[N])
        {
            int best = 0;
            for (int k = 0; k < static_cast<int>(N); ++k)
                if (std::fabs(double(table[k]) - double(value)) < std::fabs(double(table[best]) - double(value)))
                    best = k;
            return best;
        }

        video::Settings settingsNow()
        {
            const video::Shared s = video::shared();
            return s.open ? s.applied : video::edited();
        }

        std::vector<Choice> videoRows()
        {
            std::vector<Choice> out;
            if (!g_host.video)
                return out;
            const video::Shared shared = video::shared();
            const video::Settings s = shared.open ? shared.applied : video::edited();
            Choice res{"Resolution", {}, 0};
            for (size_t k = 0; k < shared.resolutions.size(); ++k)
            {
                res.values.push_back(std::to_string(shared.resolutions[k].first) + " x " +
                                     std::to_string(shared.resolutions[k].second));
                if (shared.resolutions[k].first == s.width && shared.resolutions[k].second == s.height)
                    res.value = static_cast<int>(k);
            }
            if (res.values.empty())
                res.values.push_back(std::to_string(s.width) + " x " + std::to_string(s.height));
            out.push_back(res);
            out.push_back({"Display", {"Windowed", "Fullscreen", "Borderless"}, static_cast<int>(s.mode)});
            out.push_back({"Render Scale", {"0.5x", "0.75x", "1x", "1.5x", "2x", "3x", "4x"}, nearest(s.renderScale, kScales)});
            out.push_back({"Anti-Aliasing", {"Off", "2x", "4x", "8x"}, nearest(s.antiAliasing, kSamples)});
            out.push_back({"Texture Filtering", {"As PS2", "Trilinear", "2x Aniso", "4x Aniso", "8x Aniso", "16x Aniso"},
                           nearest(s.textureSmoothing, kSmoothing)});
            out.push_back({"Texture Upscale", {"Off", "2x", "4x"}, s.textureUpscale.factor >= 4 ? 2 : s.textureUpscale.factor >= 2 ? 1 : 0});
            out.push_back({"Frame Rate", {"30 (Console)", "60"}, g_rate60.load() ? 1 : 0});
            out.push_back({"Sync to Monitor", {"Off", "On"}, s.frameRate == -1 ? 1 : 0});
            out.push_back({"Pause When Unfocused", {"Off", "On"}, s.pauseInBackground ? 1 : 0});
            return out;
        }

        void setVideo(int row, int value)
        {
            video::Settings s = settingsNow();
            const video::Shared shared = video::shared();
            switch (row)
            {
            case 0:
                if (value >= 0 && value < static_cast<int>(shared.resolutions.size()))
                    s.width = shared.resolutions[value].first, s.height = shared.resolutions[value].second;
                break;
            case 1: s.mode = static_cast<video::WindowMode>(value); break;
            case 2: s.renderScale = kScales[value]; break;
            case 3: s.antiAliasing = kSamples[value]; break;
            case 4: s.textureSmoothing = kSmoothing[value]; break;
            case 5: s.textureUpscale.factor = static_cast<uint8_t>(value == 2 ? 4 : value == 1 ? 2 : 1); break;
            case 6: setRate60(value == 1); return;
            case 7: s.frameRate = value == 1 ? -1 : 0; break;
            case 8: s.pauseInBackground = value == 1; break;
            default: return;
            }
            video::post(s, true); // applied at the window's next frame and saved to video.ini
        }
#else
        std::vector<Choice> videoRows() { return {}; }
        void setVideo(int, int) {}
#endif

        std::vector<Choice> cheatRows(Page page)
        {
            std::vector<Choice> out = {
                {"God Mode", {"Off", "On"}, cod5::cheats::toggle(0) ? 1 : 0},
                {"Friendly God Mode", {"Off", "On"}, cod5::cheats::toggle(1) ? 1 : 0},
                {"Infinite Ammo", {"Off", "On"}, cod5::cheats::toggle(2) ? 1 : 0},
            };
            if (page == Page::PauseOptions)
                out.push_back({"Complete Mission", {}, 0});
            return out;
        }

        // The port's rows under the game's on a page (their labels).
        std::vector<std::string> entries(Page page)
        {
            switch (page)
            {
            case Page::MainOptions: return {"Cheats", "Quit Game"};
            case Page::PauseOptions: return {"Cheats"};
            case Page::Paused: return {"Quit Game"};
            case Page::Video:
            {
                std::vector<std::string> out;
                for (const Choice &c : videoRows())
                    out.push_back(c.label);
                return out;
            }
            default: return {};
            }
        }

        // The rows of what the port shows now (its rows under the game's, or its own page).
        std::vector<Choice> shownRows(const Ui &ui)
        {
            if (ui.mode == Mode::Cheats)
                return cheatRows(ui.page);
            if (ui.mode == Mode::Quit)
                return {{"No", {}, 0}, {"Yes", {}, 0}};
            if (ui.page == Page::Video)
                return videoRows();
            std::vector<Choice> out;
            for (const std::string &e : entries(ui.page))
                out.push_back({e, {}, 0});
            return out;
        }

        // ---- Drawing ------------------------------------------------------------------------------------------------

        struct Style
        {
            const Draw *glyph = nullptr;  // a glyph draw of a row (12 vertices: shadow and face)
            const Draw *title = nullptr;  // a glyph draw of the title
            const Draw *value = nullptr;  // a glyph draw of a value (Video Options: "Normal")
            const Draw *bullet = nullptr; // a row's bullet
            const Draw *bar = nullptr;    // the highlight bar
            float rowScaleX = 0.5f, rowScaleY = 0.5833f, titleScaleX = 1, titleScaleY = 1.1667f;
            float valueScaleX = 0.6f, valueScaleY = 0.7f, valueX = 297;
            float valueCentre = -1; // the game's values are centred on a column (Video Options: "Normal", "Widescreen")
        };

        float textWidth(int font, const std::string &text, float scaleX)
        {
            float x = 0;
            for (const char c : text)
            {
                const auto it = g_fonts[font].byChar.find(static_cast<uint8_t>(c));
                if (it != g_fonts[font].byChar.end())
                    x += it->second.w * scaleX + 1.5f;
            }
            return x > 0 ? x - 1.5f : 0;
        }

        // A line of text as the game draws it: one draw a glyph, copied from `like` (its texture and material), the
        // shadow (when `like` has one) at +1.5, +1.5.
        void drawText(std::vector<Draw> &out, const Draw &like, int font, const std::string &text, float x, float y,
                      float scaleX, float scaleY, uint32_t face)
        {
            const bool shadow = isShadow(like.vertices.front().rgba);
            const uint32_t shadowRgba = like.vertices.front().rgba;
            const float cell = g_fonts[font].cell;
            for (const char c : text)
            {
                const auto it = g_fonts[font].byChar.find(static_cast<uint8_t>(c));
                if (it == g_fonts[font].byChar.end())
                    continue;
                const Glyph &g = it->second;
                const float w = g.w * scaleX, h = cell * scaleY;
                if (c != ' ')
                {
                    Draw d = like;
                    d.vertices.clear();
                    auto quad = [&](float ox, float oy, uint32_t rgba)
                    {
                        Vertex a = like.vertices.front();
                        auto at = [&](float px, float py, float u, float v)
                        {
                            a.x = kOriginX + px, a.y = kOriginY + py, a.u = u / 512.0f, a.v = v / 512.0f, a.rgba = rgba;
                            return a;
                        };
                        const Vertex p0 = at(x + ox, y + oy, g.u, g.v), p1 = at(x + ox + w, y + oy, g.u + g.w, g.v),
                                     p2 = at(x + ox, y + oy + h, g.u, g.v + cell),
                                     p3 = at(x + ox + w, y + oy + h, g.u + g.w, g.v + cell);
                        d.vertices.insert(d.vertices.end(), {p0, p1, p2, p1, p3, p2});
                    };
                    if (shadow)
                        quad(1.5f, 1.5f, shadowRgba);
                    quad(0, 0, face);
                    out.push_back(std::move(d));
                }
                x += w + 1.5f;
            }
        }

        // A copy of a draw moved by dy (and dx), or stretched to [y0, y1].
        Draw moved(const Draw &like, float dx, float dy)
        {
            Draw d = like;
            for (Vertex &v : d.vertices)
                v.x += dx, v.y += dy;
            return d;
        }

        uint32_t pulse()
        {
            // The game's "pulse_white_black" on the selected row: grey 0x30 .. 0x80 and back, about once a second.
            const double t = static_cast<double>(g_frames.load()) / 60.0;
            const int level = 0x30 + static_cast<int>(std::lround(0x50 * (0.5 + 0.5 * std::sin(t * 6.2831853))));
            return 0x80000000u | static_cast<uint32_t>(level) * 0x010101u;
        }
    } // namespace

    void install(Runtime *rt, Host host)
    {
        g_host = std::move(host);
        loadSettings();
        g_haveFonts = loadFonts(rt);
        if (!g_haveFonts)
            std::printf("[cod5:menu] the fonts' glyph tables were not found: the port's rows are off\n");
#ifdef COD5_WITH_WINDOW
        if (g_host.video)
            bozo::app::video::offerWidescreen(true);
#endif
    }

    // ---- The pad --------------------------------------------------------------------------------------------------

    namespace
    {
        using namespace bozo::libs;

        class MenuPad final : public PadInput
        {
        public:
            PadInput *inner = nullptr;
            uint16_t last = 0;
            uint32_t lastFrame = 0xffffffffu;
            bool blocked = false;  // the game reads an idle pad
            bool release = false;  // blocked until every button is up (the press that gave the pad back)
            int away = 0;          // frames the port's page has not been seen
            uint16_t injected = 0; // the mouse's press (g_inject) now
            int injectFrames = 0;  // frames left: pressed, then released (a press each newly pressed)

            void read(uint32_t frame, int player, PadInputState &out) override
            {
                if (inner)
                    inner->read(frame, player, out);
                else
                    out = PadInputState{};
                if (player == 0 && frame != lastFrame)
                {
                    lastFrame = frame;
                    nextInjected();
                    step(static_cast<uint16_t>(out.buttons | pressing()));
                }
                if (player == 0 && !blocked && pressing())
                {
                    const uint16_t b = pressing();
                    out.buttons |= b;
                    for (size_t k = 0; k < out.pressure.size(); ++k)
                        if (b & kPadPressureOrder[k])
                            out.pressure[k] = 0xff;
                }
                if (blocked)
                {
                    const bool connected = out.connected;
                    out = PadInputState{};
                    out.connected = connected;
                }
            }
            void rumble(int player, bool small, uint8_t large) override
            {
                if (inner)
                    inner->rumble(player, small, large);
            }

        private:
            // The mouse's presses: each held 3 frames, then 3 up (so that the next is a new press).
            static constexpr int kInjectHeld = 3, kInjectGap = 3;
            uint16_t pressing() const { return injectFrames > kInjectGap ? injected : 0; }
            void nextInjected()
            {
                if (injectFrames > 0 && --injectFrames > 0)
                    return;
                std::lock_guard<std::mutex> lock(g_lock);
                if (g_inject.empty())
                {
                    g_injecting.store(false, std::memory_order_relaxed);
                    return;
                }
                injected = g_inject.front();
                g_inject.erase(g_inject.begin());
                injectFrames = kInjectHeld + kInjectGap;
                g_injecting.store(true, std::memory_order_relaxed);
            }

            void step(uint16_t raw)
            {
                const uint16_t pressed = raw & ~last;
                last = raw;
                std::lock_guard<std::mutex> lock(g_lock);
                if (!g_haveFonts)
                    return;
                Ui &ui = g_ui;
                const View view = g_view;
                const uint64_t now = g_frames.load();
                // The page gone for a few frames (the view lags the pad by one or two, and a frame may draw no text):
                // the game has the pad again.
                if (ui.mode != Mode::Game && (view.page != ui.page || now > view.frame + 8))
                {
                    if (++away > 6)
                        ui = Ui{};
                }
                else
                    away = 0;
                if (release)
                {
                    if (raw == 0)
                        release = false;
                    blocked = release;
                    return;
                }
                const std::vector<std::string> mine = entries(view.page);
                if (ui.mode != Mode::Game && view.page != ui.page)
                    return; // (blocked: waiting for the page to come back)
                if (ui.mode == Mode::Game)
                {
                    blocked = false;
                    if (!mine.empty() && view.rows > 0 && view.selected == view.rows - 1 && (pressed & kPadDown))
                    {
                        ui.mode = Mode::Rows;
                        ui.page = view.page;
                        ui.row = 0;
                        blocked = true;
                    }
                    return;
                }
                blocked = true;
                const std::vector<Choice> rows = shownRows(ui);
                const int count = static_cast<int>(rows.size());
                if (pressed & kPadUp)
                {
                    if (ui.row > 0)
                        --ui.row;
                    else if (ui.mode == Mode::Rows)
                    {
                        ui = Ui{};
                        release = true; // (the game's cursor stays on its last row)
                    }
                }
                else if ((pressed & kPadDown) && ui.row + 1 < count)
                    ++ui.row;
                else if (pressed & (kPadTriangle | kPadCircle))
                {
                    if (ui.mode == Mode::Cheats || ui.mode == Mode::Quit)
                    {
                        const std::vector<std::string> list = entries(ui.page);
                        const char *back = ui.mode == Mode::Cheats ? "Cheats" : "Quit Game";
                        const auto it = std::find(list.begin(), list.end(), back);
                        ui.mode = Mode::Rows;
                        ui.row = it == list.end() ? 0 : static_cast<int>(it - list.begin());
                        release = true;
                    }
                    else
                    {
                        ui = Ui{};
                        blocked = false; // the game's Back
                    }
                }
                else if ((pressed & (kPadLeft | kPadRight | kPadCross)) && ui.row < count)
                {
                    const Choice &c = rows[ui.row];
                    const int step = (pressed & kPadLeft) ? -1 : 1;
                    if (ui.mode == Mode::Rows && ui.page != Page::Video)
                    {
                        if (pressed & kPadCross)
                        {
                            ui.mode = c.label == "Cheats" ? Mode::Cheats : Mode::Quit;
                            ui.row = 0;
                            release = true;
                        }
                    }
                    else if (ui.mode == Mode::Rows) // Video Options
                    {
                        if (!c.values.empty())
                            setVideo(ui.row, (c.value + step + static_cast<int>(c.values.size())) %
                                                 static_cast<int>(c.values.size()));
                    }
                    else if (ui.mode == Mode::Cheats)
                    {
                        if (c.values.empty())
                        {
                            if (pressed & kPadCross)
                            {
                                cod5::cheats::completeMission(); // (the pause menu stays: Resume to see it)
                                ui.mode = Mode::Rows;
                                ui.row = 0;
                                release = true;
                            }
                        }
                        else if (ui.row < cod5::cheats::kToggles)
                            cod5::cheats::setToggle(ui.row, c.value == 0);
                    }
                    else if (ui.mode == Mode::Quit && (pressed & kPadCross))
                    {
                        if (ui.row == 1 && g_host.quit)
                        {
                            std::printf("[cod5:menu] Quit Game\n");
                            g_host.quit();
                        }
                        else
                        {
                            const std::vector<std::string> list = entries(ui.page);
                            const auto it = std::find(list.begin(), list.end(), "Quit Game");
                            ui.mode = Mode::Rows;
                            ui.row = it == list.end() ? 0 : static_cast<int>(it - list.begin());
                            release = true;
                        }
                    }
                }
            }
        };
        MenuPad g_pad;
    } // namespace

    void installPad(bozo::libs::PadState &pad)
    {
        if (pad.input != &g_pad)
            g_pad.inner = pad.input;
        pad.input = &g_pad;
    }

    // ---- The frame ------------------------------------------------------------------------------------------------

    namespace
    {
        std::atomic<bool> g_squeeze{false}; // widescreen in the front end: its 4:3 draws narrowed (the game thread's)
        std::atomic<bool> g_wide{false};    // widescreen (the game's Display Mode, a window)

        // The front end in widescreen. Asura draws its levels' HUD and pause menu narrower for a 16:9 screen itself,
        // but not the front end: drawn for 4:3, it would be stretched. Each draw is narrowed to 3/4 about the frame's
        // middle, so that the pages keep their shapes in the middle of the wide picture, except those that span the
        // whole frame (the backgrounds, the bands across the screen, the highlight bars and the dark panel), which fill
        // it as before.
        void squeeze(std::vector<Draw> &draws)
        {
            for (Draw &d : draws)
            {
                if (d.vertices.empty())
                    continue;
                float x0 = 1e9f, x1 = -1e9f;
                for (const Vertex &v : d.vertices)
                    x0 = std::min(x0, v.x - kOriginX), x1 = std::max(x1, v.x - kOriginX);
                if (x0 <= 1.0f && x1 >= 511.0f)
                    continue;
                for (Vertex &v : d.vertices)
                    v.x = kOriginX + 256.0f + (v.x - kOriginX - 256.0f) * 0.75f;
            }
        }

        void filterMenu(std::vector<Draw> &draws);
    } // namespace

    float pictureWidth() { return g_wide.load(std::memory_order_relaxed) ? 0.75f : 1.0f; }

    void filterFrame(std::vector<Draw> &draws)
    {
        filterMenu(draws);
        if (g_squeeze.load(std::memory_order_relaxed))
            squeeze(draws);
    }

    namespace
    {
    // ---- The mouse in the menus ---------------------------------------------------------------------------------------
    //
    // A screen's items, read from its text: the rows (Verdana lines in the game's greys, a value right of its label on
    // the same line, side by side ones apart: the main menu's CAMPAIGN | OPTIONS), the selected one (the highlight bar
    // behind it, else the one pulsing: the others are 0x383838), the footer's buttons (Back, Select, Continue) and
    // "Press START button". The cursor over a row moves the game's selection there with the D-pad (a press, then the
    // next once the selection moved); a click on the selected row is Cross (a row with a value: Right; the right
    // button: Left, or Triangle on a row without one); a footer's word is its button; any click on "Press START button"
    // is START. The wheel is Up / Down. The port's rows count after the game's; between them, the port's cursor is set
    // directly.

    struct Item
    {
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        bool value = false; // a value to step (Left / Right)
        uint32_t face = 0;
    };
    struct PortRows
    {
        std::vector<Item> rows; // the port's rows as drawn
        int selected = -1;      // the port's cursor among them (-1: the game has it)
        bool own = false;       // the port's own page (Cheats, Quit Game): the game's rows are not shown
    };

    struct Intent
    {
        bool on = false;
        float x = 0, y = 0;
        int button = 0;        // 0: hover (move there only), else the click's
        int presses = 0;
        int stuck = 0;         // presses the selection did not follow
        uint64_t since = 0;    // when it began (no selection yet: given up after a second)
    };
    Intent g_intent;          // (the GS thread's)
    // The last D-pad press sent toward a row: the selection then, and when. The next waits until the selection moved
    // (or 10 frames), whatever the cursor did meanwhile: a real mouse moves at every frame, and a press sent before the
    // last one showed overshoots, back and forth.
    int g_sentAt = -1;
    uint64_t g_sentFrame = 0;
    uint64_t g_lastMoved = 0; // the motion last seen
    int g_lastSelected = -1;
    size_t g_lastCount = 0;
    uint64_t g_lastSelectedFrame = 0;

    bool hit(const Item &it, float x, float y)
    {
        return x >= it.x0 && x <= it.x1 && y >= it.y0 && y <= it.y1;
    }

    void mouseMenu(const Seen &seen, const PortRows &port, uint64_t frameNo)
    {
        Mouse m;
        {
            std::lock_guard<std::mutex> lock(g_lock);
            if (!g_held.load(std::memory_order_relaxed) && g_mouse.clicks.empty() && !g_intent.on)
                return;
            m = g_mouse;
            g_mouse.clicks.clear();
        }
        const bool squeezed = g_squeeze.load(std::memory_order_relaxed);
        auto logical = [&](float &x) { if (squeezed) x = 256.0f + (x - 256.0f) / 0.75f; };
        logical(m.x);
        for (Click &c : m.clicks)
            logical(c.x);

        // The rows, the footer and START.
        std::vector<Item> rows;
        std::vector<std::pair<Item, uint16_t>> buttons;
        bool start = false, question = false;
        for (const Line &l : seen.lines)
        {
            if (l.x1 < 0.0f || l.x0 > 512.0f)
                continue; // (a page sliding in)
            if (l.font == kTimes)
            {
                if (l.key == "PressSTARTbutton")
                    start = true;
                continue;
            }
            // (a question's Yes / No in white are its buttons' prompts, Cross / Triangle: the pause menu's Quit To Menu)
            const bool prompt = l.face == 0x80808080u;
            const uint16_t b = l.key == "Back" ? kPadTriangle
                               : (l.key == "Select" || l.key == "SSeelleecctt" || l.key == "Continue") ? kPadCross
                               : (prompt && l.key == "Yes") ? kPadCross
                               : (prompt && l.key == "No")  ? kPadTriangle
                                                            : 0;
            if (prompt && (l.key == "Yes" || l.key == "No"))
                question = true;
            if (b)
            {
                buttons.push_back({{l.x0 - 32.0f, l.y0 - 6.0f, l.x1 + 6.0f, l.y1 + 6.0f, false, l.face}, b});
                continue;
            }
            const uint32_t r = l.face & 0xff, g = (l.face >> 8) & 0xff, bl = (l.face >> 16) & 0xff;
            if ((l.face >> 24) != 0x80 || r != g || g != bl)
                continue; // (notices: alpha 0; objectives: green)
            if (!port.own)
                rows.push_back({l.x0, l.y0, l.x1, l.y1, false, l.face});
        }
        if (question)
            rows.clear(); // (the page behind a question waits)
        std::sort(rows.begin(), rows.end(), [](const Item &a, const Item &b) { return a.y0 < b.y0 - 4.0f || (std::fabs(a.y0 - b.y0) <= 4.0f && a.x0 < b.x0); });
        // A value (white, 0x808080) joins the row on its left.
        std::vector<Item> joined;
        for (const Item &it : rows)
        {
            if (it.face == 0x80808080u && !joined.empty() && std::fabs(joined.back().y0 - it.y0) <= 4.0f && !joined.back().value)
            {
                joined.back().x1 = it.x1;
                joined.back().value = true;
                continue;
            }
            if (it.face == 0x80808080u)
                continue; // (white alone: a page's text, as Chapter Select's soldier and division fading in)
            joined.push_back(it);
        }
        rows = std::move(joined);
        // (a bar behind one row only: the main menu's band holds both CAMPAIGN and OPTIONS, the pulse tells)
        int selected = -1;
        for (const Bar &b : seen.bars)
        {
            int at = -1, count = 0;
            for (size_t k = 0; k < rows.size(); ++k)
            {
                const float c = (rows[k].y0 + rows[k].y1) * 0.5f;
                if (c >= b.y0 && c <= b.y1)
                    at = static_cast<int>(k), ++count;
            }
            if (count == 1)
                selected = at;
        }
        if (selected < 0)
        {
            int pulsing = 0;
            for (size_t k = 0; k < rows.size(); ++k)
                if (rows[k].face != 0x80383838u && !rows[k].value)
                    selected = static_cast<int>(k), ++pulsing;
            if (pulsing != 1)
                selected = -1;
        }
        // (the pulse passes the greys' 0x38 once a cycle: the last selection stands a few frames)
        if (selected < 0 && rows.size() == g_lastCount && frameNo < g_lastSelectedFrame + 8)
            selected = g_lastSelected;
        else if (selected >= 0)
            g_lastSelected = selected, g_lastSelectedFrame = frameNo;
        g_lastCount = rows.size();
        // The rows a click reaches: a little around each, the bar's height.
        for (Item &it : rows)
            it.x0 -= 16.0f, it.x1 += 16.0f, it.y0 -= 4.0f, it.y1 += 4.0f;
        const int gameRows = static_cast<int>(rows.size());
        for (const Item &it : port.rows)
            rows.push_back(it);
        if (port.selected >= 0)
            selected = gameRows + port.selected;

        std::vector<uint16_t> presses;
        auto rowAt = [&](float x, float y)
        {
            for (size_t k = 0; k < rows.size(); ++k)
                if (hit(rows[k], x, y))
                    return static_cast<int>(k);
            return -1;
        };
        for (const Click &c : m.clicks)
        {
            if (frameNo > c.frame + 30)
                continue;
            if (c.button == 4 || c.button == 5)
            {
                presses.push_back(c.button == 4 ? kPadUp : kPadDown);
                g_intent.on = false;
                continue;
            }
            if (start)
            {
                presses.push_back(kPadStart);
                continue;
            }
            bool done = false;
            for (const auto &[it, b] : buttons)
                if (hit(it, c.x, c.y))
                {
                    presses.push_back(b);
                    g_intent.on = false;
                    done = true;
                    break;
                }
            if (!done && rowAt(c.x, c.y) >= 0)
                g_intent = Intent{true, c.x, c.y, c.button, 0, 0, frameNo};
        }
        // The cursor moved onto a row other than the selected: there (unless a click is on its way, or the cursor is
        // still on the row already sought).
        if (m.inside && m.moved != g_lastMoved)
        {
            g_lastMoved = m.moved;
            const int at = rowAt(m.x, m.y);
            const bool same = g_intent.on && rowAt(g_intent.x, g_intent.y) == at;
            if (at >= 0 && at != selected && !(g_intent.on && g_intent.button) && !same)
                g_intent = Intent{true, m.x, m.y, 0, 0, 0, frameNo};
        }

        // The last press shown (the selection moved), or given up waiting for it.
        const bool busy = g_injecting.load(std::memory_order_relaxed);
        bool waiting = false;
        if (g_sentAt >= 0)
        {
            if (selected >= 0 && selected != g_sentAt && !busy)
                g_sentAt = -1, g_intent.stuck = 0;
            else if (frameNo >= g_sentFrame + 10 && !busy)
                g_sentAt = -1, ++g_intent.stuck; // (a row the D-pad does not reach: given up after two presses in vain)
            else
                waiting = true;
        }
        if (g_intent.on)
        {
            Intent &in = g_intent;
            const int target = rowAt(in.x, in.y);
            std::lock_guard<std::mutex> lock(g_lock);
            if (target < 0 || in.presses > 24 || in.stuck >= 2 || (selected < 0 && frameNo > in.since + 30))
                in.on = false;
            else if (selected < 0 || waiting || busy || !g_inject.empty())
            {
                // (waiting: for a selection, for the last press to show)
            }
            else if (target == selected)
            {
                const Item &row = rows[static_cast<size_t>(target)];
                if (in.button == 1)
                    presses.push_back(row.value ? kPadRight : kPadCross);
                else if (in.button == 3)
                    presses.push_back(row.value ? kPadLeft : kPadTriangle);
                in.on = false;
            }
            else if (target >= gameRows && selected >= gameRows)
            {
                g_ui.row = target - gameRows; // between the port's rows: its cursor set
                g_sentAt = selected, g_sentFrame = frameNo, ++in.presses;
            }
            else
            {
                const Item &a = rows[static_cast<size_t>(selected)], &b = rows[static_cast<size_t>(target)];
                const uint16_t dir = std::fabs(a.y0 - b.y0) <= 4.0f ? (b.x0 > a.x0 ? kPadRight : kPadLeft)
                                                                     : (b.y0 > a.y0 ? kPadDown : kPadUp);
                g_inject.push_back(dir);
                g_injecting.store(true, std::memory_order_relaxed);
                g_sentAt = selected, g_sentFrame = frameNo, ++in.presses;
            }
        }
        if (!presses.empty())
        {
            std::lock_guard<std::mutex> lock(g_lock);
            g_inject.insert(g_inject.end(), presses.begin(), presses.end());
        }
        static const bool trace = std::getenv("COD5_MOUSE_TRACE") != nullptr;
        if (trace && (!m.clicks.empty() || g_intent.on || !presses.empty()))
            std::printf("[cod5:mouse] frame %llu cursor %.0f,%.0f rows %zu (game %d) selected %d intent %d target %.0f,%.0f presses %zu%c",
                        (unsigned long long)frameNo, m.x, m.y, rows.size(), gameRows, selected, g_intent.on ? g_intent.button : -1,
                        g_intent.x, g_intent.y, presses.size(), 10);
    }

    void filterMenu(std::vector<Draw> &draws)
    {
        const uint64_t frameNo = ++g_frames;
        if (!g_haveFonts)
            return;
        Seen seen = readFrame(draws);
        static const bool trace = std::getenv("COD5_MENU_TRACE") != nullptr;
        if (!seen.any)
            return; // (a frame without text: the last view stands until it is stale; the mouse's clicks wait)

        // The page, from its title (Times) and its rows (Verdana, between the title and the footer).
        const Line *title = nullptr;
        for (const Line &l : seen.lines)
            if (l.font == kTimes && l.y0 < 160 && (!title || l.y0 < title->y0))
                title = &l;
        Page page = Page::None;
        bool dialog = false;
        std::vector<const Line *> rows, values;
        for (const Line &l : seen.lines)
            if (l.key == "No" || l.key == "Yes" || l.key == "Acceptchanges?" || l.key == "Settingshavechanged.")
                dialog = true;
        bool centred = false;
        if (title && !dialog)
        {
            if (title->key == "OPTIONS")
                page = Page::MainOptions;
            else if (title->key == "Options")
                page = Page::PauseOptions;
            else if (title->key == "Paused")
                page = Page::Paused;
            else if (title->key == "VideoOptions")
                page = Page::Video;
            for (const Line &l : seen.lines)
            {
                if (l.font != kVerdana || &l == title || l.y0 <= title->y1 || l.y0 > 345)
                    continue;
                const uint32_t r = l.face & 0xff, g = (l.face >> 8) & 0xff;
                if (g > r + 0x20) // the pause menu's objectives (green, top left)
                    continue;
                rows.push_back(&l);
            }
            std::sort(rows.begin(), rows.end(), [](const Line *a, const Line *b) { return a->y0 < b->y0 || (a->y0 == b->y0 && a->x0 < b->x0); });
            // Two lines on one row: the label and its value (Video Options' "Display Mode ... Normal").
            // (the value may sit a little higher: "Normal" at 138, "Display Mode" at 140): the leftmost is the label.
            std::vector<const Line *> labels;
            for (size_t k = 0; k < rows.size();)
            {
                size_t end = k + 1;
                while (end < rows.size() && rows[end]->y0 - rows[k]->y0 < 4.0f)
                    ++end;
                size_t left = k;
                for (size_t j = k; j < end; ++j)
                    if (rows[j]->x0 < rows[left]->x0)
                        left = j;
                labels.push_back(rows[left]);
                for (size_t j = k; j < end; ++j)
                    if (j != left)
                        values.push_back(rows[j]);
                k = end;
            }
            rows = labels;
            if (!rows.empty())
            {
                const float mid = (rows.back()->x0 + rows.back()->x1) * 0.5f;
                centred = seen.bullets.empty() && std::fabs(mid - 256.0f) < 40.0f;
            }
            const bool expected = (page == Page::MainOptions && !rows.empty() && rows.back()->key == "Credits") ||
                                  (page == Page::PauseOptions && !rows.empty() && rows.back()->key == "VideoOptions") ||
                                  (page == Page::Paused && !rows.empty() && rows.back()->key == "QuitToMenu") ||
                                  (page == Page::Video && !rows.empty() && rows.front()->key == "DisplayMode");
            if (!expected)
                page = Page::None;
        }
        int selected = -1;
        const Bar *bar = nullptr;
        for (const Bar &b : seen.bars)
            for (size_t k = 0; k < rows.size(); ++k)
            {
                const float c = (rows[k]->y0 + rows[k]->y1) * 0.5f;
                if (c >= b.y0 && c <= b.y1)
                    selected = static_cast<int>(k), bar = &b;
            }

        Ui ui;
        {
            std::lock_guard<std::mutex> lock(g_lock);
            g_view = View{page, centred, static_cast<int>(rows.size()), selected, frameNo};
            ui = g_ui;
        }
        if (trace)
        {
            std::printf("[cod5:menu] frame %llu page %d rows %zu selected %d centred %d mode %d row %d:", (unsigned long long)frameNo,
                        static_cast<int>(page), rows.size(), selected, centred ? 1 : 0, static_cast<int>(ui.mode), ui.row);
            for (const Line &l : seen.lines)
                std::printf(" [%s%s @%.0f,%.0f %08x]", l.font == kTimes ? "T:" : "", l.text.c_str(), l.x0, l.y0, l.face);
            std::printf("\n");
        }
        if (page == Page::None || rows.empty())
            return mouseMenu(seen, PortRows{}, frameNo);
        const std::vector<std::string> mine = entries(page);
        if (mine.empty() && ui.mode == Mode::Game)
            return mouseMenu(seen, PortRows{}, frameNo);
        if (ui.mode != Mode::Game && ui.page != page)
            ui = Ui{};

        auto ownPageMode = [](Mode m) { return m == Mode::Cheats || m == Mode::Quit; };
        // The game's pieces to copy.
        Style st;
        const Line &lastRow = *rows.back();
        for (const Line *l : rows)
            if (!st.glyph && !l->draws.empty() && draws[l->draws.front()].vertices.size() == 12 &&
                isShadow(draws[l->draws.front()].vertices.front().rgba))
                st.glyph = &draws[l->draws.front()], st.rowScaleX = l->scaleX, st.rowScaleY = l->scaleY;
        if (!st.glyph)
            st.glyph = &draws[lastRow.draws.front()], st.rowScaleX = lastRow.scaleX, st.rowScaleY = lastRow.scaleY;
        if (title && !title->draws.empty())
            st.title = &draws[title->draws.front()], st.titleScaleX = title->scaleX, st.titleScaleY = title->scaleY;
        if (!values.empty())
            st.value = &draws[values.front()->draws.front()], st.valueScaleX = values.front()->scaleX,
            st.valueScaleY = values.front()->scaleY, st.valueX = values.front()->x0,
            st.valueCentre = (values.front()->x0 + values.front()->x1) * 0.5f;
        for (const size_t b : seen.bullets)
        {
            const Quad q = faceOf(draws[b]);
            if (q.y0 >= lastRow.y0 - 4 && q.y1 <= lastRow.y1 + 4)
                st.bullet = &draws[b];
        }
        // The bar is its draw's last quad (the pause menu's Video Options draws three black pieces of the page before it
        // in the same draw): only that quad is copied to the port's row, and only it is taken away.
        Draw barQuad;
        if (bar)
        {
            barQuad = draws[bar->draw];
            barQuad.vertices.erase(barQuad.vertices.begin(), barQuad.vertices.end() - 6);
            st.bar = &barQuad;
        }
        const float pitch = rows.size() >= 2 ? rows[rows.size() - 1]->y0 - rows[rows.size() - 2]->y0 : 25.0f;
        float rowPitch = std::clamp(pitch, 20.0f, 45.0f);
        // (rows that would reach the footer are drawn closer: Video Options' nine under Display Mode. The footer's Back /
        // Select is at 378 in the front end, 346 in the pause menu, where the last row ran into it.)
        if (!centred && !ownPageMode(ui.mode))
        {
            float limit = 345.0f;
            for (const Line &l : seen.lines)
                if ((l.key == "Back" || l.key == "Select") && l.y0 > lastRow.y1)
                    limit = std::min(limit, l.y0 - (lastRow.y1 - lastRow.y0) - 12.0f);
            const size_t count = entries(page).size();
            if (count > 0 && lastRow.y0 + rowPitch * static_cast<float>(count) > limit)
                rowPitch = std::max(20.0f, (limit - lastRow.y0) / static_cast<float>(count));
        }
        uint32_t grey = 0x80383838u;
        for (size_t k = 0; k < rows.size(); ++k)
            if (static_cast<int>(k) != selected)
                grey = rows[k]->face;

        std::vector<Draw> add;
        std::vector<bool> drop(draws.size(), false);
        const std::vector<Choice> shown = shownRows(ui.mode == Mode::Game ? Ui{Mode::Rows, page, 0} : ui);
        const bool ownPage = ui.mode == Mode::Cheats || ui.mode == Mode::Quit;
        const bool focus = ui.mode != Mode::Game;

        // Where the port's rows go: under the game's, or (its own page) in the game's rows' place.
        float y = ownPage ? rows.front()->y0 : lastRow.y0 + rowPitch;
        if (focus && bar) // the game's highlight moves to the port's row
        {
            std::vector<Vertex> &v = draws[bar->draw].vertices;
            if (v.size() > 6)
                v.resize(v.size() - 6);
            else
                drop[bar->draw] = true;
        }
        if (focus && selected >= 0)
            for (const size_t i : rows[selected]->draws)
                for (Vertex &v : draws[i].vertices)
                    if (!isShadow(v.rgba))
                        v.rgba = grey; // the game's selected row no longer pulses
        if (ownPage)
        {
            // The game's rows, values, bullets and bar give way to the port's page; its title is replaced.
            for (const Line *l : rows)
                for (const size_t i : l->draws)
                    drop[i] = true;
            for (const Line *l : values)
                for (const size_t i : l->draws)
                    drop[i] = true;
            for (const size_t b : seen.bullets)
                drop[b] = true;
            if (title)
            {
                for (const size_t i : title->draws)
                    drop[i] = true;
                const std::string name = ui.mode == Mode::Cheats ? "Cheats" : "Quit Game?";
                const float w = textWidth(kTimes, name, st.titleScaleX);
                const float x = title->x0 + (centred ? ((title->x1 - title->x0) - w) * 0.5f : 0.0f);
                drawText(add, *st.title, kTimes, name, x, title->y0, st.titleScaleX, st.titleScaleY, title->face);
            }
        }
        const float labelX = lastRow.x0;
        const float centre = (lastRow.x0 + lastRow.x1) * 0.5f;
        float bottom = y;
        PortRows port;
        port.selected = focus ? ui.row : -1;
        port.own = ownPage;
        for (size_t k = 0; k < shown.size(); ++k, y += rowPitch)
        {
            const Choice &c = shown[k];
            {
                const float h = lastRow.y1 - lastRow.y0, half = std::min(rowPitch * 0.5f, h * 0.5f + 4.0f);
                const float mid = y + h * 0.5f;
                port.rows.push_back({centred ? centre - 170.0f : labelX - 16.0f, mid - half,
                                     centred ? centre + 170.0f : labelX + 400.0f, mid + half, !c.values.empty(), 0});
            }
            const bool sel = focus && static_cast<int>(k) == ui.row;
            if (sel && st.bar && selected >= 0)
                add.push_back(moved(*st.bar, 0, y - rows[selected]->y0)); // (the bar keeps its place against its row)
            if (st.bullet && !centred)
                add.push_back(moved(*st.bullet, 0, y - lastRow.y0));
            const uint32_t face = sel ? pulse() : grey;
            if (centred && c.values.empty())
            {
                const float w = textWidth(kVerdana, c.label, st.rowScaleX);
                drawText(add, *st.glyph, kVerdana, c.label, centre - w * 0.5f, y, st.rowScaleX, st.rowScaleY, face);
            }
            else if (centred)
            {
                const float w = textWidth(kVerdana, c.label, st.rowScaleX);
                drawText(add, *st.glyph, kVerdana, c.label, centre - 12.0f - w, y, st.rowScaleX, st.rowScaleY, face);
            }
            else
                drawText(add, *st.glyph, kVerdana, c.label, labelX, y, st.rowScaleX, st.rowScaleY, face);
            if (!c.values.empty())
            {
                const std::string &v = c.values[std::clamp(c.value, 0, static_cast<int>(c.values.size()) - 1)];
                const Draw &like = st.value ? *st.value : *st.glyph;
                const float sx = st.value ? st.valueScaleX : st.rowScaleX, sy = st.value ? st.valueScaleY : st.rowScaleY;
                const float vx = centred                 ? centre + 12.0f
                                 : st.valueCentre >= 0.0f ? st.valueCentre - textWidth(kVerdana, v, sx) * 0.5f
                                                          : st.valueX;
                const float vy = y - (st.value ? (sy - st.rowScaleY) * g_fonts[kVerdana].cell * 0.5f : 0.0f);
                drawText(add, like, kVerdana, v, vx, vy, sx, sy, st.value ? 0x80808080u : face);
            }
            bottom = y + rowPitch;
        }

        // The main menu's dark panel (100 .. 300) stretched down to hold the port's rows.
        if (!centred && bottom > 300.0f)
            for (Draw &d : draws)
                if (d.material.textured && d.vertices.size() == 6)
                {
                    const Quad q = faceOf(d);
                    if (std::fabs(q.y0 - 100.0f) < 1.0f && std::fabs(q.y1 - 300.0f) < 1.0f && q.x1 - q.x0 > 600.0f)
                        for (Vertex &v : d.vertices)
                            if (v.y - kOriginY > 299.0f)
                                v.y = kOriginY + bottom + 4.0f;
                }

        std::vector<Draw> out;
        out.reserve(draws.size() + add.size());
        for (size_t i = 0; i < draws.size(); ++i)
        {
            if (!drop[i])
                out.push_back(std::move(draws[i]));
            if (i == seen.last)
                for (Draw &d : add)
                    out.push_back(std::move(d));
        }
        draws = std::move(out);
        mouseMenu(seen, port, frameNo);
    }

    } // namespace

    namespace
    {
        void addClick(float x, float y, int button)
        {
            std::lock_guard<std::mutex> lock(g_lock);
            g_mouse.clicks.push_back({x, y, button, g_frames.load()});
        }
        void moveTo(float x, float y)
        {
            std::lock_guard<std::mutex> lock(g_lock);
            g_mouse.inside = x >= 0.0f && x < 512.0f && y >= 0.0f && y < 448.0f;
            g_mouse.x = x, g_mouse.y = y;
            ++g_mouse.moved;
        }

        // COD5_MOUSE_SCRIPT=<game frame>:<x>,<y>[:L|R|U|D][;...]: the cursor moved to (x, y) of the frame as shown
        // (512 x 448), and a click there (L, R) or the wheel (U up, D down): the mouse in the menus by script.
        struct ScriptStep
        {
            uint64_t frame = 0;
            float x = 0, y = 0;
            char act = 0;
        };
        std::vector<ScriptStep> mouseScript()
        {
            std::vector<ScriptStep> out;
            const char *s = std::getenv("COD5_MOUSE_SCRIPT");
            while (s && *s)
            {
                ScriptStep st;
                char act = 0;
                unsigned long long f = 0;
                int used = 0;
                if (std::sscanf(s, "%llu:%f,%f%n", &f, &st.x, &st.y, &used) < 3)
                    break;
                s += used;
                if (*s == ':' && s[1])
                    act = s[1], s += 2;
                st.frame = f, st.act = act;
                out.push_back(st);
                while (*s && *s != ';')
                    ++s;
                if (*s == ';')
                    ++s;
            }
            return out;
        }

#ifdef COD5_WITH_WINDOW
        bozo::app::DevicePad *g_devices = nullptr;

        // The window's thread: the cursor and its clicks while a menu has the mouse (not captured, not the settings
        // window's), mapped from the window to the frame: the picture letterboxed at its shape (4:3, or 16:9 in
        // widescreen), the frame's 512 x 448 filling it.
        bool SDLCALL watchMouse(void *, SDL_Event *e)
        {
            if (!g_held.load(std::memory_order_relaxed))
                return true;
            SDL_WindowID id = 0;
            float wx = 0, wy = 0;
            int button = 0;
            switch (e->type)
            {
            case SDL_EVENT_MOUSE_MOTION:
                id = e->motion.windowID, wx = e->motion.x, wy = e->motion.y;
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                if (e->button.button != SDL_BUTTON_LEFT && e->button.button != SDL_BUTTON_RIGHT)
                    return true;
                id = e->button.windowID, wx = e->button.x, wy = e->button.y;
                button = e->button.button == SDL_BUTTON_LEFT ? 1 : 3;
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                if (e->wheel.y == 0.0f)
                    return true;
                id = e->wheel.windowID, wx = e->wheel.mouse_x, wy = e->wheel.mouse_y;
                button = e->wheel.y > 0.0f ? 4 : 5;
                break;
            default:
                return true;
            }
            SDL_Window *w = SDL_GetWindowFromID(id);
            if (!w || SDL_GetWindowRelativeMouseMode(w) || (g_devices && g_devices->settingsHoldMouse()))
                return true;
            int ww = 0, wh = 0;
            SDL_GetWindowSize(w, &ww, &wh);
            if (ww <= 0 || wh <= 0)
                return true;
            const float wide = bozo::app::pictureAspect();
            const float aspect = wide > 0.0f ? wide : 4.0f / 3.0f;
            float rw = static_cast<float>(ww), rh = static_cast<float>(wh);
            if (rw > rh * aspect)
                rw = rh * aspect;
            else
                rh = rw / aspect;
            const float x = (wx - (static_cast<float>(ww) - rw) * 0.5f) / rw * 512.0f;
            const float y = (wy - (static_cast<float>(wh) - rh) * 0.5f) / rh * 448.0f;
            if (button < 4)
                moveTo(x, y); // (the wheel is not a move: no hover)
            if (button)
                addClick(x, y, button);
            return true;
        }
#endif
    } // namespace

    void installMouse(void *devices)
    {
#ifdef COD5_WITH_WINDOW
        g_devices = static_cast<bozo::app::DevicePad *>(devices); // (the watch is added at the first frame: SDL is ready)
#else
        (void)devices;
#endif
    }

    void frame(uint8_t *ram, bool window, uint64_t gameFrame)
    {
        // The mouse's time: the front end (no level's view: the word at 0x5980c0, the camera MouseAim turns, is 0 there)
        // and a level's paused or cutscene frames (the player's control off: the word at 0x4d8f38). The cursor is then
        // free and its clicks go to the menus, not to the game's buttons (no fire); in play the window holds it again.
        {
            uint32_t view, blocked;
            std::memcpy(&view, ram + 0x5980c0u, 4);
            std::memcpy(&blocked, ram + 0x4d8f38u, 4);
            const bool held = view == 0 || blocked != 0;
#ifdef COD5_WITH_WINDOW
            static bool watching = false;
            if (g_devices && !watching)
                watching = SDL_AddEventWatch(&watchMouse, nullptr);
#endif
            if (g_held.exchange(held) != held)
            {
                static const bool trace = std::getenv("COD5_MOUSE_TRACE") != nullptr;
                if (trace)
                    std::printf("[cod5:mouse] game frame %llu: the cursor %s%c", (unsigned long long)gameFrame,
                                held ? "free (a menu's)" : "held (play)", 10);
#ifdef COD5_WITH_WINDOW
                if (g_devices)
                    g_devices->holdMouse(held);
#endif
                if (!held)
                {
                    std::lock_guard<std::mutex> lock(g_lock);
                    g_mouse.clicks.clear();
                    g_inject.clear();
                }
            }
            static const std::vector<ScriptStep> script = mouseScript();
            static size_t next = 0;
            while (next < script.size() && script[next].frame <= gameFrame)
            {
                const ScriptStep &st = script[next++];
                if (st.act != 'U' && st.act != 'D')
                    moveTo(st.x, st.y);
                if (st.act)
                    addClick(st.x, st.y, st.act == 'L' ? 1 : st.act == 'R' ? 3 : st.act == 'U' ? 4 : 5);
            }
        }
#ifdef COD5_WITH_WINDOW
        if (!window)
            return;
        static int shown = -1;
        static bool settingSeen = false, setting = false;
        static int posted = 0; // frames left for the settings to show the widescreen posted (they apply a frame or so later)
        static const bool forceWide = std::getenv("COD5_TEST_WIDE") != nullptr; // (a test: hidden runs' captures)
        if (forceWide)
            ram[kWidescreen] = 1;
        const bool wide = ram[kWidescreen] != 0;
        // The video settings' widescreen (F2's Video tab, video.ini) and the game's Display Mode kept in step: a change
        // of either is the other's.
        if (g_host.video)
        {
            const bool now = settingsNow().widescreen;
            if (!settingSeen)
                settingSeen = true, setting = now;
            if (posted > 0)
                posted = now == setting ? 0 : posted - 1;
            else if (now != setting)
            {
                setting = now;
                ram[kWidescreen] = now ? 1 : 0;
            }
            else if (wide != setting && shown >= 0)
            {
                bozo::app::video::Settings s = settingsNow();
                s.widescreen = wide;
                setting = wide;
                posted = 30;
                bozo::app::video::post(s, true);
            }
        }
        const bool on = ram[kWidescreen] != 0;
        if (static_cast<int>(on) != shown)
        {
            shown = on ? 1 : 0;
            bozo::app::setPictureAspect(on ? 16.0f / 9.0f : 0.0f);
            std::printf("[cod5:menu] Display Mode %s: the picture at %s\n", on ? "Widescreen" : "Normal", on ? "16:9" : "4:3");
        }
        // The frame rate: written each frame end while 60 (a level's load sets 30 again), 30 once when switched back.
        if (g_rate60.load() || g_rateChanged.exchange(false))
        {
            const float rate = g_rate60.load() ? 60.0f : 30.0f;
            std::memcpy(ram + kFrameRate, &rate, 4);
        }
        // The front end: no level's view.
        uint32_t view;
        std::memcpy(&view, ram + 0x5980c0u, 4);
        g_wide.store(on, std::memory_order_relaxed);
        g_squeeze.store(on && view == 0, std::memory_order_relaxed);
#else
        (void)ram;
        (void)window;
#endif
    }
} // namespace cod5::menu

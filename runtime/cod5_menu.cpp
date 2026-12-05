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
#include "cod5_menu.h"
#include "cod5_cheats.h"

#ifdef COD5_WITH_WINDOW
#include "bozo/app/video_settings.h"
#include "bozo/app/window.h"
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

            void read(uint32_t frame, int player, PadInputState &out) override
            {
                if (inner)
                    inner->read(frame, player, out);
                else
                    out = PadInputState{};
                if (player == 0 && frame != lastFrame)
                {
                    lastFrame = frame;
                    step(out.buttons);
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
    void filterMenu(std::vector<Draw> &draws)
    {
        const uint64_t frameNo = ++g_frames;
        if (!g_haveFonts)
            return;
        Seen seen = readFrame(draws);
        static const bool trace = std::getenv("COD5_MENU_TRACE") != nullptr;
        if (!seen.any)
            return; // (a frame without text: the last view stands until it is stale)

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
            return;
        const std::vector<std::string> mine = entries(page);
        if (mine.empty() && ui.mode == Mode::Game)
            return;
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
        for (size_t k = 0; k < shown.size(); ++k, y += rowPitch)
        {
            const Choice &c = shown[k];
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
    }

    } // namespace

    void frame(uint8_t *ram, bool window)
    {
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
        // The front end: no level's view (the word at 0x5980c0, the camera MouseAim turns, is 0 there).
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

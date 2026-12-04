// Call of Duty: World at War's drawing: the DMA chains Asura's renderer starts, read into the native renderer's draws
// (runtime/cod5_gs.cpp), and the textures it uploads (runtime/cod5_tex.cpp).
#pragma once
#include "bozo/libs/libraries.h"
#include "bozo/port.h"
#include "bozo/render/renderer.h"
#include "bozo/render/texture.h"
#include "bozo/state.h"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace cod5::tex
{
    std::shared_ptr<const bozo::render::Texture> fromTex0(uint64_t tex0);
    // The 256 colours an 8-bit TEX0's palette holds as a 256 x 1 texture (entry i at x = i): a palette lookup's table.
    std::shared_ptr<const bozo::render::Texture> paletteRow(uint64_t tex0);
    void upload(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg, const uint8_t *texels, size_t bytes);
    bool copyLocal(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg);
    bool download(uint32_t sbp, uint32_t sbw, uint32_t psm, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t *out,
                  size_t bytes);
    void setTexa(uint64_t texa);
    void setTexclut(uint64_t texclut);
    bool loadClut(uint64_t tex0);
    void dumpMemory(const char *path);
    void state(bozo::state::Archive &a);
    void install(bozo::port::Registry &registry);
} // namespace cod5::tex

namespace cod5::gs
{
    // The VIF1 and GIF transfers the game starts read natively (Libraries::dmaStarted), the frame published at sceGsSyncV.
    void install(bozo::port::Registry &registry, bozo::libs::Libraries &libraries, uint8_t *ram, Runtime *rt);
    // A movie picture shown as the whole frame (runtime/cod5_movie.cpp), in place of the game's frame being built.
    void showPicture(std::shared_ptr<const bozo::render::Texture> picture);
    // The drawing threads' work finished and the threads ended (at the run's end, before the statics go).
    void shutdown();
    // The GS registers, for a save state (both stages' work done first); a load drops the frame being built.
    void state(bozo::state::Archive &a);
} // namespace cod5::gs

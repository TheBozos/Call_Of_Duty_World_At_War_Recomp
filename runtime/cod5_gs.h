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
#include <vector>

namespace cod5::tex
{
    std::shared_ptr<const bozo::render::Texture> fromTex0(uint64_t tex0);
    // The same with its mip levels 1..levels (Texture::levels) read where MIPTBP1 (1-3) and MIPTBP2 (4-6) put them: fewer
    // when a level was never written.
    std::shared_ptr<const bozo::render::Texture> fromTex0(uint64_t tex0, uint32_t levels, uint64_t miptbp1, uint64_t miptbp2);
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
    // A draw of the frame being built, as the GS stage made it (published at the frame's end).
    struct Draw
    {
        float clip[4];
        bozo::render::Material material;
        std::vector<bozo::render::Vertex> vertices;
        std::shared_ptr<const bozo::render::Texture> texture;
        uint64_t frame = 0; // FRAME_n it drew into
        uint64_t test = 0, zbuf = 0; // TEST_n, ZBUF_n (for the draw dump)
        uint32_t source = 0xffffffffu; // the VU1 program and entry that kicked it (0xffffffff: a DMA chain)
        uint64_t call = 0; // the VU1 call's number (COD5_VU1_TRACE_CALL)
        uint64_t tex1 = 0; // TEX1_n (for the draw dump)
    };

    // The VIF1 and GIF transfers the game starts read natively (Libraries::dmaStarted), the frame published at sceGsSyncV.
    void install(bozo::port::Registry &registry, bozo::libs::Libraries &libraries, uint8_t *ram, Runtime *rt);
    // A movie picture shown as the whole frame (runtime/cod5_movie.cpp), in place of the game's frame being built.
    void showPicture(std::shared_ptr<const bozo::render::Texture> picture);
    // The drawing threads' work finished and the threads ended (at the run's end, before the statics go).
    void shutdown();
    // The GS registers, for a save state (both stages' work done first); a load drops the frame being built.
    void state(bozo::state::Archive &a);
} // namespace cod5::gs

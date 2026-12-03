// The movies played natively at Asura_PS2_FMV::Play (runtime/cod5_movie.cpp).
#pragma once
#include "bozo/port.h"

namespace cod5::movie
{
    // Whether movies are played (COD5_MOVIES, else when the run follows the host's clock).
    bool enabled(Runtime *rt);
    // Plays the PSS at the game's path to its end or until skipped; false when it could not be played.
    bool play(Runtime *rt, R5900Context *ctx, const char *guestPath);
    // Whether one is playing now (save states wait until it ends).
    bool playing();
} // namespace cod5::movie

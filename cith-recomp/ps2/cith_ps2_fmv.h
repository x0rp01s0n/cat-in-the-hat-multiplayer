#pragma once

// Native movie player for the disc's PSS movies (MPEG-2 video + interleaved PCM audio).
//
// The stock player decodes on the EE game thread through the emulated CD stream, sceMpeg* and IPU,
// uploads every picture as 16 px wide IMAGE strips and pushes the audio through the IOP into the SPU2.
// This player reads the PSS file from the host disc folder on its own thread, decodes it with the
// FFmpeg decoder the build already links, plays the PCM on its own host audio stream and hands the
// game thread the picture that belongs to the audio clock. The game thread only draws that picture.

#include <cstdint>
#include <filesystem>

namespace cith::fmv
{
    // CITH_PS2_FMV_EMULATED=1 keeps the stock (emulated) movie path.
    bool nativeEnabled();

    // Starts playback of `file`. False if it cannot be read or holds no MPEG-2 video;
    // the caller then falls back to the stock player.
    bool open(const std::filesystem::path &file);
    // Stops playback at once (skip or end) and logs the playback statistics.
    void close();
    bool active();

    struct Picture
    {
        int width = 0;
        int height = 0;
        const uint8_t *y = nullptr; // width x height
        const uint8_t *u = nullptr; // width/2 x height/2
        const uint8_t *v = nullptr; // width/2 x height/2
        uint64_t serial = 0;        // changes whenever a new picture is shown
    };

    struct Status
    {
        bool hasPicture = false;
        bool ended = false;
        double clockSeconds = 0.0; // playback position (audio clock when the movie has sound)
    };

    // Game thread, once per guest frame: advances to the picture due at the playback clock.
    // The returned planes stay valid until the next update() or close().
    Status update(Picture &out);
}

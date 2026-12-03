// The movies (FMV/NTSC/*.PSS), played natively where Asura_PS2_FMV::Play (0x245450) would call the movie DLL
// (MISC/MPEG_DLL.ASR, never loaded: docs/RECOMP_NOTES.md). The PSS is read from the disc image and demuxed here. Its
// video goes to BozoEngine's MPEG-2 decoder (FFmpeg), and each picture is shown for two game frames (29.97 a second).
// Its sound is Sony's PCM in private stream 1 (an SShd header: 48 kHz, 2 channels, 512-byte interleave). The stream has
// one sub-stream per language, and sub-stream 0 goes to the port's audio stream. Start or Cross skips, as the game's player does.
#include "cod5_movie.h"
#include "cod5_gs.h"

#include "bozo/libs/libraries.h"
#include "bozo/libs/mpeg.h"
#include "bozo/port.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace cod5::movie
{
    namespace
    {
        uint32_t le32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }

        // The game's path ("cdrom0:\FMV\NTSC\L1.PSS;1", or without the device) as the disc image's: no device, no version,
        // forward slashes, upper case.
        std::string discPath(const char *path)
        {
            std::string p = path;
            if (const size_t colon = p.find(':'); colon != std::string::npos)
                p = p.substr(colon + 1);
            if (const size_t semi = p.find(';'); semi != std::string::npos)
                p = p.substr(0, semi);
            for (char &c : p)
                c = c == '\\' ? '/' : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            while (!p.empty() && p.front() == '/')
                p.erase(p.begin());
            return p;
        }

        // The PSS demuxed as it is read: the video elementary stream cut into coded pictures (each from its first
        // sequence or GOP header, else its picture header), the sound as interleaved 16-bit frames.
        struct Demux
        {
            std::vector<uint8_t> file;
            size_t at = 0;
            std::vector<uint8_t> es;          // video bytes not yet given to the decoder
            size_t scanned = 0, cut = 0;      // es: scanned for start codes; where the current picture begins
            bool pictureSeen = false, headerOpen = false;
            std::deque<std::vector<uint8_t>> pictures; // coded pictures ready for the decoder
            bool soundHeader = false;
            uint32_t channels = 0, interleave = 0;
            std::vector<uint8_t> soundCarry;
            std::vector<int16_t> sound;       // frames demuxed, not yet given to the audio stream

            bool ended() const { return at >= file.size(); }

            void scan()
            {
                size_t i = scanned;
                while (i + 4 <= es.size())
                {
                    if (es[i] == 0 && es[i + 1] == 0 && es[i + 2] == 1)
                    {
                        const uint8_t code = es[i + 3];
                        const bool header = code == 0xB3 || code == 0xB8;
                        if ((header || code == 0x00) && pictureSeen && !(code == 0x00 && headerOpen))
                        {
                            pictures.emplace_back(es.begin() + static_cast<std::ptrdiff_t>(cut), es.begin() + static_cast<std::ptrdiff_t>(i));
                            cut = i;
                            pictureSeen = false;
                        }
                        if (header)
                            headerOpen = true;
                        else if (code == 0x00)
                        {
                            pictureSeen = true;
                            headerOpen = false;
                        }
                        i += 4;
                    }
                    else
                        ++i;
                }
                scanned = i;
                if (cut > (1u << 20))
                {
                    es.erase(es.begin(), es.begin() + static_cast<std::ptrdiff_t>(cut));
                    scanned -= cut;
                    cut = 0;
                }
            }

            void finish()
            {
                if (pictureSeen && cut < es.size())
                    pictures.emplace_back(es.begin() + static_cast<std::ptrdiff_t>(cut), es.end());
                pictureSeen = false;
                cut = es.size();
            }

            void soundPacket(const uint8_t *payload, size_t bytes)
            {
                // The sub-stream header (0xff 0xa0 0 n): each n is a language's whole soundtrack (the logos carry three
                // identical ones, the level movies two that differ). The NTSC disc's English is 0.
                if (bytes < 4 || payload[3] != 0)
                    return;
                const uint8_t *p = payload + 4;
                size_t n = bytes - 4;
                if (!soundHeader && n >= 40 && std::memcmp(p, "SShd", 4) == 0)
                {
                    channels = le32(p + 16);
                    interleave = le32(p + 20);
                    soundHeader = true;
                    const size_t header = 8 + le32(p + 4) + 8; // SShd and its size, then "SSbd" and its size
                    p += header;
                    n -= std::min(n, header);
                }
                if (!soundHeader || channels != 2 || interleave < 2)
                    return;
                soundCarry.insert(soundCarry.end(), p, p + n);
                const size_t block = static_cast<size_t>(interleave) * channels;
                const size_t blocks = soundCarry.size() / block, perChannel = interleave / 2;
                for (size_t b = 0; b < blocks; ++b)
                    for (size_t i = 0; i < perChannel; ++i)
                        for (size_t c = 0; c < channels; ++c)
                        {
                            const uint8_t *q = soundCarry.data() + b * block + c * interleave + i * 2;
                            sound.push_back(static_cast<int16_t>(q[0] | (q[1] << 8)));
                        }
                soundCarry.erase(soundCarry.begin(), soundCarry.begin() + static_cast<std::ptrdiff_t>(blocks * block));
            }

            // The next pack or packet; false at the end (or on bytes that are not a stream).
            bool step()
            {
                const uint8_t *d = file.data();
                const size_t size = file.size();
                if (at + 4 > size)
                {
                    at = size;
                    return false;
                }
                if (!(d[at] == 0 && d[at + 1] == 0 && d[at + 2] == 1))
                {
                    ++at; // resynchronise
                    return true;
                }
                const uint8_t id = d[at + 3];
                if (id == 0xBA)
                {
                    if (at + 14 > size)
                    {
                        at = size;
                        return false;
                    }
                    at += (d[at + 4] & 0xC0) == 0x40 ? 14u + (d[at + 13] & 7u) : 12u; // MPEG-2, else MPEG-1's pack
                    return true;
                }
                if (id == 0xB9)
                {
                    at = size;
                    return false;
                }
                if (at + 6 > size)
                {
                    at = size;
                    return false;
                }
                const size_t length = (static_cast<size_t>(d[at + 4]) << 8) | d[at + 5];
                const size_t start = at + 6, end = std::min(size, start + length);
                at = end;
                if ((id == 0xE0 || id == 0xBD) && end > start + 3 && (d[start] & 0xC0) == 0x80)
                {
                    const size_t payload = start + 3 + d[start + 2];
                    if (payload > end)
                        return true;
                    if (id == 0xE0)
                    {
                        es.insert(es.end(), d + payload, d + end);
                        scan();
                    }
                    else
                        soundPacket(d + payload, end - payload);
                }
                return true;
            }
        };

        bool readFile(Runtime *rt, const std::string &path, std::vector<uint8_t> &out)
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

        // RGBA (alpha 0x80) from a decoded 4:2:0 picture, BT.601 video range as libmpeg's IPU conversion.
        void toRgba(const bozo::libs::YuvPicture &p, std::vector<uint32_t> &out)
        {
            const int w = p.width, h = p.height;
            out.resize(static_cast<size_t>(w) * h);
            auto clamp = [](int v) { return static_cast<uint32_t>(v < 0 ? 0 : v > 255 ? 255 : v); };
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                {
                    const int Y = p.y[static_cast<size_t>(y) * w + x];
                    const size_t ci = static_cast<size_t>(y / 2) * (w / 2) + x / 2;
                    const int U = p.u[ci] - 128, V = p.v[ci] - 128;
                    const int l = (9539 * (Y - 16)) >> 13;
                    const uint32_t r = clamp(l + ((13074 * V) >> 13));
                    const uint32_t g = clamp(l + ((-3210 * U) >> 13) + ((-6660 * V) >> 13));
                    const uint32_t b = clamp(l + ((16524 * U) >> 13));
                    out[static_cast<size_t>(y) * w + x] = r | g << 8 | b << 16 | 0x80u << 24;
                }
        }

        uint16_t padButtons(Runtime *rt)
        {
            bozo::libs::Libraries &l = bozo::port::libraries(rt);
            if (!l.pad.input)
                return 0;
            bozo::libs::PadInputState s;
            l.pad.input->read(l.framesEnded, 0, s);
            return s.buttons;
        }
    } // namespace

    namespace
    {
        bool g_playing = false;
    }
    bool playing() { return g_playing; }

    bool enabled(Runtime *rt)
    {
        // COD5_MOVIES=1 plays them, 0 skips them; by default they play when the run follows the host's clock (a window
        // with sound), and a headless run (whose pad scripts count frames from boot) skips them.
        if (const char *e = std::getenv("COD5_MOVIES"))
            return e[0] == '1';
        return bozo::port::realTime(rt);
    }

    bool play(Runtime *rt, R5900Context *ctx, const char *guestPath)
    {
        const std::string path = discPath(guestPath);
        auto decoder = bozo::libs::makeVideoDecoder();
        if (!decoder)
        {
            std::printf("[cod5:movie] %s: no MPEG decoder in this build (FFmpeg), not played\n", path.c_str());
            return false;
        }
        Demux m;
        if (!readFile(rt, path, m.file))
        {
            std::printf("[cod5:movie] %s: not found on the disc\n", path.c_str());
            return false;
        }
        std::printf("[cod5:movie] %s: playing (%zu bytes)\n", path.c_str(), m.file.size());
        bozo::audio::PortStream &audio = bozo::port::audioStream(rt);
        audio.clear();
        const uint16_t skipButtons = bozo::libs::kPadStart | bozo::libs::kPadCross;
        uint16_t held = padButtons(rt); // buttons already down when it starts do not skip it
        g_playing = true;
        auto texture = std::make_shared<bozo::render::Texture>();
        uint64_t pictures = 0, version = 0;
        bool skipped = false, flushed = false;
        bozo::libs::YuvPicture picture;
        for (;;)
        {
            // Demux until the decoder has a picture out (or the stream ends).
            bool have = decoder->next(picture);
            while (!have)
            {
                if (!m.pictures.empty())
                {
                    decoder->picture(m.pictures.front().data(), m.pictures.front().size());
                    m.pictures.pop_front();
                }
                else if (!m.ended())
                {
                    for (int k = 0; k < 64 && m.pictures.empty() && m.step(); ++k)
                    {
                    }
                    if (m.ended())
                        m.finish();
                }
                else if (!flushed)
                {
                    decoder->flush();
                    flushed = true;
                }
                else
                    break;
                have = decoder->next(picture);
            }
            if (!have)
                break;
            // The sound demuxed so far to the mixer (what does not fit waits; more than 4 s waiting is dropped: a run
            // with no audio device does not take it).
            if (!m.sound.empty())
            {
                const size_t taken = audio.push(m.sound.data(), m.sound.size() / 2);
                m.sound.erase(m.sound.begin(), m.sound.begin() + static_cast<std::ptrdiff_t>(taken * 2));
                if (m.sound.size() > 2u * 48000u * 4u)
                    m.sound.erase(m.sound.begin(), m.sound.end() - 2u * 48000u * 4u);
            }
            auto next = std::make_shared<bozo::render::Texture>();
            next->width = static_cast<uint32_t>(picture.width);
            next->height = static_cast<uint32_t>(picture.height);
            next->key = 0x636f64356d6f7669ull; // "cod5movi"
            next->version = ++version;
            toRgba(picture, next->rgba);
            texture = next;
            ++pictures;
            for (int field = 0; field < 2 && !skipped; ++field)
            {
                cod5::gs::showPicture(texture);
                bozo::port::frameEnd(rt, ctx);
                const uint16_t now = padButtons(rt);
                if (now & skipButtons & ~held)
                    skipped = true;
                held = now;
            }
            if (skipped)
                break;
        }
        g_playing = false;
        if (skipped)
            audio.clear();
        std::printf("[cod5:movie] %s: %s after %llu pictures\n", path.c_str(), skipped ? "skipped" : "ended",
                    (unsigned long long)pictures);
        return true;
    }
} // namespace cod5::movie

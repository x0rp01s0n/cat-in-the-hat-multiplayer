#include "cith_ps2_fmv.h"

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include <libswscale/swscale.h>
}

#include "raylib.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Runtime master volume (Settings > Sound), applied to the SPU2 output as well.
float ps2_get_master_volume();

namespace cith::fmv
{
    namespace
    {
        using SteadyClock = std::chrono::steady_clock;

        // Decoded pictures kept ahead of the clock (~1 s at 25 fps, 460 KB each at 640x480).
        constexpr size_t kVideoRingFrames = 24u;
        constexpr size_t kAudioRingSeconds = 4u;
        // Audio starts once this much is queued, so the clock never stutters at the start of a movie.
        constexpr double kAudioPrebufferSeconds = 0.1;
        // The audio callback runs ahead of the speaker by about one device period (bursts average out).
        constexpr double kAudioOutputLatency = 0.02;
        constexpr size_t kReadChunk = 256u * 1024u;
        // Share of the clock-to-audio error corrected per game frame (time constant ~0.4 s at 50 Hz).
        constexpr double kClockPull = 0.05;

        double secondsSince(SteadyClock::time_point t0, SteadyClock::time_point t1)
        {
            return std::chrono::duration<double>(t1 - t0).count();
        }

        bool envFlag(const char *name)
        {
            const char *v = std::getenv(name);
            return v && v[0] != '\0' && v[0] != '0';
        }

        uint32_t rd32le(const uint8_t *p)
        {
            return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) |
                   (static_cast<uint32_t>(p[2]) << 16u) | (static_cast<uint32_t>(p[3]) << 24u);
        }

        struct Frame
        {
            int width = 0;
            int height = 0;
            double t = 0.0;   // presentation time, seconds from the first picture
            double dur = 0.04;
            std::vector<uint8_t> y, u, v;
        };

        // Single producer (decoder thread), single consumer (host audio callback), stereo int16.
        class AudioRing
        {
        public:
            void init(size_t frames)
            {
                m_buf.assign(frames * 2u, 0);
                m_cap = frames;
                m_read.store(0u);
                m_write.store(0u);
            }
            size_t available() const
            {
                return static_cast<size_t>(m_write.load(std::memory_order_acquire) -
                                           m_read.load(std::memory_order_acquire));
            }
            size_t space() const { return m_cap - available(); }
            size_t push(const int16_t *src, size_t frames)
            {
                const uint64_t w = m_write.load(std::memory_order_relaxed);
                const size_t n = std::min(frames, space());
                for (size_t i = 0; i < n; ++i)
                {
                    const size_t idx = static_cast<size_t>((w + i) % m_cap);
                    m_buf[idx * 2u] = src[i * 2u];
                    m_buf[idx * 2u + 1u] = src[i * 2u + 1u];
                }
                m_write.store(w + n, std::memory_order_release);
                return n;
            }
            size_t pop(int16_t *dst, size_t frames)
            {
                const uint64_t r = m_read.load(std::memory_order_relaxed);
                const size_t n = std::min(frames, available());
                for (size_t i = 0; i < n; ++i)
                {
                    const size_t idx = static_cast<size_t>((r + i) % m_cap);
                    dst[i * 2u] = m_buf[idx * 2u];
                    dst[i * 2u + 1u] = m_buf[idx * 2u + 1u];
                }
                m_read.store(r + n, std::memory_order_release);
                return n;
            }

        private:
            std::vector<int16_t> m_buf;
            size_t m_cap = 1u;
            std::atomic<uint64_t> m_read{0u};
            std::atomic<uint64_t> m_write{0u};
        };

        struct AudioFormat
        {
            bool valid = false;
            uint32_t type = 0u; // 1 = PCM16 little endian, 0 = PCM16 big endian
            uint32_t rate = 48000u;
            uint32_t channels = 2u;
            uint32_t interleave = 0x200u;
        };

        struct Session
        {
            std::filesystem::path file;
            std::string name;
            AudioFormat audioFmt;
            bool hasAudio = false;

            std::thread thread;
            std::atomic<bool> stop{false};
            std::atomic<bool> eof{false};
            std::atomic<bool> failed{false};

            // Video ring: decoder thread -> game thread.
            std::mutex mutex;
            std::condition_variable cv;
            std::deque<std::unique_ptr<Frame>> ready;
            std::vector<std::unique_ptr<Frame>> freeFrames;
            std::unique_ptr<Frame> current;
            uint64_t serial = 0u;

            // PTS of the first video and audio packet (90 kHz), -1 until seen.
            std::atomic<int64_t> firstVideoPts{-1};
            std::atomic<int64_t> firstAudioPts{-1};

            // Audio: decoder thread -> host audio callback.
            AudioRing ring;
            std::atomic<bool> audioEof{false};
            std::atomic<bool> audioRunning{false};
            std::atomic<uint64_t> played{0u};
            std::atomic<uint32_t> lastCallbackFrames{0u};
            std::atomic<uint64_t> underruns{0u};

            // Game-thread clock state.
            bool clockStarted = false;
            bool audioLocked = false;
            // Clock minus audio position while locked (includes the device's burst sawtooth).
            double avErrSum = 0.0;
            uint64_t avErrCount = 0u;
            double avErrMax = 0.0;
            double clock = 0.0;
            double anchorClock = 0.0;
            SteadyClock::time_point anchorTime{};
            SteadyClock::time_point openTime{};

            // Statistics.
            std::atomic<uint64_t> decoded{0u};
            std::atomic<uint64_t> overflowDropped{0u};
            uint64_t shown = 0u;
            uint64_t skipped = 0u;
            double maxLate = 0.0;
            double mediaEnd = 0.0;
            bool loggedEnd = false;
            SteadyClock::time_point perfTime{};
            uint64_t perfShown = 0u;
            uint64_t perfUnderruns = 0u;
        };

        std::unique_ptr<Session> g_session;
        std::atomic<Session *> g_audioSession{nullptr};
        bool g_streamReady = false;
        AudioStream g_stream{};
        uint32_t g_streamRate = 0u;
        uint32_t g_streamChannels = 0u;

        // CITH_FMV_CAPTURE=<file.raw>: the movie audio exactly as handed to the device (s16le stereo).
        std::FILE *g_captureFile = nullptr;

        int64_t nowNs()
        {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(SteadyClock::now().time_since_epoch()).count();
        }

        bool hostOutputMuted()
        {
            static const bool muted = []() {
                const char *v = std::getenv("CITH_PS2_MUTE_OUTPUT");
                return v && v[0] != '\0' && std::strcmp(v, "0") != 0;
            }();
            return muted;
        }

        void audioCallback(void *buffer, unsigned int frames)
        {
            auto *out = static_cast<int16_t *>(buffer);
            Session *s = g_audioSession.load(std::memory_order_acquire);
            if (!s)
            {
                std::memset(out, 0, static_cast<size_t>(frames) * 4u);
                return;
            }
            const bool eof = s->audioEof.load(std::memory_order_acquire);
            if (!s->audioRunning.load(std::memory_order_relaxed))
            {
                const size_t need = static_cast<size_t>(kAudioPrebufferSeconds * s->audioFmt.rate);
                if (s->ring.available() < need && !eof)
                {
                    std::memset(out, 0, static_cast<size_t>(frames) * 4u);
                    return;
                }
                s->audioRunning.store(true, std::memory_order_release);
            }
            const size_t got = s->ring.pop(out, frames);
            if (got < frames)
            {
                std::memset(out + got * 2u, 0, static_cast<size_t>(frames - got) * 4u);
                if (!eof)
                    s->underruns.fetch_add(1u, std::memory_order_relaxed);
            }
            if (std::FILE *cap = g_captureFile)
                std::fwrite(out, 4u, frames, cap);
            s->played.fetch_add(got, std::memory_order_release);
            s->lastCallbackFrames.store(frames, std::memory_order_relaxed);

            const float gain = ps2_get_master_volume();
            if (hostOutputMuted() || gain <= 0.0001f)
            {
                std::memset(out, 0, static_cast<size_t>(frames) * 4u);
            }
            else if (gain < 0.9999f)
            {
                const int32_t q15 = static_cast<int32_t>(std::max(0.0f, gain) * 32768.0f + 0.5f);
                for (size_t i = 0; i < got * 2u; ++i)
                    out[i] = static_cast<int16_t>((static_cast<int32_t>(out[i]) * q15) >> 15);
            }
        }

        // ---- PSS parsing -------------------------------------------------------------------------

        // "SShd" header of the PCM track: tag, size (0x18), type, rate, channels, interleave, loop, loop.
        bool parseAudioHeader(const uint8_t *p, size_t n, AudioFormat &fmt, size_t &headerBytes)
        {
            if (n < 8u || std::memcmp(p, "SShd", 4) != 0)
                return false;
            const uint32_t size = rd32le(p + 4);
            if (size < 16u || n < 8u + size + 8u)
                return false;
            fmt.type = rd32le(p + 8);
            fmt.rate = rd32le(p + 12);
            fmt.channels = rd32le(p + 16);
            fmt.interleave = rd32le(p + 20);
            const uint8_t *bd = p + 8u + size;
            if (std::memcmp(bd, "SSbd", 4) != 0)
                return false;
            headerBytes = 8u + size + 8u;
            fmt.valid = (fmt.type == 0u || fmt.type == 1u) && fmt.rate >= 8000u && fmt.rate <= 96000u &&
                        (fmt.channels == 1u || fmt.channels == 2u) && fmt.interleave >= 2u &&
                        (fmt.interleave % 2u) == 0u && fmt.interleave <= 0x10000u;
            return true;
        }

        int64_t readPts(const uint8_t *b)
        {
            return (static_cast<int64_t>((b[0] >> 1) & 7u) << 30) | (static_cast<int64_t>(b[1]) << 22) |
                   (static_cast<int64_t>(b[2] >> 1) << 15) | (static_cast<int64_t>(b[3]) << 7) |
                   static_cast<int64_t>(b[4] >> 1);
        }

        // Demuxes a PSS (MPEG-2 program stream): video PES 0xE0, Sony PCM in private stream 1 (0xBD,
        // 4 byte sub header 0xFF 0xA0 xx xx). Calls onVideo/onAudio with PES payloads.
        template <typename VideoFn, typename AudioFn>
        class PssDemuxer
        {
        public:
            PssDemuxer(VideoFn v, AudioFn a) : m_video(v), m_audio(a) {}

            // Parses as many complete packets as `buf` holds; returns the bytes consumed.
            size_t parse(const uint8_t *buf, size_t n, bool atEof)
            {
                size_t pos = 0;
                while (pos + 4u <= n)
                {
                    if (buf[pos] != 0 || buf[pos + 1] != 0 || buf[pos + 2] != 1)
                    {
                        ++pos;
                        continue;
                    }
                    const uint8_t id = buf[pos + 3];
                    if (id == 0xB9)
                    {
                        pos += 4u;
                        continue;
                    }
                    if (id == 0xBA)
                    {
                        if (pos + 14u > n)
                            break;
                        if ((buf[pos + 4] & 0xC0u) == 0x40u)
                        {
                            const size_t len = 14u + (buf[pos + 13] & 7u);
                            if (pos + len > n)
                                break;
                            pos += len;
                        }
                        else
                        {
                            pos += 12u; // MPEG-1 pack header
                        }
                        continue;
                    }
                    if (id < 0xBB)
                    {
                        ++pos; // slice/picture start codes never sit at pack level: resync
                        continue;
                    }
                    if (pos + 6u > n)
                        break;
                    const size_t len = (static_cast<size_t>(buf[pos + 4]) << 8u) | buf[pos + 5];
                    if (pos + 6u + len > n)
                    {
                        if (atEof)
                            return n;
                        break;
                    }
                    const uint8_t *body = buf + pos + 6u;
                    if ((id & 0xF0u) == 0xE0u || id == 0xBD)
                        handlePes(id, body, len);
                    pos += 6u + len;
                }
                return atEof ? n : pos;
            }

        private:
            void handlePes(uint8_t id, const uint8_t *body, size_t len)
            {
                if (len < 3u || (body[0] & 0xC0u) != 0x80u)
                    return; // PSS uses MPEG-2 PES headers only
                const size_t hdr = 3u + body[2];
                if (hdr > len)
                    return;
                int64_t pts = -1;
                if ((body[1] & 0x80u) != 0u && body[2] >= 5u)
                    pts = readPts(body + 3);
                const uint8_t *payload = body + hdr;
                size_t size = len - hdr;
                if ((id & 0xF0u) == 0xE0u)
                {
                    if (m_videoId == 0u)
                        m_videoId = id;
                    if (id == m_videoId)
                        m_video(payload, size, pts);
                    return;
                }
                if (size < 4u || payload[0] != 0xFFu)
                    return;
                const uint8_t sub = payload[1];
                if (m_audioSub < 0)
                    m_audioSub = sub;
                if (sub == static_cast<uint8_t>(m_audioSub))
                    m_audio(payload + 4u, size - 4u, pts);
            }

            VideoFn m_video;
            AudioFn m_audio;
            uint8_t m_videoId = 0u;
            int m_audioSub = -1;
        };

        // ---- Decoder thread ------------------------------------------------------------------------

        class Decoder
        {
        public:
            explicit Decoder(Session &s) : m_s(s) {}

            ~Decoder()
            {
                if (m_sws)
                    sws_freeContext(m_sws);
                if (m_frame)
                    av_frame_free(&m_frame);
                if (m_packet)
                    av_packet_free(&m_packet);
                if (m_parser)
                    av_parser_close(m_parser);
                if (m_ctx)
                    avcodec_free_context(&m_ctx);
            }

            bool init()
            {
                const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_MPEG2VIDEO);
                if (!codec)
                    return false;
                m_parser = av_parser_init(AV_CODEC_ID_MPEG2VIDEO);
                m_ctx = avcodec_alloc_context3(codec);
                m_frame = av_frame_alloc();
                m_packet = av_packet_alloc();
                if (!m_parser || !m_ctx || !m_frame || !m_packet)
                    return false;
                return avcodec_open2(m_ctx, codec, nullptr) >= 0;
            }

            void run()
            {
                std::FILE *f = std::fopen(m_s.file.string().c_str(), "rb");
                if (!f)
                {
                    m_s.failed.store(true);
                    finish();
                    return;
                }
                auto onVideo = [this](const uint8_t *p, size_t n, int64_t pts) { feedVideo(p, n, pts); };
                auto onAudio = [this](const uint8_t *p, size_t n, int64_t pts) { feedAudio(p, n, pts); };
                PssDemuxer<decltype(onVideo), decltype(onAudio)> demux(onVideo, onAudio);

                std::vector<uint8_t> buf;
                buf.reserve(kReadChunk * 2u);
                bool fileEof = false;
                while (!m_s.stop.load(std::memory_order_relaxed))
                {
                    if (!fileEof)
                    {
                        const size_t old = buf.size();
                        buf.resize(old + kReadChunk);
                        const size_t got = std::fread(buf.data() + old, 1, kReadChunk, f);
                        buf.resize(old + got);
                        if (got < kReadChunk)
                            fileEof = true;
                    }
                    const size_t used = demux.parse(buf.data(), buf.size(), fileEof);
                    buf.erase(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(used));
                    if (fileEof)
                        break;
                }
                std::fclose(f);
                if (!m_s.stop.load(std::memory_order_relaxed))
                    flushVideo();
                finish();
            }

        private:
            void finish()
            {
                m_s.audioEof.store(true, std::memory_order_release);
                {
                    std::lock_guard<std::mutex> lock(m_s.mutex);
                    m_s.mediaEnd = m_videoTime;
                }
                m_s.eof.store(true, std::memory_order_release);
            }

            void feedVideo(const uint8_t *data, size_t size, int64_t pts)
            {
                if (pts >= 0)
                {
                    int64_t expected = -1;
                    m_s.firstVideoPts.compare_exchange_strong(expected, pts);
                }
                while (size > 0u && !m_s.stop.load(std::memory_order_relaxed))
                {
                    uint8_t *out = nullptr;
                    int outSize = 0;
                    const int used = av_parser_parse2(m_parser, m_ctx, &out, &outSize, data,
                                                      static_cast<int>(std::min<size_t>(size, 1u << 30)),
                                                      AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
                    if (used < 0)
                        return;
                    data += used;
                    size -= static_cast<size_t>(used);
                    if (outSize > 0)
                        decodePacket(out, outSize);
                    else if (used == 0)
                        break;
                }
            }

            void flushVideo()
            {
                uint8_t *out = nullptr;
                int outSize = 0;
                av_parser_parse2(m_parser, m_ctx, &out, &outSize, nullptr, 0, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
                if (outSize > 0)
                    decodePacket(out, outSize);
                avcodec_send_packet(m_ctx, nullptr);
                receiveFrames();
            }

            void decodePacket(uint8_t *data, int size)
            {
                m_packet->data = data;
                m_packet->size = size;
                int ret = avcodec_send_packet(m_ctx, m_packet);
                if (ret == AVERROR(EAGAIN))
                {
                    receiveFrames();
                    ret = avcodec_send_packet(m_ctx, m_packet);
                }
                av_packet_unref(m_packet);
                receiveFrames();
            }

            void receiveFrames()
            {
                while (!m_s.stop.load(std::memory_order_relaxed))
                {
                    const int ret = avcodec_receive_frame(m_ctx, m_frame);
                    if (ret < 0)
                        return;
                    emit(m_frame);
                    av_frame_unref(m_frame);
                }
            }

            double frameDuration(const AVFrame *f) const
            {
                double fps = 25.0;
                if (m_ctx->framerate.num > 0 && m_ctx->framerate.den > 0)
                    fps = static_cast<double>(m_ctx->framerate.num) / m_ctx->framerate.den;
                if (!(fps > 1.0 && fps < 121.0))
                    fps = 25.0;
                return (1.0 + 0.5 * f->repeat_pict) / fps;
            }

            void emit(const AVFrame *f)
            {
                const int w = f->width & ~1;
                const int h = f->height & ~1;
                if (w <= 0 || h <= 0)
                    return;
                std::unique_ptr<Frame> fr;
                {
                    std::unique_lock<std::mutex> lock(m_s.mutex);
                    for (;;)
                    {
                        if (m_s.stop.load(std::memory_order_relaxed))
                            return;
                        if (m_s.ready.size() < kVideoRingFrames)
                            break;
                        // The pictures wait for the audio clock. If the audio queue runs dry at the same
                        // time, the stream holds video far ahead of its audio: drop the oldest picture
                        // instead of waiting, or neither side could move again.
                        if (m_s.hasAudio && !m_s.audioEof.load() &&
                            m_s.ring.available() < static_cast<size_t>(kAudioPrebufferSeconds * m_s.audioFmt.rate))
                        {
                            m_s.freeFrames.push_back(std::move(m_s.ready.front()));
                            m_s.ready.pop_front();
                            m_s.overflowDropped.fetch_add(1u, std::memory_order_relaxed);
                            break;
                        }
                        m_s.cv.wait_for(lock, std::chrono::milliseconds(10));
                    }
                    if (!m_s.freeFrames.empty())
                    {
                        fr = std::move(m_s.freeFrames.back());
                        m_s.freeFrames.pop_back();
                    }
                }
                if (!fr)
                    fr = std::make_unique<Frame>();
                fr->width = w;
                fr->height = h;
                fr->y.resize(static_cast<size_t>(w) * h);
                fr->u.resize(static_cast<size_t>(w / 2) * (h / 2));
                fr->v.resize(static_cast<size_t>(w / 2) * (h / 2));
                if (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P)
                {
                    for (int r = 0; r < h; ++r)
                        std::memcpy(fr->y.data() + static_cast<size_t>(r) * w, f->data[0] + static_cast<ptrdiff_t>(r) * f->linesize[0],
                                    static_cast<size_t>(w));
                    for (int r = 0; r < h / 2; ++r)
                    {
                        std::memcpy(fr->u.data() + static_cast<size_t>(r) * (w / 2),
                                    f->data[1] + static_cast<ptrdiff_t>(r) * f->linesize[1], static_cast<size_t>(w / 2));
                        std::memcpy(fr->v.data() + static_cast<size_t>(r) * (w / 2),
                                    f->data[2] + static_cast<ptrdiff_t>(r) * f->linesize[2], static_cast<size_t>(w / 2));
                    }
                }
                else
                {
                    m_sws = sws_getCachedContext(m_sws, f->width, f->height, static_cast<AVPixelFormat>(f->format), w, h,
                                                 AV_PIX_FMT_YUV420P, SWS_POINT, nullptr, nullptr, nullptr);
                    if (!m_sws)
                        return;
                    uint8_t *dst[4] = {fr->y.data(), fr->u.data(), fr->v.data(), nullptr};
                    int dstStride[4] = {w, w / 2, w / 2, 0};
                    sws_scale(m_sws, f->data, f->linesize, 0, f->height, dst, dstStride);
                }
                fr->dur = frameDuration(f);
                fr->t = m_videoTime;
                m_videoTime += fr->dur;
                m_s.decoded.fetch_add(1u, std::memory_order_relaxed);
                std::lock_guard<std::mutex> lock(m_s.mutex);
                m_s.ready.push_back(std::move(fr));
            }

            void feedAudio(const uint8_t *data, size_t size, int64_t pts)
            {
                if (!m_s.hasAudio)
                    return;
                if (pts >= 0)
                {
                    int64_t expected = -1;
                    m_s.firstAudioPts.compare_exchange_strong(expected, pts);
                }
                m_audioBytes.insert(m_audioBytes.end(), data, data + size);
                size_t pos = 0;
                if (!m_audioHeaderDone)
                {
                    AudioFormat fmt;
                    size_t headerBytes = 0;
                    if (m_audioBytes.size() < 64u)
                        return;
                    if (parseAudioHeader(m_audioBytes.data(), m_audioBytes.size(), fmt, headerBytes))
                    {
                        m_s.audioFmt = fmt;
                        pos = headerBytes;
                        m_audioHeaderDone = true;
                    }
                    else if (m_audioBytes.size() >= 4096u)
                    {
                        m_audioHeaderDone = true;
                    }
                    else
                    {
                        return;
                    }
                }
                const AudioFormat &fmt = m_s.audioFmt;
                const size_t block = static_cast<size_t>(fmt.interleave) * fmt.channels;
                const size_t perChannel = fmt.interleave / 2u;
                m_pcm.resize(perChannel * 2u);
                while (m_audioBytes.size() - pos >= block && !m_s.stop.load(std::memory_order_relaxed))
                {
                    const uint8_t *b = m_audioBytes.data() + pos;
                    const uint8_t *r = (fmt.channels == 2u) ? b + fmt.interleave : b;
                    for (size_t i = 0; i < perChannel; ++i)
                    {
                        int16_t l, rr;
                        if (fmt.type == 1u)
                        {
                            l = static_cast<int16_t>(b[i * 2u] | (b[i * 2u + 1u] << 8u));
                            rr = static_cast<int16_t>(r[i * 2u] | (r[i * 2u + 1u] << 8u));
                        }
                        else
                        {
                            l = static_cast<int16_t>((b[i * 2u] << 8u) | b[i * 2u + 1u]);
                            rr = static_cast<int16_t>((r[i * 2u] << 8u) | r[i * 2u + 1u]);
                        }
                        m_pcm[i * 2u] = l;
                        m_pcm[i * 2u + 1u] = rr;
                    }
                    size_t done = 0;
                    while (done < perChannel && !m_s.stop.load(std::memory_order_relaxed))
                    {
                        done += m_s.ring.push(m_pcm.data() + done * 2u, perChannel - done);
                        if (done < perChannel)
                            std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    }
                    pos += block;
                }
                m_audioBytes.erase(m_audioBytes.begin(), m_audioBytes.begin() + static_cast<std::ptrdiff_t>(pos));
            }

            Session &m_s;
            AVCodecContext *m_ctx = nullptr;
            AVCodecParserContext *m_parser = nullptr;
            AVFrame *m_frame = nullptr;
            AVPacket *m_packet = nullptr;
            SwsContext *m_sws = nullptr;
            double m_videoTime = 0.0;
            std::vector<uint8_t> m_audioBytes;
            std::vector<int16_t> m_pcm;
            bool m_audioHeaderDone = false;
        };

        void decoderMain(Session *s)
        {
            Decoder dec(*s);
            if (!dec.init())
            {
                s->failed.store(true);
                s->audioEof.store(true);
                s->eof.store(true);
                return;
            }
            dec.run();
        }

        // Reads the PCM header from the first audio packet of the file.
        AudioFormat probeAudio(const std::filesystem::path &file, bool &hasVideo)
        {
            AudioFormat fmt;
            hasVideo = false;
            std::FILE *f = std::fopen(file.string().c_str(), "rb");
            if (!f)
                return fmt;
            std::vector<uint8_t> buf(512u * 1024u);
            buf.resize(std::fread(buf.data(), 1, buf.size(), f));
            std::fclose(f);
            std::vector<uint8_t> audio;
            auto onVideo = [&](const uint8_t *, size_t n, int64_t) { hasVideo = hasVideo || n > 0u; };
            auto onAudio = [&](const uint8_t *p, size_t n, int64_t) {
                if (audio.size() < 256u)
                    audio.insert(audio.end(), p, p + n);
            };
            PssDemuxer<decltype(onVideo), decltype(onAudio)> demux(onVideo, onAudio);
            demux.parse(buf.data(), buf.size(), false);
            size_t headerBytes = 0;
            if (!parseAudioHeader(audio.data(), audio.size(), fmt, headerBytes))
                fmt.valid = false;
            return fmt;
        }

        bool ensureStream(uint32_t rate)
        {
            if (!IsAudioDeviceReady())
                return false;
            if (g_streamReady && g_streamRate == rate)
                return true;
            if (g_streamReady)
            {
                UnloadAudioStream(g_stream);
                g_streamReady = false;
            }
            SetAudioStreamBufferSizeDefault(1024);
            g_stream = LoadAudioStream(rate, 16u, 2u);
            if (!IsAudioStreamValid(g_stream))
                return false;
            SetAudioStreamCallback(g_stream, &audioCallback);
            g_streamReady = true;
            g_streamRate = rate;
            g_streamChannels = 2u;
            return true;
        }

        void logStats(Session &s, const char *why)
        {
            if (s.loggedEnd)
                return;
            s.loggedEnd = true;
            const double wall = secondsSince(s.openTime, SteadyClock::now());
            std::fprintf(stderr,
                         "[cith-fmv] %s %s: decoded=%llu shown=%llu skipped=%llu overflow_drop=%llu media=%.2fs "
                         "clock=%.2fs wall=%.2fs max_late=%.0fms av_err_mean=%.0fms av_err_max=%.0fms audio_underruns=%llu%s\n",
                         s.name.c_str(), why, static_cast<unsigned long long>(s.decoded.load()),
                         static_cast<unsigned long long>(s.shown), static_cast<unsigned long long>(s.skipped),
                         static_cast<unsigned long long>(s.overflowDropped.load()), s.mediaEnd, s.clock, wall,
                         s.maxLate * 1000.0, s.avErrCount ? 1000.0 * s.avErrSum / static_cast<double>(s.avErrCount) : 0.0,
                         s.avErrMax * 1000.0, static_cast<unsigned long long>(s.underruns.load()),
                         s.hasAudio ? "" : " (no audio)");
            std::fflush(stderr);
        }

        // Playback position. With sound: the audio samples the device has taken, interpolated between
        // callbacks. Before the audio starts the clock holds; after the sound track ran out (or without
        // one) it follows the host clock.
        double advanceClock(Session &s)
        {
            const auto now = SteadyClock::now();
            if (!s.clockStarted)
            {
                s.clockStarted = true;
                s.anchorClock = 0.0;
                s.anchorTime = now;
            }
            double c = s.clock;
            if (s.hasAudio)
            {
                const uint64_t played = s.played.load(std::memory_order_acquire);
                const bool drained = s.audioEof.load(std::memory_order_acquire) &&
                                     s.audioRunning.load(std::memory_order_acquire) && s.ring.available() == 0u;
                if (played == 0u && !drained)
                {
                    s.anchorClock = c;
                    s.anchorTime = now;
                }
                else if (!drained)
                {
                    // The device pulls audio in bursts (tens of ms at once), so the sample count is a
                    // staircase. Run the clock on the host clock and pull it gently toward the audio
                    // position: smooth picture timing, and still locked to the sound over time.
                    const double rate = static_cast<double>(s.audioFmt.rate);
                    const int64_t vPts = s.firstVideoPts.load(std::memory_order_relaxed);
                    const int64_t aPts = s.firstAudioPts.load(std::memory_order_relaxed);
                    const double audioStart = (vPts >= 0 && aPts >= 0) ? static_cast<double>(aPts - vPts) / 90000.0 : 0.0;
                    const double audioPos = audioStart + static_cast<double>(played) / rate - kAudioOutputLatency;
                    const double predicted = s.anchorClock + secondsSince(s.anchorTime, now);
                    const double err = audioPos - predicted;
                    if (!s.audioLocked || err > 0.25 || err < -0.25)
                    {
                        c = std::max(c, audioPos);
                        s.audioLocked = true;
                    }
                    else
                    {
                        c = std::max(c, predicted + err * kClockPull);
                        s.avErrSum += err;
                        s.avErrCount += 1u;
                        s.avErrMax = std::max(s.avErrMax, std::abs(err));
                    }
                    s.anchorClock = c;
                    s.anchorTime = now;
                }
                else
                {
                    c = std::max(c, s.anchorClock + secondsSince(s.anchorTime, now));
                }
            }
            else
            {
                c = std::max(c, s.anchorClock + secondsSince(s.anchorTime, now));
            }
            s.clock = c;
            return c;
        }

        void perfLog(Session &s)
        {
            static const bool s_perf = envFlag("PS2X_PERF_LOG") || envFlag("CITH_PS2_BENCH");
            if (!s_perf)
                return;
            const auto now = SteadyClock::now();
            if (s.perfTime.time_since_epoch().count() == 0)
            {
                s.perfTime = now;
                return;
            }
            const double dt = secondsSince(s.perfTime, now);
            if (dt < 2.0)
                return;
            size_t queued = 0;
            {
                std::lock_guard<std::mutex> lock(s.mutex);
                queued = s.ready.size();
            }
            const uint64_t under = s.underruns.load();
            std::fprintf(stderr,
                         "[cith-fmv-perf] %s t=%.2fs shown_fps=%.1f decoded=%llu queued=%zu audio_queued_ms=%.0f "
                         "audio_underruns=+%llu\n",
                         s.name.c_str(), s.clock, static_cast<double>(s.shown - s.perfShown) / dt,
                         static_cast<unsigned long long>(s.decoded.load()), queued,
                         s.hasAudio ? 1000.0 * static_cast<double>(s.ring.available()) / s.audioFmt.rate : 0.0,
                         static_cast<unsigned long long>(under - s.perfUnderruns));
            std::fflush(stderr);
            s.perfTime = now;
            s.perfShown = s.shown;
            s.perfUnderruns = under;
        }
    }

    bool nativeEnabled()
    {
        static const bool s_enabled = !envFlag("CITH_PS2_FMV_EMULATED");
        return s_enabled;
    }

    bool active()
    {
        return g_session != nullptr;
    }

    bool open(const std::filesystem::path &file)
    {
        close();
        bool hasVideo = false;
        const AudioFormat fmt = probeAudio(file, hasVideo);
        if (!hasVideo)
        {
            std::fprintf(stderr, "[cith-fmv] %s: no MPEG video found, using the emulated player\n", file.string().c_str());
            std::fflush(stderr);
            return false;
        }
        if (const char *cap = std::getenv("CITH_FMV_CAPTURE"); cap && *cap && !g_captureFile)
            g_captureFile = std::fopen(cap, "wb");
        auto s = std::make_unique<Session>();
        s->file = file;
        s->name = file.filename().string();
        s->audioFmt = fmt;
        s->hasAudio = fmt.valid && ensureStream(fmt.rate);
        s->openTime = SteadyClock::now();
        if (s->hasAudio)
            s->ring.init(static_cast<size_t>(fmt.rate) * kAudioRingSeconds);
        else
            s->audioEof.store(true);
        Session *raw = s.get();
        s->thread = std::thread(decoderMain, raw);
        if (s->hasAudio)
        {
            g_audioSession.store(raw, std::memory_order_release);
            PlayAudioStream(g_stream);
        }
        std::fprintf(stderr, "[cith-fmv] %s: native playback (audio %s %u Hz %u ch)\n", s->name.c_str(),
                     s->hasAudio ? "on" : "off", fmt.rate, fmt.channels);
        std::fflush(stderr);
        g_session = std::move(s);
        return true;
    }

    void close()
    {
        if (!g_session)
            return;
        Session &s = *g_session;
        if (g_audioSession.load() == &s)
        {
            g_audioSession.store(nullptr, std::memory_order_release);
            // Takes the audio lock: no callback reads the session after this returns.
            StopAudioStream(g_stream);
        }
        s.stop.store(true);
        s.cv.notify_all();
        if (s.thread.joinable())
            s.thread.join();
        if (g_captureFile)
        {
            std::fclose(g_captureFile);
            g_captureFile = nullptr;
        }
        logStats(s, s.eof.load() && s.ready.empty() ? "finished" : "stopped");
        g_session.reset();
    }

    Status update(Picture &out)
    {
        Status st;
        if (!g_session)
        {
            st.ended = true;
            return st;
        }
        Session &s = *g_session;
        const double clock = advanceClock(s);
        st.clockSeconds = clock;
        static const bool s_trace = envFlag("CITH_FMV_TRACE");
        if (s_trace)
        {
            static SteadyClock::time_point s_last{};
            static double s_lastClock = 0.0;
            const auto now = SteadyClock::now();
            std::fprintf(stderr, "[cith-fmv-trace] dwall=%.1fms clock=%.4f dclock=%.1fms played=%llu cbframes=%u\n",
                         secondsSince(s_last, now) * 1000.0, clock, (clock - s_lastClock) * 1000.0,
                         static_cast<unsigned long long>(s.played.load()), s.lastCallbackFrames.load());
            s_last = now;
            s_lastClock = clock;
        }
        {
            std::lock_guard<std::mutex> lock(s.mutex);
            // Newest picture that is due; older ones in front of it are skipped.
            constexpr double kEarly = 0.005;
            size_t due = 0;
            while (due < s.ready.size() && s.ready[due]->t <= clock + kEarly)
                ++due;
            if (due > 0u)
            {
                for (size_t i = 0; i + 1u < due; ++i)
                {
                    s.freeFrames.push_back(std::move(s.ready.front()));
                    s.ready.pop_front();
                    ++s.skipped;
                }
                if (s.current)
                    s.freeFrames.push_back(std::move(s.current));
                s.current = std::move(s.ready.front());
                s.ready.pop_front();
                ++s.serial;
                ++s.shown;
                s.maxLate = std::max(s.maxLate, clock - (s.current->t + s.current->dur));
                s.cv.notify_all();
            }
            if (s.current)
            {
                out.width = s.current->width;
                out.height = s.current->height;
                out.y = s.current->y.data();
                out.u = s.current->u.data();
                out.v = s.current->v.data();
                out.serial = s.serial;
                st.hasPicture = true;
            }
            const bool eof = s.eof.load(std::memory_order_acquire);
            const bool audioDone = !s.hasAudio || (s.audioEof.load() && s.ring.available() == 0u);
            if (eof && s.ready.empty() && audioDone)
            {
                const double end = s.current ? s.current->t + s.current->dur : 0.0;
                st.ended = clock >= end || s.failed.load();
            }
        }
        perfLog(s);
        if (st.ended)
            logStats(s, "finished");
        return st;
    }
}

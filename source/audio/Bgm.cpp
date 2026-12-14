#include "Bgm.hpp"
#include "AudioMixer.hpp"

#include <SDL2/SDL.h>
#include <whb/log.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

namespace bgm {

namespace {

// The track drops next to settings.cfg in the app folder.
constexpr const char* TRACK_PATH = "fs:/vol/external01/wiiu/apps/Cafe-Xplorer/backgroundmusic.mp3";

constexpr float GAIN = 0.40f;

constexpr size_t RING_FRAMES = audio::RATE * 2;
constexpr int DECODE_BLOCK_FRAMES = audio::RATE;
constexpr size_t DECODE_MIN_SPACE = 8192;

std::mutex g_m;
std::vector<int16_t> g_ring;
size_t g_write = 0;
size_t g_read = 0;

SDL_Thread* g_thread = nullptr;
std::atomic<bool> g_running{false};
std::atomic<int> g_available{-1};
std::atomic<bool> g_enabled{true};
bool g_started = false;

struct Decoder {
    FILE* file = nullptr;
    AVIOContext* avio = nullptr;
    uint8_t* avioBuffer = nullptr;
    AVFormatContext* fmt = nullptr;
    AVCodecContext* codec = nullptr;
    SwrContext* swr = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* packet = nullptr;
    int streamIndex = -1;
};

int read_packet(void* opaque, uint8_t* buf, int bufSize) {
    FILE* f = static_cast<FILE*>(opaque);
    int n = (int) fread(buf, 1, bufSize, f);
    return (n == 0) ? AVERROR_EOF : n;
}

int64_t seek_io(void* opaque, int64_t offset, int whence) {
    FILE* f = static_cast<FILE*>(opaque);
    if (whence == AVSEEK_SIZE) {
        long pos = ftell(f);
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, pos, SEEK_SET);
        return size;
    }
    return (fseek(f, (long) offset, whence) == 0) ? ftell(f) : -1;
}

bool decoder_open(Decoder& d, const char* path) {
    d.file = fopen(path, "rb");
    if (!d.file) {
        return false;
    }

    const int avioSize = 32768;
    d.avioBuffer = (uint8_t*) av_malloc(avioSize);
    if (!d.avioBuffer) {
        return false;
    }
    d.avio = avio_alloc_context(d.avioBuffer, avioSize, 0, d.file,
                                &read_packet, nullptr, &seek_io);
    if (!d.avio) {
        return false;
    }

    d.fmt = avformat_alloc_context();
    if (!d.fmt) {
        return false;
    }
    d.fmt->pb = d.avio;

    if (avformat_open_input(&d.fmt, nullptr, nullptr, nullptr) < 0) {
        return false;
    }
    if (avformat_find_stream_info(d.fmt, nullptr) < 0) {
        return false;
    }

    for (unsigned i = 0; i < d.fmt->nb_streams; i++) {
        if (d.fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            d.streamIndex = (int) i;
            break;
        }
    }
    if (d.streamIndex < 0) {
        return false;
    }

    AVCodecParameters* par = d.fmt->streams[d.streamIndex]->codecpar;
    const AVCodec* codec = avcodec_find_decoder(par->codec_id);
    if (!codec) {
        return false;
    }

    d.codec = avcodec_alloc_context3(codec);
    if (!d.codec || avcodec_parameters_to_context(d.codec, par) < 0) {
        return false;
    }
    if (avcodec_open2(d.codec, codec, nullptr) < 0) {
        return false;
    }

    d.swr = swr_alloc();
    if (!d.swr) {
        return false;
    }

    int64_t inLayout = d.codec->channel_layout
                           ? d.codec->channel_layout
                           : av_get_default_channel_layout(d.codec->channels);

    av_opt_set_int(d.swr, "in_channel_layout",  inLayout,                  0);
    av_opt_set_int(d.swr, "out_channel_layout", AV_CH_LAYOUT_STEREO,       0);
    av_opt_set_int(d.swr, "in_sample_rate",     d.codec->sample_rate,      0);
    av_opt_set_int(d.swr, "out_sample_rate",    audio::RATE,               0);
    av_opt_set_sample_fmt(d.swr, "in_sample_fmt",  d.codec->sample_fmt,    0);
    av_opt_set_sample_fmt(d.swr, "out_sample_fmt", AV_SAMPLE_FMT_S16,      0);

    if (swr_init(d.swr) < 0) {
        return false;
    }

    d.frame  = av_frame_alloc();
    d.packet = av_packet_alloc();
    return d.frame && d.packet;
}

void decoder_close(Decoder& d) {
    if (d.frame)  { av_frame_free(&d.frame);   }
    if (d.packet) { av_packet_free(&d.packet); }
    if (d.swr)    { swr_free(&d.swr);          }
    if (d.codec)  { avcodec_free_context(&d.codec); }
    if (d.avio) {
        av_freep(&d.avio->buffer);
        avio_context_free(&d.avio);
        d.avioBuffer = nullptr;
    }
    if (d.fmt)  { avformat_close_input(&d.fmt); }
    if (d.file) { fclose(d.file); d.file = nullptr; }
}

int decoder_read(Decoder& d, int16_t* dst, int maxFrames) {
    while (true) {
        int ret = av_read_frame(d.fmt, d.packet);
        if (ret < 0) {
            avcodec_send_packet(d.codec, nullptr);
        } else if (d.packet->stream_index != d.streamIndex) {
            av_packet_unref(d.packet);
            continue;
        } else {
            ret = avcodec_send_packet(d.codec, d.packet);
            av_packet_unref(d.packet);
            if (ret < 0 && ret != AVERROR(EAGAIN)) {
                return -1;
            }
        }

        ret = avcodec_receive_frame(d.codec, d.frame);
        if (ret == AVERROR(EAGAIN)) {
            continue;
        }
        if (ret == AVERROR_EOF) {
            return 0;
        }
        if (ret < 0) {
            return -1;
        }

        int outFrames = std::min(swr_get_out_samples(d.swr, d.frame->nb_samples), maxFrames);
        if (outFrames <= 0) {
            av_frame_unref(d.frame);
            continue;
        }

        uint8_t* outPtr = (uint8_t*) dst;
        int converted = swr_convert(d.swr, &outPtr, outFrames,
                                    (const uint8_t**) d.frame->data, d.frame->nb_samples);
        av_frame_unref(d.frame);
        if (converted < 0) {
            return -1;
        }
        if (converted == 0) {
            continue;
        }
        return converted;
    }
}

bool decoder_rewind(Decoder& d) {
    if (av_seek_frame(d.fmt, d.streamIndex, 0, AVSEEK_FLAG_BACKWARD) < 0) {
        return false;
    }
    avcodec_flush_buffers(d.codec);
    return true;
}

int producer(void*) {
    Decoder d;
    if (!decoder_open(d, TRACK_PATH)) {
        WHBLogPrintf("[BGM] Could not read %s", TRACK_PATH);
        decoder_close(d);
        g_running.store(false);
        return 1;
    }
    WHBLogPrintf("[BGM] Looping %s (%.1f s)",
                 TRACK_PATH, (double) d.fmt->duration / AV_TIME_BASE);

    std::vector<int16_t> pcm((size_t) DECODE_BLOCK_FRAMES * 2);

    while (g_running.load()) {
        size_t space;
        {
            std::lock_guard<std::mutex> lk(g_m);
            space = RING_FRAMES - (g_write - g_read);
        }
        if (space < DECODE_MIN_SPACE) {
            SDL_Delay(4);
            continue;
        }

        int maxFrames = (int) std::min(space, (size_t) DECODE_BLOCK_FRAMES);
        int frames = decoder_read(d, pcm.data(), maxFrames);
        if (frames < 0) {
            WHBLogPrintf("[BGM] Decoder stopped on a read error");
            break;
        }
        if (frames == 0) {
            if (!decoder_rewind(d)) {
                WHBLogPrintf("[BGM] Could not rewind for the loop");
                break;
            }
            continue;
        }

        {
            std::lock_guard<std::mutex> lk(g_m);
            for (int i = 0; i < frames; i++) {
                size_t idx = (size_t) ((g_write + (size_t) i) % RING_FRAMES) * 2;
                g_ring[idx]     = pcm[(size_t) i * 2];
                g_ring[idx + 1] = pcm[(size_t) i * 2 + 1];
            }
            g_write += (size_t) frames;
        }
    }

    decoder_close(d);
    return 0;
}

}

bool available() {
    const int cached = g_available.load();
    if (cached >= 0) {
        return cached == 1;
    }

    FILE* probe = fopen(TRACK_PATH, "rb");
    if (probe) {
        fclose(probe);
    }
    g_available.store(probe ? 1 : 0);
    return probe != nullptr;
}

bool enabled() {
    return g_enabled.load();
}

void set_enabled(bool on) {
    g_enabled.store(on);
    if (on) {
        start();
    }
}

bool start() {
    if (g_started) {
        return true;
    }

    if (!available()) {
        WHBLogPrintf("[BGM] No background music at %s", TRACK_PATH);
        return false;
    }

    {
        std::lock_guard<std::mutex> lk(g_m);
        g_ring.assign(RING_FRAMES * 2, 0);
        g_write = 0;
        g_read  = 0;
    }

    g_running.store(true);
    g_thread = SDL_CreateThreadWithStackSize(producer, "bgm", 256 * 1024, nullptr);
    if (!g_thread) {
        WHBLogPrintf("[BGM] Could not start the decode thread: %s", SDL_GetError());
        g_running.store(false);
        return false;
    }

    g_started = true;
    return true;
}

void stop() {
    if (!g_started) {
        return;
    }
    g_running.store(false);
    if (g_thread) {
        SDL_WaitThread(g_thread, nullptr);
        g_thread = nullptr;
    }
    {
        std::lock_guard<std::mutex> lk(g_m);
        g_ring.clear();
        g_write = 0;
        g_read  = 0;
    }
    g_started = false;
}

bool active() {
    return g_started;
}

void render(int16_t* out, int frames) {
    if (!g_started || !g_enabled.load()) {
        return;
    }

    std::lock_guard<std::mutex> lk(g_m);
    if (g_ring.empty()) {
        return;
    }

    size_t n = std::min(g_write - g_read, (size_t) frames);
    for (size_t i = 0; i < n; i++) {
        size_t idx = (size_t) ((g_read + i) % RING_FRAMES) * 2;
        int l = out[i * 2]     + (int) ((float) g_ring[idx]     * GAIN);
        int r = out[i * 2 + 1] + (int) ((float) g_ring[idx + 1] * GAIN);
        out[i * 2]     = (int16_t) std::clamp(l, -32768, 32767);
        out[i * 2 + 1] = (int16_t) std::clamp(r, -32768, 32767);
    }
    g_read += n;
}

}

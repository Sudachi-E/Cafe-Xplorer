#include "AudioMixer.hpp"
#include "Sfx.hpp"
#include "Bgm.hpp"

#include <SDL2/SDL.h>
#include <whb/log.h>

#include <algorithm>
#include <deque>
#include <mutex>
#include <vector>

namespace audio {

namespace {

constexpr size_t RING_FRAMES = RATE * 2;

SDL_AudioDeviceID g_dev = 0;
std::mutex g_m;


std::vector<int16_t> g_ring;
uint64_t g_write = 0;
uint64_t g_read = 0;
struct Marker {
    uint64_t frame;
    double pts;
};
std::deque<Marker> g_markers;
bool g_paused = true;
uint32_t g_generation = 0;
double g_underrun = 0;

uint64_t g_cb_read_start = 0;
Uint64 g_cb_time = 0;
bool g_clock_valid = false;

int16_t mix_saturate(int16_t a, int16_t b) {
    int sum = (int) a + (int) b;
    return (int16_t) std::clamp(sum, -32768, 32767);
}

const Marker* marker_at(uint64_t frame) {
    for (auto it = g_markers.rbegin(); it != g_markers.rend(); ++it) {
        if (it->frame <= frame) {
            return &*it;
        }
    }
    return nullptr;
}

void callback(void*, Uint8* out_bytes, int len) {
    int16_t* out = (int16_t*) out_bytes;
    int frames = len / (int) (sizeof(int16_t) * CHANNELS);
    std::fill(out, out + frames * CHANNELS, 0);

    // UI sounds are mixed over the stream, even while it is paused
    sfx::render(out, frames);

    // background music loops steps aside while a stream plays
    if (stream_paused()) {
        bgm::render(out, frames);
    }

    std::lock_guard<std::mutex> lk(g_m);

    g_cb_read_start = g_read;
    g_cb_time = SDL_GetPerformanceCounter();

    if (g_paused) {
        return;
    }

    uint64_t avail = g_write - g_read;
    int n = (int) std::min<uint64_t>(avail, frames);
    for (int i = 0; i < n; i++) {
        size_t idx = (size_t) ((g_read + i) % RING_FRAMES) * CHANNELS;
        out[i * 2] = mix_saturate(out[i * 2], g_ring[idx]);
        out[i * 2 + 1] = mix_saturate(out[i * 2 + 1], g_ring[idx + 1]);
    }
    if (n > 0) {
        g_read += n;
        g_clock_valid = true;
    }
    if (n < frames && !g_markers.empty()) {
        g_underrun += (double) (frames - n) / RATE;
    }
    while (g_markers.size() > 1 && g_markers[1].frame <= g_cb_read_start) {
        g_markers.pop_front();
    }
}

}

bool init() {
    if (g_dev) {
        return true;
    }

    g_ring.assign(RING_FRAMES * CHANNELS, 0);

    SDL_AudioSpec want{}, have{};
    want.freq = RATE;
    want.format = AUDIO_S16SYS;
    want.channels = CHANNELS;
    want.samples = CALLBACK_FRAMES;
    want.callback = callback;

    g_dev = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (!g_dev) {
        WHBLogPrintf("[AUDIO] SDL_OpenAudioDevice failed: %s", SDL_GetError());
        return false;
    }
    if (have.freq != RATE || have.channels != CHANNELS || have.format != AUDIO_S16SYS) {
        WHBLogPrintf("[AUDIO] Got %d Hz, %d ch, fmt %x", have.freq, have.channels, have.format);
    }

    // Drop anything queued before there's an output to play it on
    sfx::stop_all();

    SDL_PauseAudioDevice(g_dev, 0);
    WHBLogPrintf("[AUDIO] Output %d Hz, %d frames a callback", have.freq, have.samples);
    return true;
}

void shutdown() {
    if (g_dev) {
        SDL_CloseAudioDevice(g_dev);
        g_dev = 0;
    }
}

bool active() {
    return g_dev != 0;
}

size_t stream_write(const int16_t* frames, size_t count, double pts, uint32_t generation) {
    std::lock_guard<std::mutex> lk(g_m);
    if (g_ring.empty() || generation != g_generation) {
        return count;  // no device yet, or stale: swallow
    }
    size_t free_frames = RING_FRAMES - (size_t) (g_write - g_read);
    size_t n = std::min(count, free_frames);
    if (n == 0) {
        return 0;
    }
    g_markers.push_back(Marker{g_write, pts});
    for (size_t i = 0; i < n; i++) {
        size_t idx = (size_t) ((g_write + i) % RING_FRAMES) * CHANNELS;
        g_ring[idx] = frames[i * 2];
        g_ring[idx + 1] = frames[i * 2 + 1];
    }
    g_write += n;
    return n;
}

size_t stream_free_frames() {
    std::lock_guard<std::mutex> lk(g_m);
    return RING_FRAMES - (size_t) (g_write - g_read);
}

double stream_buffered_seconds() {
    std::lock_guard<std::mutex> lk(g_m);
    return (double) (g_write - g_read) / RATE;
}

void stream_reset(uint32_t generation) {
    std::lock_guard<std::mutex> lk(g_m);
    g_generation = generation;
    g_read = g_write;
    g_markers.clear();
    g_clock_valid = false;
    g_underrun = 0;
}

void stream_clear() {
    std::lock_guard<std::mutex> lk(g_m);
    g_read = g_write;
    g_markers.clear();
    g_clock_valid = false;
    g_underrun = 0;
}

void stream_pause(bool paused) {
    std::lock_guard<std::mutex> lk(g_m);
    g_paused = paused;
}

bool stream_paused() {
    std::lock_guard<std::mutex> lk(g_m);
    return g_paused;
}

double stream_clock() {
    std::lock_guard<std::mutex> lk(g_m);
    if (!g_clock_valid || g_markers.empty()) {
        return -1;
    }
    const Marker* m = marker_at(g_cb_read_start);
    if (!m) {
        return -1;
    }
    double base = m->pts + (double) (g_cb_read_start - m->frame) / RATE;
    double played = (double) (g_read - g_cb_read_start) / RATE;
    double since = g_paused ? 0
                            : (double) (SDL_GetPerformanceCounter() - g_cb_time) / SDL_GetPerformanceFrequency();
    return base + (std::min(since, played) - (double) CALLBACK_FRAMES / RATE);
}

double stream_take_underrun() {
    std::lock_guard<std::mutex> lk(g_m);
    double u = g_underrun;
    g_underrun = 0;
    return u;
}

}

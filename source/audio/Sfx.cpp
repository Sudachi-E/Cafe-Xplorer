#include "Sfx.hpp"
#include "AudioMixer.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>

namespace sfx {

namespace {

constexpr double PI = 3.14159265358979323846;
constexpr int TABLE_SIZE = 2048;
constexpr int TABLE_MASK = TABLE_SIZE - 1;
constexpr int MAX_VOICES = 6;
constexpr float MASTER = 0.5f;

const std::array<float, TABLE_SIZE>& sine_table() {
    static const std::array<float, TABLE_SIZE> table = [] {
        std::array<float, TABLE_SIZE> a{};
        for (int i = 0; i < TABLE_SIZE; ++i) {
            a[i] = (float) std::sin(2.0 * PI * (double) i / TABLE_SIZE);
        }
        return a;
    }();
    return table;
}

inline float sine(double phase) {
    phase -= std::floor(phase);
    const double x = phase * TABLE_SIZE;
    int i = (int) x;
    const float frac = (float) (x - (double) i);
    i &= TABLE_MASK;
    const float a = sine_table()[i];
    const float b = sine_table()[(i + 1) & TABLE_MASK];
    return a + (b - a) * frac;
}

struct Tone {
    float freq;
    float ratio;
    float index;
    float indexSeconds;
    float attackSeconds;
    int ms;
    float amp;
    float pan;
    int delayMs;
};

struct Definition {
    Tone tones[2];
    int toneCount;
};

struct Voice {
    bool active = false;
    double phase = 0.0;
    double modPhase = 0.0;
    float inc = 0.0f;
    float ratio = 1.0f;
    float index = 0.0f;
    float indexDecay = 1.0f;
    int delay = 0;
    int age = 0;
    int length = 0;
    int attack = 0;
    float amp = 0.0f;
    float decay = 1.0f;
    float env = 1.0f;
    float lp = 0.0f;
    float panL = 1.0f;
    float panR = 1.0f;
};

std::mutex g_mutex;
std::array<Voice, MAX_VOICES> g_voices;
std::atomic<bool> g_enabled{true};

Definition definition_for(Id id) {
    switch (id) {
        case Id::Move:
            return {{{1567.98f, 3.5f, 0.14f, 0.008f, 0.0015f, 45, 0.22f, 0.14f, 0}},
                    1};

        case Id::Select:
            return {{{1046.50f, 2.0f, 0.30f, 0.060f, 0.002f, 110, 0.33f, 0.05f, 0},
                     {1567.98f, 3.5f, 0.26f, 0.045f, 0.0015f, 140, 0.29f, -0.04f, 42}},
                    2};

        case Id::Back:
            return {{{783.99f, 2.0f, 0.24f, 0.045f, 0.002f, 100, 0.30f, -0.10f, 0},
                     {523.25f, 2.0f, 0.20f, 0.040f, 0.002f, 130, 0.27f, -0.02f, 55}},
                    2};
    }
    return {{{0.0f, 1.0f, 0.0f, 0.01f, 0.001f, 0, 0.0f, 0.0f, 0},
             {0.0f, 1.0f, 0.0f, 0.01f, 0.001f, 0, 0.0f, 0.0f, 0}},
            0};
}

Voice* free_voice() {
    for (auto& v : g_voices) {
        if (!v.active) {
            return &v;
        }
    }

    Voice* oldest = &g_voices[0];
    for (auto& v : g_voices) {
        if (v.age > oldest->age) {
            oldest = &v;
        }
    }
    return oldest;
}

int16_t add_saturate(int16_t base, int value) {
    const int sum = (int) base + value;
    return (int16_t) std::clamp(sum, -32768, 32767);
}

}

void play(Id id) {
    if (!g_enabled.load(std::memory_order_relaxed)) {
        return;
    }

    const Definition def = definition_for(id);
    if (def.toneCount == 0) {
        return;
    }

    std::lock_guard<std::mutex> lk(g_mutex);

    for (int t = 0; t < def.toneCount; ++t) {
        const Tone& tone = def.tones[t];
        Voice* voice = free_voice();
        *voice = Voice();
        voice->active = true;
        voice->delay = (int) ((double) audio::RATE * tone.delayMs / 1000.0);
        voice->length = (int) ((double) audio::RATE * tone.ms / 1000.0);
        voice->inc = tone.freq / (float) audio::RATE;
        voice->ratio = tone.ratio;
        voice->index = tone.index;
        voice->indexDecay = std::exp(-1.0f / std::max(1.0f, tone.indexSeconds *
                                                               (float) audio::RATE / 3.0f));
        voice->attack = (int) std::max(1.0, (double) tone.attackSeconds * audio::RATE);
        voice->amp = tone.amp;
        voice->decay = std::exp(-6.0f / (float) std::max(1, voice->length));
        voice->panL = 1.0f - std::max(0.0f, tone.pan);
        voice->panR = 1.0f + std::min(0.0f, tone.pan);
    }
}

void stop_all() {
    std::lock_guard<std::mutex> lk(g_mutex);
    for (auto& v : g_voices) {
        v.active = false;
        v.age = 0;
        v.delay = 0;
    }
}

void set_enabled(bool enabled) {
    g_enabled.store(enabled, std::memory_order_relaxed);
    if (!enabled) {
        stop_all();
    }
}

bool render(int16_t* out, int frames) {
    if (!out || frames <= 0) {
        return false;
    }

    std::lock_guard<std::mutex> lk(g_mutex);

    bool wrote = false;
    for (auto& v : g_voices) {
        if (!v.active) {
            continue;
        }
        wrote = true;

        for (int i = 0; i < frames; ++i) {
            if (v.delay > 0) {
                --v.delay;
                continue;
            }
            if (v.age >= v.length) {
                break;
            }

            const float mod = sine(v.modPhase);
            float s = sine(v.phase + v.index * mod);
            v.lp += (s - v.lp) * 0.72f;

            const float rise = v.age < v.attack
                                   ? (float) v.age / (float) v.attack
                                   : 1.0f;
            const float base = v.lp * rise * v.env * v.amp * MASTER;

            out[i * 2]     = add_saturate(out[i * 2],
                                          (int) std::lround(base * v.panL * 32767.0f));
            out[i * 2 + 1] = add_saturate(out[i * 2 + 1],
                                          (int) std::lround(base * v.panR * 32767.0f));

            v.phase += (double) v.inc;
            if (v.phase >= 1.0) {
                v.phase -= 1.0;
            }
            v.modPhase += (double) (v.inc * v.ratio);
            if (v.modPhase >= 1.0) {
                v.modPhase -= 1.0;
            }
            v.index *= v.indexDecay;
            v.env *= v.decay;
            ++v.age;
        }

        if (v.age >= v.length) {
            v.active = false;
        }
    }

    return wrote;
}

}

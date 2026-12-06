#pragma once

#include <cstddef>
#include <cstdint>

namespace audio {

constexpr int RATE = 48000;
constexpr int CHANNELS = 2;
constexpr int CALLBACK_FRAMES = 1024;

bool init();
void shutdown();
bool active();

size_t stream_write(const int16_t* frames, size_t count, double pts, uint32_t generation);
size_t stream_free_frames();
double stream_buffered_seconds();
void stream_reset(uint32_t generation);
void stream_clear();
void stream_pause(bool paused);
bool stream_paused();
double stream_clock();
double stream_take_underrun();
}

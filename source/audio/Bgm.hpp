#pragma once

#include <cstdint>

namespace bgm {

bool available();

bool enabled();
void set_enabled(bool on);

bool start();
void stop();
bool active();

void render(int16_t* out, int frames);

}

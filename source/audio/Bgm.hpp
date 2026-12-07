#pragma once

#include <cstdint>

namespace bgm {

bool start();
void stop();
bool active();

void render(int16_t* out, int frames);

}

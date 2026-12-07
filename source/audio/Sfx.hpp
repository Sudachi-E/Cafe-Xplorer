#pragma once

#include <cstdint>

namespace sfx {

enum class Id {
    Move,
    Select,
    Back
};

void play(Id id);

void stop_all();

void set_enabled(bool enabled);

bool render(int16_t* out, int frames);

}

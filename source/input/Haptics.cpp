#include "Haptics.hpp"
#include "../utils/config/Settings.hpp"
#include <vpad/input.h>

namespace haptics {

namespace {

constexpr uint8_t PULSE_BITS = 8;
constexpr uint8_t PATTERN_BYTES = 15;

const uint8_t kPattern[PATTERN_BYTES] = {0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                         0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

}

void pulse() {
    if (!Settings::GetVibrationEnabled()) {
        return;
    }
    VPADControlMotor(VPAD_CHAN_0, kPattern, PULSE_BITS);
}

}

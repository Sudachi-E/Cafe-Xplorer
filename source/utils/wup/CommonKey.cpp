#include "CommonKey.hpp"

#include <mocha/mocha.h>
#include <mocha/otp.h>
#include <cstring>

namespace wup {

bool ReadCommonKey(uint8_t key[16], std::string& error) {
    WiiUConsoleOTP otp{};
    MochaUtilsStatus status = Mocha_ReadOTP(&otp);
    if (status != MOCHA_RESULT_SUCCESS) {
        error = "Could not read the console OTP. Start Aroma or Tiramisu.";
        return false;
    }

    std::memcpy(key, otp.wiiUBank.wiiUCommonKey, 16);

    bool allZero = true;
    for (int i = 0; i < 16; i++) {
        if (key[i] != 0) {
            allZero = false;
            break;
        }
    }
    if (allZero) {
        error = "The console OTP has no common key.";
        return false;
    }
    return true;
}

}

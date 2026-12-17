#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace wup {

struct PackRequest {
    uint64_t titleId = 0;
    std::string titleName;
    std::string publisher;
    std::vector<uint8_t> iconTga;
    const uint8_t* tvTga = nullptr;
    size_t tvTgaSize = 0;
    const uint8_t* drcTga = nullptr;
    size_t drcTgaSize = 0;
    const uint8_t* bootMovie = nullptr;
    size_t bootMovieSize = 0;
    const uint8_t* bootLogo = nullptr;
    size_t bootLogoSize = 0;
    const uint8_t* loaderRpx = nullptr;
    size_t loaderRpxSize = 0;
    std::string outDirReal;
};

bool PackForwarderWup(const PackRequest& request, const uint8_t commonKey[16],
                      std::atomic<bool>& cancel, std::atomic<int>& percent,
                      std::string& error);
}

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace wup {

struct WuhbInfo {
    std::string longName;
    std::string shortName;
    std::string author;
    std::vector<uint8_t> iconTga;
    std::vector<uint8_t> bootMovie;
    std::vector<uint8_t> bootLogoTex;
    std::vector<uint8_t> bootTvTex;
    std::vector<uint8_t> bootDrcTex;
};

bool ReadWuhbInfo(const std::string& realPath, WuhbInfo& out, std::string& error,
                  bool includeBootAssets = true);

}

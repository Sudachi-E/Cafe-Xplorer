#pragma once

#include <cstdint>
#include <string>

namespace wup {

bool ReadCommonKey(uint8_t key[16], std::string& error);

}

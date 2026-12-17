#pragma once

#include <cstdint>
#include <string>

namespace wup {

std::string ForwarderConfigRealPath(uint32_t titleIdLow);
bool ForwarderConfigExists(uint32_t titleIdLow);
bool WriteForwarderConfig(uint32_t titleIdLow, const std::string& relativePath,
                          std::string& error);
void RemoveForwarderConfig(uint32_t titleIdLow);

bool EnsureDirectory(const std::string& realPath);

}

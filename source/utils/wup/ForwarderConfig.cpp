#include "ForwarderConfig.hpp"

#include <cstdio>
#include <sys/stat.h>

namespace wup {

namespace {

constexpr const char* kForwarderDir = "storage_sd:/wiiu/forwarders";

}

std::string ForwarderConfigRealPath(uint32_t titleIdLow) {
    char path[96];
    std::snprintf(path, sizeof(path), "%s/%08X.txt", kForwarderDir, titleIdLow);
    return path;
}

bool ForwarderConfigExists(uint32_t titleIdLow) {
    FILE* file = std::fopen(ForwarderConfigRealPath(titleIdLow).c_str(), "rb");
    if (!file) {
        return false;
    }
    std::fclose(file);
    return true;
}

bool EnsureDirectory(const std::string& realPath) {
    const size_t colon = realPath.find(":/");
    if (colon == std::string::npos) {
        return false;
    }
    size_t start = colon + 2;
    while (start < realPath.size()) {
        const size_t slash = realPath.find('/', start);
        const std::string part = (slash == std::string::npos)
                               ? realPath
                               : realPath.substr(0, slash);
        if (!part.empty()) {
            mkdir(part.c_str(), 0777);
        }
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }
    return true;
}

bool WriteForwarderConfig(uint32_t titleIdLow, const std::string& relativePath,
                          std::string& error) {
    EnsureDirectory("storage_sd:/wiiu");
    EnsureDirectory(kForwarderDir);

    const std::string path = ForwarderConfigRealPath(titleIdLow);
    FILE* file = std::fopen(path.c_str(), "wb");
    if (!file) {
        error = "Could not write the forwarder config file.";
        return false;
    }
    const bool written = std::fwrite(relativePath.data(), 1, relativePath.size(), file) ==
                         relativePath.size();
    const bool newline = std::fputc('\n', file) != EOF;
    if (std::fclose(file) != 0 || !written || !newline) {
        std::remove(path.c_str());
        error = "Could not write the forwarder config file.";
        return false;
    }
    return true;
}

void RemoveForwarderConfig(uint32_t titleIdLow) {
    std::remove(ForwarderConfigRealPath(titleIdLow).c_str());
}

}

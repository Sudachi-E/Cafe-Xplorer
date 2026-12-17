#pragma once

#include <cstdint>
#include <string>

namespace UpdateNet {

    void Start();

    bool Connected();

    bool Get(const std::string &url, const char *extraHeader, std::string &out,
             std::string &error, long timeoutSeconds);

    bool Download(const std::string &url, long long expected, const std::string &path,
                  std::string &error, const volatile bool *cancel,
                  void (*progress)(long long done, long long total));

    bool Sha256File(const std::string &path, std::string &hex, long long *size);
}

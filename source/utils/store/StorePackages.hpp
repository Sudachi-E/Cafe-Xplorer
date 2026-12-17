#pragma once

#include <string>
#include <vector>

namespace store {

constexpr const char *kRepoUrl     = "https://wiiu.cdn.fortheusers.org/repo.json";
constexpr const char *kZipUrlBase  = "https://wiiu.cdn.fortheusers.org/zips/";
constexpr const char *kZipUrlEnd   = ".zip";
constexpr const char *kIconUrlBase = "https://wiiu.cdn.fortheusers.org/packages/";
constexpr const char *kIconUrlEnd  = "/icon.png";
constexpr const char *kBannerUrlEnd = "/screen.png";

struct Package {
    std::string name;
    std::string title;
    std::string author;
    std::string category;
    std::string version;
    std::string description;
    std::string details;
    std::string changelog;
    std::string updated;
    std::string binary;
    long long   downloadBytes = 0;
    long long   extractedBytes = 0;
    int         screens = 0;
    long long   downloads = 0;
    long long   updatedNum = 0;
};

bool ParseRepo(const std::string &json, std::vector<Package> &packages, std::string &error);

std::string ZipUrl(const Package &package);

std::string IconUrl(const Package &package);

std::string BannerUrl(const Package &package);

std::string ScreenUrl(const Package &package, int number);

}

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "ArchiveExtractor.hpp"

namespace ArchiveExtractor {

bool ListRarArchive(const std::string& archiveRealPath, std::vector<Entry>& entries, std::string& error);

bool ExtractRarArchive(const std::string& archiveRealPath,
                       const std::string& destinationRealDir,
                       const std::function<void(const std::string& currentFile,
                                                uint64_t bytesDone,
                                                uint64_t bytesTotal)>& progress,
                       std::string& error);

// Extracts one entry, or everything inside a directory entry, from the archive.
bool ExtractRarEntry(const std::string& archiveRealPath,
                     const std::string& entryPath,
                     const std::string& destinationRealDir,
                     const std::function<void(const std::string& currentFile,
                                              uint64_t bytesDone,
                                              uint64_t bytesTotal)>& progress,
                     std::string& error);

}

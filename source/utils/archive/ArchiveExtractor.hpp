#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ArchiveExtractor {

enum class Format {
    None,
    Zip,
    Rar
};

struct Entry {
    std::string path;
    uint64_t size = 0;
    uint32_t dosDateTime = 0;
    bool isDirectory = false;
};

using ProgressCallback = std::function<void(const std::string& currentFile,
                                            uint64_t bytesDone,
                                            uint64_t bytesTotal)>;

using EntryFilter = std::function<bool(const std::string& entryPath)>;

Format DetectFormat(const std::string& fileName);

bool IsArchive(const std::string& fileName);

std::string DestinationName(const std::string& fileName);

bool List(const std::string& archivePath, std::vector<Entry>& entries, std::string& error);

bool Extract(const std::string& archivePath,
             const std::string& destinationDir,
             const ProgressCallback& progress,
             std::string& error,
             const EntryFilter& filter = nullptr);

bool ExtractEntry(const std::string& archivePath,
                  const std::string& entryPath,
                  const std::string& destinationDir,
                  const ProgressCallback& progress,
                  std::string& error);

bool Compress(const std::string& sourcePath,
              const std::string& destinationZipPath,
              const ProgressCallback& progress,
              std::string& error);

}

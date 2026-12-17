#include "ArchiveExtractor.hpp"
#include "RarExtractor.hpp"
#include "../../filemanager/PathConverter.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

#include <sys/stat.h>
#include <whb/log.h>
#include <zlib.h>

namespace {

constexpr size_t IO_BUFFER_SIZE = 64 * 1024;

uint16_t ReadU16(const uint8_t* data) {
    return static_cast<uint16_t>(data[0] | (data[1] << 8));
}

uint32_t ReadU32(const uint8_t* data) {
    return static_cast<uint32_t>(data[0])
         | (static_cast<uint32_t>(data[1]) << 8)
         | (static_cast<uint32_t>(data[2]) << 16)
         | (static_cast<uint32_t>(data[3]) << 24);
}

uint64_t ReadU64(const uint8_t* data) {
    return static_cast<uint64_t>(ReadU32(data))
         | (static_cast<uint64_t>(ReadU32(data + 4)) << 32);
}

std::string BaseName(const std::string& path) {
    size_t lastSlash = path.find_last_of('/');
    return (lastSlash == std::string::npos) ? path : path.substr(lastSlash + 1);
}

// Keeps progress callbacks from redrawing the screen for every small chunk.
ArchiveExtractor::ProgressCallback ThrottleProgress(
    const ArchiveExtractor::ProgressCallback& progress, uint64_t& lastReportedBytes) {
    if (!progress) {
        return {};
    }
    return [progress, &lastReportedBytes](const std::string& currentFile, uint64_t bytesDone,
                                          uint64_t bytesTotal) {
        uint64_t step = (bytesTotal > 0) ? std::max<uint64_t>(bytesTotal / 100, 256 * 1024)
                                         : 1024 * 1024;
        if (bytesDone != bytesTotal && bytesDone - lastReportedBytes < step) {
            return;
        }
        lastReportedBytes = bytesDone;
        progress(currentFile, bytesDone, bytesTotal);
    };
}

// ZIP stores entry names in CP437 unless the UTF-8 flag (bit 11) is set, so the
// bytes above 0x7F have to be translated for the file list to show real names.
const uint16_t CP437_HIGH_HALF[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7,
    0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
    0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9,
    0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
    0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA,
    0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
    0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
    0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B,
    0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4,
    0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
    0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248,
    0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0
};

std::string Cp437ToUtf8(const std::string& name) {
    std::string result;
    result.reserve(name.size() + 8);

    for (unsigned char character : name) {
        if (character < 0x80) {
            result.push_back(static_cast<char>(character));
            continue;
        }

        uint32_t codePoint = CP437_HIGH_HALF[character - 0x80];
        if (codePoint < 0x800) {
            result.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
            result.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
        } else {
            result.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
            result.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
            result.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
        }
    }

    return result;
}

std::string StripExtension(const std::string& name) {
    size_t lastSlash = name.find_last_of('/');
    size_t lastDot = name.find_last_of('.');
    if (lastDot == std::string::npos || lastDot == 0) {
        return name;
    }
    if (lastSlash != std::string::npos && lastDot < lastSlash) {
        return name;
    }
    return name.substr(0, lastDot);
}

bool ReadExact(std::ifstream& file, uint64_t offset, void* buffer, size_t size) {
    file.clear();
    file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!file.good()) {
        return false;
    }
    file.read(static_cast<char*>(buffer), static_cast<std::streamsize>(size));
    return static_cast<size_t>(file.gcount()) == size;
}

bool CreateDirectoryAt(const std::string& path) {
    struct stat entryStat;
    if (stat(path.c_str(), &entryStat) == 0) {
        if (S_ISDIR(entryStat.st_mode)) {
            return true;
        }
        WHBLogPrintf("Archive: %s exists and is not a directory", path.c_str());
        return false;
    }

    errno = 0;
    if (mkdir(path.c_str(), 0777) == 0) {
        return true;
    }
    int mkdirError = errno;

    if (mkdirError == EEXIST
        && (stat(path.c_str(), &entryStat) != 0 || S_ISDIR(entryStat.st_mode))) {
        return true;
    }

    WHBLogPrintf("Archive: failed to create directory %s (errno %d)", path.c_str(), mkdirError);
    return false;
}

// Splits an entry name into path components, rejecting anything that could
// escape the destination folder.
bool SplitEntryPath(const std::string& entryName, std::vector<std::string>& components) {
    components.clear();

    std::string name = entryName;
    std::replace(name.begin(), name.end(), '\\', '/');

    size_t position = 0;
    while (position <= name.size()) {
        size_t nextSlash = name.find('/', position);
        std::string part = (nextSlash == std::string::npos)
            ? name.substr(position)
            : name.substr(position, nextSlash - position);

        if (!part.empty() && part != ".") {
            if (part == ".." || part.find(':') != std::string::npos) {
                return false;
            }
            components.push_back(part);
        }

        if (nextSlash == std::string::npos) {
            break;
        }
        position = nextSlash + 1;
    }

    return true;
}

std::string JoinComponents(const std::string& destination, const std::vector<std::string>& components,
                           size_t count) {
    std::string path = destination;
    if (!path.empty() && path.back() != '/') {
        path += "/";
    }
    for (size_t i = 0; i < count; i++) {
        path += components[i];
        if (i + 1 < count) {
            path += "/";
        }
    }
    return path;
}

// Creates the folders of an entry path below a folder that already exists. Only
// the levels below that folder are created: the volume path itself ("fs:/vol")
// cannot always be queried or created on the devoptabs used here.
bool EnsureDirectoryUnder(const std::string& baseRealPath,
                          const std::vector<std::string>& components, size_t count) {
    if (count == 0) {
        return true;
    }
    if (baseRealPath.empty()) {
        return false;
    }

    std::string current = baseRealPath;
    for (size_t i = 0; i < count; i++) {
        if (current.back() != '/') {
            current += "/";
        }
        current += components[i];
        if (!CreateDirectoryAt(current)) {
            return false;
        }
    }

    return true;
}

struct ZipEntry {
    std::string name;
    uint16_t flags = 0;
    uint16_t method = 0;
    uint32_t crc = 0;
    uint64_t compressedSize = 0;
    uint64_t uncompressedSize = 0;
    uint64_t localHeaderOffset = 0;
    uint32_t dosDateTime = 0;
    bool isDirectory = false;
};

struct ZipDirectoryInfo {
    uint64_t entryCount = 0;
    uint64_t size = 0;
    uint64_t offset = 0;
};

bool FindEndOfCentralDirectory(std::ifstream& file, uint64_t fileSize, uint8_t* eocd,
                               uint64_t& eocdOffset) {
    constexpr uint64_t MAX_SCAN = 66000; // 64 KiB comment plus the record itself
    uint64_t scanSize = std::min(fileSize, MAX_SCAN);
    if (scanSize < 22) {
        return false;
    }

    std::vector<uint8_t> tail(static_cast<size_t>(scanSize));
    if (!ReadExact(file, fileSize - scanSize, tail.data(), tail.size())) {
        return false;
    }

    for (size_t i = tail.size() - 22 + 1; i-- > 0;) {
        if (ReadU32(&tail[i]) != 0x06054b50u) {
            continue;
        }
        uint16_t commentLength = ReadU16(&tail[i + 20]);
        if (i + 22 + commentLength <= tail.size()) {
            std::memcpy(eocd, &tail[i], 22);
            eocdOffset = fileSize - scanSize + i;
            return true;
        }
    }

    return false;
}

bool ReadZipDirectoryInfo(std::ifstream& file, uint64_t eocdOffset, const uint8_t* eocd,
                          ZipDirectoryInfo& info) {
    info.entryCount = ReadU16(eocd + 10);
    info.size = ReadU32(eocd + 12);
    info.offset = ReadU32(eocd + 16);

    bool needsZip64 = info.entryCount == 0xFFFF
                   || info.size == 0xFFFFFFFFu
                   || info.offset == 0xFFFFFFFFu;
    if (!needsZip64) {
        return true;
    }

    // ZIP64 keeps a locator record right before the normal end record.
    if (eocdOffset < 20) {
        return false;
    }

    uint8_t locator[20];
    if (!ReadExact(file, eocdOffset - 20, locator, sizeof(locator))) {
        return false;
    }
    if (ReadU32(locator) != 0x07064b50u) {
        return false;
    }

    uint8_t record[56];
    if (!ReadExact(file, ReadU64(locator + 8), record, sizeof(record))) {
        return false;
    }
    if (ReadU32(record) != 0x06064b50u) {
        return false;
    }

    info.entryCount = ReadU64(record + 32);
    info.size = ReadU64(record + 40);
    info.offset = ReadU64(record + 48);
    return true;
}

bool ParseZipDirectory(std::ifstream& file, uint64_t fileSize, std::vector<ZipEntry>& entries,
                       std::string& error) {
    uint8_t eocd[22];
    uint64_t eocdOffset = 0;
    if (!FindEndOfCentralDirectory(file, fileSize, eocd, eocdOffset)) {
        error = "This file is not a valid ZIP archive.";
        return false;
    }

    ZipDirectoryInfo info;
    if (!ReadZipDirectoryInfo(file, eocdOffset, eocd, info)) {
        error = "The ZIP directory is damaged.";
        return false;
    }
    if (info.size == 0 || info.offset >= fileSize || info.size > fileSize) {
        error = (info.entryCount == 0) ? "The archive is empty." : "The ZIP directory is damaged.";
        return false;
    }

    std::vector<uint8_t> directory(static_cast<size_t>(info.size));
    if (!ReadExact(file, info.offset, directory.data(), directory.size())) {
        error = "The ZIP directory could not be read.";
        return false;
    }

    size_t position = 0;
    while (position + 46 <= directory.size()) {
        const uint8_t* record = &directory[position];
        if (ReadU32(record) != 0x02014b50u) {
            break;
        }

        ZipEntry entry;
        uint16_t versionMadeBy = ReadU16(record + 4);
        entry.flags = ReadU16(record + 8);
        entry.method = ReadU16(record + 10);
        entry.crc = ReadU32(record + 16);
        entry.compressedSize = ReadU32(record + 20);
        entry.uncompressedSize = ReadU32(record + 24);
        uint16_t nameLength = ReadU16(record + 28);
        uint16_t extraLength = ReadU16(record + 30);
        uint16_t commentLength = ReadU16(record + 32);
        uint32_t externalAttributes = ReadU32(record + 38);
        entry.localHeaderOffset = ReadU32(record + 42);
        entry.dosDateTime = (static_cast<uint32_t>(ReadU16(record + 14)) << 16)
                          | ReadU16(record + 12);

        if (position + 46u + nameLength > directory.size()) {
            break;
        }
        entry.name.assign(reinterpret_cast<const char*>(record + 46), nameLength);
        if ((entry.flags & 0x0800) == 0) {
            entry.name = Cp437ToUtf8(entry.name);
        }

        // ZIP64 extended information replaces the 32 bit fields when needed.
        const uint8_t* extra = record + 46 + nameLength;
        size_t extraPosition = 0;
        while (extraPosition + 4 <= extraLength) {
            uint16_t id = ReadU16(extra + extraPosition);
            uint16_t size = ReadU16(extra + extraPosition + 2);
            if (extraPosition + 4 + size > extraLength) {
                break;
            }
            if (id == 0x0001) {
                size_t fieldPosition = extraPosition + 4;
                size_t fieldEnd = extraPosition + 4 + size;
                if (entry.uncompressedSize == 0xFFFFFFFFu && fieldPosition + 8 <= fieldEnd) {
                    entry.uncompressedSize = ReadU64(extra + fieldPosition);
                    fieldPosition += 8;
                }
                if (entry.compressedSize == 0xFFFFFFFFu && fieldPosition + 8 <= fieldEnd) {
                    entry.compressedSize = ReadU64(extra + fieldPosition);
                    fieldPosition += 8;
                }
                if (entry.localHeaderOffset == 0xFFFFFFFFu && fieldPosition + 8 <= fieldEnd) {
                    entry.localHeaderOffset = ReadU64(extra + fieldPosition);
                    fieldPosition += 8;
                }
            }
            extraPosition += 4 + size;
        }

        // Entries created on Unix keep the file mode in the upper attribute bits.
        uint32_t unixMode = externalAttributes >> 16;
        entry.isDirectory = (!entry.name.empty() && entry.name.back() == '/')
                         || ((versionMadeBy >> 8) == 3 && (unixMode & 0xF000) == 0x4000);

        entries.push_back(entry);
        position += 46u + nameLength + extraLength + commentLength;
    }

    if (entries.empty()) {
        error = "The ZIP archive is empty or damaged.";
        return false;
    }

    return true;
}

bool ExtractZipEntry(std::ifstream& file, const ZipEntry& entry, const std::string& destination,
                     uint64_t& bytesDone, uint64_t bytesTotal,
                     const ArchiveExtractor::ProgressCallback& progress, std::string& error) {
    std::vector<std::string> components;
    if (!SplitEntryPath(entry.name, components)) {
        error = "The archive contains an unsafe path: " + entry.name;
        return false;
    }
    if (components.empty()) {
        return true;
    }

    if (entry.isDirectory) {
        if (!EnsureDirectoryUnder(destination, components, components.size())) {
            error = "Could not create the folder " + components.back() + ".";
            return false;
        }
        return true;
    }

    if ((entry.flags & 0x0001) != 0) {
        error = "Password protected archives are not supported.";
        return false;
    }
    if (entry.method != 0 && entry.method != 8) {
        error = "Unsupported compression method in " + components.back() + ".";
        return false;
    }

    // The local header in front of the data tells how long the stored names are.
    uint8_t localHeader[30];
    if (!ReadExact(file, entry.localHeaderOffset, localHeader, sizeof(localHeader))
        || ReadU32(localHeader) != 0x04034b50u) {
        error = "The archive is damaged near " + components.back() + ".";
        return false;
    }
    uint64_t dataOffset = entry.localHeaderOffset + 30
                        + ReadU16(localHeader + 26) + ReadU16(localHeader + 28);

    if (!EnsureDirectoryUnder(destination, components, components.size() - 1)) {
        error = "Could not create the folder for " + components.back() + ".";
        return false;
    }

    const std::string displayName = components.back();
    std::string outputPath = JoinComponents(destination, components, components.size());
    std::ofstream output(outputPath.c_str(), std::ios::binary | std::ios::trunc);
    if (!output.is_open()) {
        error = "Could not create " + displayName + ".";
        return false;
    }

    std::vector<uint8_t> inputBuffer(IO_BUFFER_SIZE);
    std::vector<uint8_t> outputBuffer(IO_BUFFER_SIZE);
    bool ok = true;
    uLong actualCrc = crc32(0L, Z_NULL, 0);

    file.clear();
    file.seekg(static_cast<std::streamoff>(dataOffset), std::ios::beg);
    if (!file.good()) {
        error = "The archive is damaged near " + displayName + ".";
        return false;
    }

    if (entry.method == 0) {
        uint64_t remaining = entry.compressedSize;
        while (remaining > 0 && ok) {
            size_t chunk = static_cast<size_t>(std::min<uint64_t>(remaining, inputBuffer.size()));
            file.read(reinterpret_cast<char*>(inputBuffer.data()), static_cast<std::streamsize>(chunk));
            if (static_cast<size_t>(file.gcount()) != chunk) {
                ok = false;
                break;
            }
            output.write(reinterpret_cast<const char*>(inputBuffer.data()),
                         static_cast<std::streamsize>(chunk));
            if (!output.good()) {
                ok = false;
                break;
            }
            actualCrc = crc32(actualCrc, inputBuffer.data(), static_cast<uInt>(chunk));
            remaining -= chunk;
            bytesDone += chunk;
            if (progress) {
                progress(displayName, bytesDone, bytesTotal);
            }
        }
    } else {
        z_stream stream;
        std::memset(&stream, 0, sizeof(stream));
        if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
            error = "Decompression could not start.";
            return false;
        }

        uint64_t inputRemaining = entry.compressedSize;
        uint64_t outputRemaining = entry.uncompressedSize;

        while (outputRemaining > 0 && ok) {
            if (stream.avail_in == 0) {
                size_t chunk = static_cast<size_t>(std::min<uint64_t>(inputRemaining,
                                                                     inputBuffer.size()));
                if (chunk == 0) {
                    ok = false;
                    break;
                }
                file.read(reinterpret_cast<char*>(inputBuffer.data()),
                          static_cast<std::streamsize>(chunk));
                if (static_cast<size_t>(file.gcount()) != chunk) {
                    ok = false;
                    break;
                }
                inputRemaining -= chunk;
                stream.next_in = inputBuffer.data();
                stream.avail_in = static_cast<uInt>(chunk);
            }

            uInt target = static_cast<uInt>(std::min<uint64_t>(outputBuffer.size(), outputRemaining));
            stream.next_out = outputBuffer.data();
            stream.avail_out = target;

            int result = inflate(&stream, Z_NO_FLUSH);
            if (result != Z_OK && result != Z_STREAM_END) {
                ok = false;
                break;
            }

            size_t produced = target - stream.avail_out;
            if (produced == 0) {
                ok = false;
                break;
            }

            output.write(reinterpret_cast<const char*>(outputBuffer.data()),
                         static_cast<std::streamsize>(produced));
            if (!output.good()) {
                ok = false;
                break;
            }

            actualCrc = crc32(actualCrc, outputBuffer.data(), static_cast<uInt>(produced));
            outputRemaining -= produced;
            bytesDone += produced;
            if (progress) {
                progress(displayName, bytesDone, bytesTotal);
            }
        }

        inflateEnd(&stream);
    }

    output.close();

    if (ok && static_cast<uint32_t>(actualCrc) != entry.crc) {
        error = "The contents of " + displayName + " are damaged.";
        ok = false;
    }

    if (!ok) {
        // Do not leave a half written file behind.
        std::remove(outputPath.c_str());
        if (error.empty()) {
            error = "Could not extract " + displayName + ".";
        }
        return false;
    }

    return true;
}

bool ExtractZipArchive(const std::string& archiveRealPath, const std::string& destinationRealPath,
                       const ArchiveExtractor::ProgressCallback& progress, std::string& error,
                       const ArchiveExtractor::EntryFilter& filter) {
    std::ifstream file(archiveRealPath.c_str(), std::ios::binary);
    if (!file.is_open()) {
        error = "The archive could not be opened.";
        return false;
    }

    file.seekg(0, std::ios::end);
    uint64_t fileSize = static_cast<uint64_t>(file.tellg());
    if (fileSize == 0) {
        error = "The archive is empty.";
        return false;
    }

    std::vector<ZipEntry> entries;
    if (!ParseZipDirectory(file, fileSize, entries, error)) {
        return false;
    }

    if (!CreateDirectoryAt(destinationRealPath)) {
        error = "The destination folder could not be created.";
        return false;
    }

    uint64_t totalBytes = 0;
    for (const auto& entry : entries) {
        if (!entry.isDirectory && (!filter || filter(entry.name))) {
            totalBytes += entry.uncompressedSize;
        }
    }

    WHBLogPrintf("Archive: extracting %zu ZIP entries (%llu bytes)", entries.size(),
                 static_cast<unsigned long long>(totalBytes));

    uint64_t bytesDone = 0;
    for (const auto& entry : entries) {
        if (filter && !filter(entry.name)) {
            continue;
        }
        if (!ExtractZipEntry(file, entry, destinationRealPath, bytesDone, totalBytes,
                             progress, error)) {
            return false;
        }
    }

    return true;
}

bool ListZipArchive(const std::string& archiveRealPath, std::vector<ArchiveExtractor::Entry>& entries,
                    std::string& error) {
    std::ifstream file(archiveRealPath.c_str(), std::ios::binary);
    if (!file.is_open()) {
        error = "The archive could not be opened.";
        return false;
    }

    file.seekg(0, std::ios::end);
    uint64_t fileSize = static_cast<uint64_t>(file.tellg());
    if (fileSize == 0) {
        error = "The archive is empty.";
        return false;
    }

    std::vector<ZipEntry> zipEntries;
    if (!ParseZipDirectory(file, fileSize, zipEntries, error)) {
        return false;
    }

    entries.clear();
    entries.reserve(zipEntries.size());
    for (const auto& zipEntry : zipEntries) {
        ArchiveExtractor::Entry entry;
        entry.path = zipEntry.name;
        while (!entry.path.empty() && entry.path.back() == '/') {
            entry.path.pop_back();
        }
        if (entry.path.empty()) {
            continue;
        }
        entry.isDirectory = zipEntry.isDirectory;
        entry.size = zipEntry.isDirectory ? 0 : zipEntry.uncompressedSize;
        entry.dosDateTime = zipEntry.dosDateTime;
        entries.push_back(entry);
    }

    return true;
}

// True when a listing entry is the selected item or lives inside it.
bool MatchesSelection(const std::string& entryName, const std::string& selection) {
    std::string name = entryName;
    while (!name.empty() && name.back() == '/') {
        name.pop_back();
    }
    if (name == selection) {
        return true;
    }
    return name.size() > selection.size()
        && name.compare(0, selection.size(), selection) == 0
        && name[selection.size()] == '/';
}

bool ExtractZipSelection(const std::string& archiveRealPath, const std::string& selection,
                         const std::string& destinationRealPath,
                         const ArchiveExtractor::ProgressCallback& progress, std::string& error) {
    std::ifstream file(archiveRealPath.c_str(), std::ios::binary);
    if (!file.is_open()) {
        error = "The archive could not be opened.";
        return false;
    }

    file.seekg(0, std::ios::end);
    uint64_t fileSize = static_cast<uint64_t>(file.tellg());
    if (fileSize == 0) {
        error = "The archive is empty.";
        return false;
    }

    std::vector<ZipEntry> entries;
    if (!ParseZipDirectory(file, fileSize, entries, error)) {
        return false;
    }

    // The selected item is placed directly in the destination folder, so the
    // path it has above it inside the archive is dropped.
    size_t stripLength = selection.find_last_of('/');
    stripLength = (stripLength == std::string::npos) ? 0 : stripLength + 1;

    std::vector<ZipEntry> selected;
    uint64_t totalBytes = 0;
    for (const auto& entry : entries) {
        if (!MatchesSelection(entry.name, selection)) {
            continue;
        }

        ZipEntry relative = entry;
        relative.name = (stripLength < entry.name.size())
            ? entry.name.substr(stripLength) : std::string();
        if (!entry.isDirectory) {
            totalBytes += entry.uncompressedSize;
        }
        selected.push_back(relative);
    }

    if (selected.empty()) {
        error = "The selected item is not in the archive.";
        return false;
    }

    if (!CreateDirectoryAt(destinationRealPath)) {
        error = "The destination folder could not be created.";
        return false;
    }

    WHBLogPrintf("Archive: extracting %zu ZIP entries (%llu bytes) from selection %s",
                 selected.size(), static_cast<unsigned long long>(totalBytes),
                 selection.c_str());

    uint64_t bytesDone = 0;
    for (const auto& entry : selected) {
        if (!ExtractZipEntry(file, entry, destinationRealPath, bytesDone, totalBytes,
                             progress, error)) {
            return false;
        }
    }

    return true;
}

} // namespace

namespace ArchiveExtractor {

Format DetectFormat(const std::string& fileName) {
    std::string lower = fileName;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    if (lower.ends_with(".zip")) {
        return Format::Zip;
    }
    if (lower.ends_with(".rar")) {
        return Format::Rar;
    }
    return Format::None;
}

bool IsArchive(const std::string& fileName) {
    return DetectFormat(fileName) != Format::None;
}

std::string DestinationName(const std::string& fileName) {
    return StripExtension(BaseName(fileName));
}

bool List(const std::string& archivePath, std::vector<Entry>& entries, std::string& error) {
    error.clear();
    entries.clear();

    Format format = DetectFormat(archivePath);
    if (format == Format::None) {
        error = "Only ZIP and RAR archives can be opened.";
        return false;
    }

    std::string archiveRealPath = PathConverter::ToRealPath(archivePath);
    if (format == Format::Rar) {
        return ListRarArchive(archiveRealPath, entries, error);
    }
    return ListZipArchive(archiveRealPath, entries, error);
}

bool Extract(const std::string& archivePath, const std::string& destinationDir,
             const ProgressCallback& progress, std::string& error,
             const EntryFilter& filter) {
    error.clear();

    Format format = DetectFormat(archivePath);
    if (format == Format::None) {
        error = "Only ZIP and RAR archives can be extracted.";
        return false;
    }

    std::string archiveRealPath = PathConverter::ToRealPath(archivePath);
    std::string destinationRealPath = PathConverter::ToRealPath(destinationDir);

    uint64_t lastReportedBytes = 0;
    ProgressCallback throttledProgress = ThrottleProgress(progress, lastReportedBytes);

    if (format == Format::Rar) {
        return ExtractRarArchive(archiveRealPath, destinationRealPath, throttledProgress, error);
    }
    return ExtractZipArchive(archiveRealPath, destinationRealPath, throttledProgress, error,
                             filter);
}

bool ExtractEntry(const std::string& archivePath, const std::string& entryPath,
                  const std::string& destinationDir, const ProgressCallback& progress,
                  std::string& error) {
    error.clear();

    std::string selection = entryPath;
    std::replace(selection.begin(), selection.end(), '\\', '/');
    while (!selection.empty() && selection.back() == '/') {
        selection.pop_back();
    }
    if (selection.empty()) {
        error = "No archive item was selected.";
        return false;
    }

    Format format = DetectFormat(archivePath);
    if (format == Format::None) {
        error = "Only ZIP and RAR archives can be extracted.";
        return false;
    }

    std::string archiveRealPath = PathConverter::ToRealPath(archivePath);
    std::string destinationRealPath = PathConverter::ToRealPath(destinationDir);

    uint64_t lastReportedBytes = 0;
    ProgressCallback throttledProgress = ThrottleProgress(progress, lastReportedBytes);

    if (format == Format::Rar) {
        return ExtractRarEntry(archiveRealPath, selection, destinationRealPath,
                               throttledProgress, error);
    }
    return ExtractZipSelection(archiveRealPath, selection, destinationRealPath,
                               throttledProgress, error);
}

}

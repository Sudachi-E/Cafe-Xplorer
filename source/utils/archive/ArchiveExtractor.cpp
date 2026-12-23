#include "ArchiveExtractor.hpp"
#include "RarExtractor.hpp"
#include "../../filemanager/PathConverter.hpp"
#include "../../filemanager/FileWorkPool.hpp"
#include "../../filemanager/FileIoLock.hpp"

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <vector>

#include <dirent.h>
#include <sys/stat.h>
#include <whb/log.h>
#include <zlib.h>

namespace {

constexpr size_t IO_BUFFER_SIZE = 64 * 1024;

struct ParallelArchiveProgress {
    std::mutex lock;
    std::string name;
    std::string error;
    uint64_t bytesDone = 0;
    uint64_t bytesTotal = 0;
    std::atomic<bool> abort{false};
    std::atomic<bool> failed{false};
};

void SetArchiveProgressName(ParallelArchiveProgress& state, const std::string& name) {
    std::lock_guard<std::mutex> lock(state.lock);
    state.name = name;
}

void SetArchiveError(ParallelArchiveProgress& state, const std::string& message) {
    std::lock_guard<std::mutex> lock(state.lock);
    if (!state.failed.load()) {
        state.error = message;
        state.failed.store(true);
        state.abort.store(true);
    }
}

void WaitForArchiveJob(const std::shared_ptr<FileWorkPool::Job>& job,
                       const std::shared_ptr<ParallelArchiveProgress>& state,
                       const ArchiveExtractor::ProgressCallback& progress) {
    FileWorkPool::WaitFor(job, [state, progress]() {
        if (!progress) {
            return;
        }
        std::string name;
        uint64_t done = 0;
        uint64_t total = 0;
        {
            std::lock_guard<std::mutex> lock(state->lock);
            name = state->name;
            done = state->bytesDone;
            total = state->bytesTotal;
        }
        progress(name, done, total);
    }, 16);
    if (progress) {
        std::string name;
        uint64_t done = 0;
        uint64_t total = 0;
        {
            std::lock_guard<std::mutex> lock(state->lock);
            name = state->name;
            done = state->bytesDone;
            total = state->bytesTotal;
        }
        progress(name, done, total);
    }
}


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

bool ReadExactLocked(std::ifstream& file, uint64_t offset, void* buffer, size_t size) {
    std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
    return ReadExact(file, offset, buffer, size);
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

bool ExtractZipEntryParallel(const std::string& archiveRealPath, const ZipEntry& entry,
                             uint64_t dataOffset, const std::string& outputPath,
                             const std::string& displayName, ParallelArchiveProgress& state) {
    std::ifstream file;
    {
        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
        file.open(archiveRealPath.c_str(), std::ios::binary);
    }
    if (!file.is_open()) {
        SetArchiveError(state, "The archive could not be opened.");
        return false;
    }
    bool seekOk = false;
    {
        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
        file.clear();
        file.seekg(static_cast<std::streamoff>(dataOffset), std::ios::beg);
        seekOk = file.good();
    }
    if (!seekOk) {
        SetArchiveError(state, "The archive is damaged near " + displayName + ".");
        return false;
    }

    std::ofstream output;
    {
        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
        output.open(outputPath.c_str(), std::ios::binary | std::ios::trunc);
    }
    if (!output.is_open()) {
        SetArchiveError(state, "Could not create " + displayName + ".");
        return false;
    }

    std::vector<uint8_t> inputBuffer(IO_BUFFER_SIZE);
    std::vector<uint8_t> outputBuffer(IO_BUFFER_SIZE);
    bool ok = true;
    std::string error;
    uLong actualCrc = crc32(0L, Z_NULL, 0);

    if (entry.method == 0) {
        uint64_t remaining = entry.compressedSize;
        while (remaining > 0 && ok) {
            if (state.abort.load()) {
                ok = false;
                break;
            }
            size_t chunk = static_cast<size_t>(std::min<uint64_t>(remaining, inputBuffer.size()));
            bool readOk = false;
            {
                std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                file.read(reinterpret_cast<char*>(inputBuffer.data()), static_cast<std::streamsize>(chunk));
                readOk = static_cast<size_t>(file.gcount()) == chunk;
            }
            if (!readOk) {
                ok = false;
                break;
            }
            bool writeOk = false;
            {
                std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                output.write(reinterpret_cast<const char*>(inputBuffer.data()),
                             static_cast<std::streamsize>(chunk));
                writeOk = output.good();
            }
            if (!writeOk) {
                ok = false;
                break;
            }
            actualCrc = crc32(actualCrc, inputBuffer.data(), static_cast<uInt>(chunk));
            remaining -= chunk;
            {
                std::lock_guard<std::mutex> lock(state.lock);
                state.bytesDone += chunk;
            }
        }
    } else {
        z_stream stream;
        std::memset(&stream, 0, sizeof(stream));
        if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
            {
                std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                output.close();
                file.close();
                std::remove(outputPath.c_str());
            }
            SetArchiveError(state, "Decompression could not start.");
            return false;
        }

        uint64_t inputRemaining = entry.compressedSize;
        uint64_t outputRemaining = entry.uncompressedSize;

        while (outputRemaining > 0 && ok) {
            if (state.abort.load()) {
                ok = false;
                break;
            }
            if (stream.avail_in == 0) {
                size_t chunk = static_cast<size_t>(std::min<uint64_t>(inputRemaining,
                                                                     inputBuffer.size()));
                if (chunk == 0) {
                    ok = false;
                    break;
                }
                bool readOk = false;
                {
                    std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                    file.read(reinterpret_cast<char*>(inputBuffer.data()),
                              static_cast<std::streamsize>(chunk));
                    readOk = static_cast<size_t>(file.gcount()) == chunk;
                }
                if (!readOk) {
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

            bool writeOk = false;
            {
                std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                output.write(reinterpret_cast<const char*>(outputBuffer.data()),
                             static_cast<std::streamsize>(produced));
                writeOk = output.good();
            }
            if (!writeOk) {
                ok = false;
                break;
            }

            actualCrc = crc32(actualCrc, outputBuffer.data(), static_cast<uInt>(produced));
            outputRemaining -= produced;
            {
                std::lock_guard<std::mutex> lock(state.lock);
                state.bytesDone += produced;
            }
        }

        inflateEnd(&stream);
    }

    bool closeGood = false;
    {
        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
        output.close();
        file.close();
        closeGood = output.good();
    }
    if (ok && !closeGood) {
        ok = false;
    }

    if (ok && static_cast<uint32_t>(actualCrc) != entry.crc) {
        error = "The contents of " + displayName + " are damaged.";
        ok = false;
    }

    if (!ok) {
        {
            std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
            std::remove(outputPath.c_str());
        }
        if (error.empty()) {
            error = "Could not extract " + displayName + ".";
        }
        SetArchiveError(state, error);
        return false;
    }

    return true;
}

bool ExtractZipEntriesParallel(const std::string& archiveRealPath,
                               const std::vector<ZipEntry>& entries,
                               const std::string& destinationRealPath,
                               const ArchiveExtractor::ProgressCallback& progress,
                               std::string& error) {
    if (entries.empty()) {
        return true;
    }

    uint64_t totalBytes = 0;
    for (const auto& entry : entries) {
        if (!entry.isDirectory) {
            totalBytes += entry.uncompressedSize;
        }
    }

    auto state = std::make_shared<ParallelArchiveProgress>();
    {
        std::lock_guard<std::mutex> lock(state->lock);
        state->bytesTotal = totalBytes;
    }

    auto job = FileWorkPool::Submit([archiveRealPath, entries, destinationRealPath, state]() {
        for (const auto& entry : entries) {
            std::vector<std::string> components;
            if (!SplitEntryPath(entry.name, components)) {
                SetArchiveError(*state, "The archive contains an unsafe path: " + entry.name);
                return;
            }
            if (components.empty()) {
                continue;
            }
            if (entry.isDirectory) {
                continue;
            }
            if ((entry.flags & 0x0001) != 0) {
                SetArchiveError(*state, "Password protected archives are not supported.");
                return;
            }
            if (entry.method != 0 && entry.method != 8) {
                SetArchiveError(*state, "Unsupported compression method in " + components.back() + ".");
                return;
            }
        }

        struct ParallelZipWork {
            ZipEntry entry;
            uint64_t dataOffset = 0;
            std::string outputPath;
            std::string displayName;
        };

        std::vector<ParallelZipWork> work;
        {
            std::ifstream archiveFile;
            {
                std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                archiveFile.open(archiveRealPath.c_str(), std::ios::binary);
            }
            if (!archiveFile.is_open()) {
                SetArchiveError(*state, "The archive could not be opened.");
                return;
            }
            for (const auto& entry : entries) {
                std::vector<std::string> components;
                if (!SplitEntryPath(entry.name, components) || components.empty()) {
                    continue;
                }
                if (entry.isDirectory) {
                    if (!EnsureDirectoryUnder(destinationRealPath, components, components.size())) {
                        SetArchiveError(*state, "Could not create the folder " + components.back() + ".");
                        return;
                    }
                    continue;
                }
                if (!EnsureDirectoryUnder(destinationRealPath, components, components.size() - 1)) {
                    SetArchiveError(*state, "Could not create the folder for " + components.back() + ".");
                    return;
                }
                uint8_t localHeader[30];
                if (!ReadExactLocked(archiveFile, entry.localHeaderOffset, localHeader, sizeof(localHeader))
                    || ReadU32(localHeader) != 0x04034b50u) {
                    SetArchiveError(*state, "The archive is damaged near " + components.back() + ".");
                    return;
                }
                ParallelZipWork item;
                item.entry = entry;
                item.dataOffset = entry.localHeaderOffset + 30
                                + ReadU16(localHeader + 26) + ReadU16(localHeader + 28);
                item.displayName = components.back();
                item.outputPath = JoinComponents(destinationRealPath, components, components.size());
                work.push_back(std::move(item));
            }
            {
                std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                archiveFile.close();
            }
        }

        std::vector<std::function<void()>> tasks;
        tasks.reserve(work.size());
        for (const auto& item : work) {
            tasks.emplace_back([archiveRealPath, item, state]() {
                if (state->abort.load()) {
                    return;
                }
                SetArchiveProgressName(*state, item.displayName);
                ExtractZipEntryParallel(archiveRealPath, item.entry, item.dataOffset,
                                        item.outputPath, item.displayName, *state);
            });
        }
        FileWorkPool::RunParallel(std::move(tasks));
    });

    WaitForArchiveJob(job, state, progress);
    if (state->failed.load()) {
        std::lock_guard<std::mutex> lock(state->lock);
        error = state->error;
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

    std::vector<ZipEntry> selected;
    uint64_t totalBytes = 0;
    for (const auto& entry : entries) {
        if (filter && !filter(entry.name)) {
            continue;
        }
        selected.push_back(entry);
        if (!entry.isDirectory) {
            totalBytes += entry.uncompressedSize;
        }
    }

    WHBLogPrintf("Archive: extracting %zu ZIP entries (%llu bytes)", entries.size(),
                 static_cast<unsigned long long>(totalBytes));

    return ExtractZipEntriesParallel(archiveRealPath, selected, destinationRealPath, progress, error);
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

    return ExtractZipEntriesParallel(archiveRealPath, selected, destinationRealPath, progress, error);
}

struct CompressedFileData {
    bool ok = false;
    uint32_t crc = 0;
    uint64_t compressedSize = 0;
    uint64_t uncompressedSize = 0;
};

struct ZipWriteEntry {
    std::string name;
    uint16_t flags = 0;
    uint16_t method = 0;
    uint32_t crc = 0;
    uint64_t compressedSize = 0;
    uint64_t uncompressedSize = 0;
    uint64_t localHeaderOffset = 0;
    uint16_t dosTime = 0;
    uint16_t dosDate = 0;
    bool isDirectory = false;
    bool zip64Sizes = false;
};

struct ZipSourceItem {
    std::string realPath;
    std::string name;
    uint64_t size = 0;
    time_t modifiedTime = 0;
    bool isDirectory = false;
};

void PutU16(uint8_t* data, uint16_t value) {
    data[0] = static_cast<uint8_t>(value & 0xFF);
    data[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
}

void PutU32(uint8_t* data, uint32_t value) {
    data[0] = static_cast<uint8_t>(value & 0xFF);
    data[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
    data[2] = static_cast<uint8_t>((value >> 16) & 0xFF);
    data[3] = static_cast<uint8_t>((value >> 24) & 0xFF);
}

void PutU64(uint8_t* data, uint64_t value) {
    PutU32(data, static_cast<uint32_t>(value & 0xFFFFFFFFu));
    PutU32(data + 4, static_cast<uint32_t>((value >> 32) & 0xFFFFFFFFu));
}

bool WriteBytes(std::ofstream& output, const void* data, size_t size, uint64_t& bytesWritten) {
    if (size == 0) {
        return true;
    }
    output.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    if (!output.good()) {
        return false;
    }
    bytesWritten += size;
    return true;
}

void EncodeDosDateTime(time_t modifiedTime, uint16_t& dosTime, uint16_t& dosDate) {
    struct tm timeInfo = {};
    if (modifiedTime > 0) {
        gmtime_r(&modifiedTime, &timeInfo);
    }
    int year = timeInfo.tm_year + 1900;
    if (year < 1980) {
        year = 1980;
        timeInfo.tm_mon = 0;
        timeInfo.tm_mday = 1;
        timeInfo.tm_hour = 0;
        timeInfo.tm_min = 0;
        timeInfo.tm_sec = 0;
    }
    if (year > 2107) {
        year = 2107;
    }
    dosTime = static_cast<uint16_t>((timeInfo.tm_hour << 11)
                                  | (timeInfo.tm_min << 5)
                                  | (timeInfo.tm_sec / 2));
    dosDate = static_cast<uint16_t>(((year - 1980) << 9)
                                  | ((timeInfo.tm_mon + 1) << 5)
                                  | timeInfo.tm_mday);
}

bool WriteZipCentralDirectory(std::ofstream& output, const std::vector<ZipWriteEntry>& entries,
                              uint64_t& bytesWritten, std::string& error) {
    bool ok = true;
    uint64_t centralOffset = 0;
    uint64_t centralSize = 0;
    if (ok) {
        centralOffset = bytesWritten;
        for (const auto& entry : entries) {
            const bool zip64Uncompressed = entry.zip64Sizes || entry.uncompressedSize >= 0xFFFFFFFFull;
            const bool zip64Compressed = entry.zip64Sizes || entry.compressedSize >= 0xFFFFFFFFull;
            const bool zip64Offset = entry.localHeaderOffset >= 0xFFFFFFFFull;
            const bool zip64Central = zip64Uncompressed || zip64Compressed || zip64Offset;

            std::vector<uint8_t> extraPayload;
            if (zip64Uncompressed) {
                uint8_t value[8];
                PutU64(value, entry.uncompressedSize);
                extraPayload.insert(extraPayload.end(), value, value + 8);
            }
            if (zip64Compressed) {
                uint8_t value[8];
                PutU64(value, entry.compressedSize);
                extraPayload.insert(extraPayload.end(), value, value + 8);
            }
            if (zip64Offset) {
                uint8_t value[8];
                PutU64(value, entry.localHeaderOffset);
                extraPayload.insert(extraPayload.end(), value, value + 8);
            }

            std::vector<uint8_t> extra;
            if (!extraPayload.empty()) {
                extra.resize(4);
                PutU16(extra.data(), 0x0001);
                PutU16(extra.data() + 2, static_cast<uint16_t>(extraPayload.size()));
                extra.insert(extra.end(), extraPayload.begin(), extraPayload.end());
            }

            if (entry.name.size() > 0xFFFFu || extra.size() > 0xFFFFu) {
                error = "An item is too large to write into the ZIP file.";
                ok = false;
                break;
            }

            uint8_t centralHeader[46] = {};
            PutU32(centralHeader, 0x02014b50u);
            PutU16(centralHeader + 4, 0x031E);
            PutU16(centralHeader + 6, zip64Central ? 45 : 20);
            PutU16(centralHeader + 8, entry.flags);
            PutU16(centralHeader + 10, entry.method);
            PutU16(centralHeader + 12, entry.dosTime);
            PutU16(centralHeader + 14, entry.dosDate);
            PutU32(centralHeader + 16, entry.crc);
            PutU32(centralHeader + 20, zip64Compressed ? 0xFFFFFFFFu : static_cast<uint32_t>(entry.compressedSize));
            PutU32(centralHeader + 24, zip64Uncompressed ? 0xFFFFFFFFu : static_cast<uint32_t>(entry.uncompressedSize));
            PutU16(centralHeader + 28, static_cast<uint16_t>(entry.name.size()));
            PutU16(centralHeader + 30, static_cast<uint16_t>(extra.size()));
            PutU16(centralHeader + 32, 0);
            PutU16(centralHeader + 34, 0);
            PutU16(centralHeader + 36, 0);
            PutU32(centralHeader + 38, entry.isDirectory ? ((0040755u << 16) | 0x10u)
                                                         : (0100644u << 16));
            PutU32(centralHeader + 42, zip64Offset ? 0xFFFFFFFFu : static_cast<uint32_t>(entry.localHeaderOffset));

            if (!WriteBytes(output, centralHeader, sizeof(centralHeader), bytesWritten)
                || !WriteBytes(output, entry.name.data(), entry.name.size(), bytesWritten)
                || !WriteBytes(output, extra.data(), extra.size(), bytesWritten)) {
                error = "Could not write the ZIP file.";
                ok = false;
                break;
            }
        }
        centralSize = bytesWritten - centralOffset;
    }

    if (ok) {
        const uint64_t entryCount = entries.size();
        const bool needZip64End = entryCount >= 0xFFFFull
                               || centralSize >= 0xFFFFFFFFull
                               || centralOffset >= 0xFFFFFFFFull;
        if (needZip64End) {
            uint64_t zip64Offset = bytesWritten;
            uint8_t zip64Record[56] = {};
            PutU32(zip64Record, 0x06064b50u);
            PutU64(zip64Record + 4, 44);
            PutU16(zip64Record + 12, 45);
            PutU16(zip64Record + 14, 45);
            PutU32(zip64Record + 16, 0);
            PutU32(zip64Record + 20, 0);
            PutU64(zip64Record + 24, entryCount);
            PutU64(zip64Record + 32, entryCount);
            PutU64(zip64Record + 40, centralSize);
            PutU64(zip64Record + 48, centralOffset);
            if (!WriteBytes(output, zip64Record, sizeof(zip64Record), bytesWritten)) {
                error = "Could not write the ZIP file.";
                ok = false;
            }

            if (ok) {
                uint8_t locator[20] = {};
                PutU32(locator, 0x07064b50u);
                PutU32(locator + 4, 0);
                PutU64(locator + 8, zip64Offset);
                PutU32(locator + 16, 1);
                if (!WriteBytes(output, locator, sizeof(locator), bytesWritten)) {
                    error = "Could not write the ZIP file.";
                    ok = false;
                }
            }
        }

        if (ok) {
            uint8_t endRecord[22] = {};
            PutU32(endRecord, 0x06054b50u);
            PutU16(endRecord + 4, 0);
            PutU16(endRecord + 6, 0);
            PutU16(endRecord + 8, static_cast<uint16_t>(std::min<uint64_t>(entryCount, 0xFFFFull)));
            PutU16(endRecord + 10, static_cast<uint16_t>(std::min<uint64_t>(entryCount, 0xFFFFull)));
            PutU32(endRecord + 12, static_cast<uint32_t>(std::min<uint64_t>(centralSize, 0xFFFFFFFFull)));
            PutU32(endRecord + 16, static_cast<uint32_t>(std::min<uint64_t>(centralOffset, 0xFFFFFFFFull)));
            PutU16(endRecord + 20, 0);
            if (!WriteBytes(output, endRecord, sizeof(endRecord), bytesWritten)) {
                error = "Could not write the ZIP file.";
                ok = false;
            }
        }
    }
    return ok;
}

bool CollectZipItems(const std::string& realDir, const std::string& archiveDir,
                     std::vector<ZipSourceItem>& items, std::string& error) {
    DIR* dir = opendir(realDir.c_str());
    if (!dir) {
        error = "Could not open the folder " + BaseName(realDir) + ".";
        return false;
    }

    std::vector<std::string> names;
    struct dirent* entry;
    while ((entry = readdir(dir)) != nullptr) {
        if (std::string(entry->d_name) == "." || std::string(entry->d_name) == "..") {
            continue;
        }
        names.emplace_back(entry->d_name);
    }
    closedir(dir);
    std::sort(names.begin(), names.end());

    for (const std::string& name : names) {
        std::string realChild = realDir;
        if (realChild.empty() || realChild.back() != '/') {
            realChild += '/';
        }
        realChild += name;

        struct stat childStat;
        if (stat(realChild.c_str(), &childStat) != 0) {
            error = "Could not read " + name + ".";
            return false;
        }

        ZipSourceItem item;
        item.realPath = realChild;
        item.modifiedTime = childStat.st_mtime;
        if (S_ISDIR(childStat.st_mode)) {
            item.name = archiveDir + name + "/";
            item.isDirectory = true;
            items.push_back(item);
            if (!CollectZipItems(realChild, item.name, items, error)) {
                return false;
            }
        } else {
            item.name = archiveDir + name;
            item.isDirectory = false;
            item.size = childStat.st_size > 0 ? static_cast<uint64_t>(childStat.st_size) : 0;
            items.push_back(item);
        }
    }

    return true;
}

bool CompressFileToTemp(const ZipSourceItem& item, const std::string& tempPath,
                        ParallelArchiveProgress& state, CompressedFileData& result,
                        std::string& error) {
    std::ifstream input;
    {
        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
        input.open(item.realPath.c_str(), std::ios::binary);
    }
    if (!input.is_open()) {
        error = "Could not open " + BaseName(item.name) + ".";
        return false;
    }

    std::ofstream temp;
    {
        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
        temp.open(tempPath.c_str(), std::ios::binary | std::ios::trunc);
    }
    if (!temp.is_open()) {
        error = "Could not write the ZIP file.";
        return false;
    }

    z_stream stream;
    std::memset(&stream, 0, sizeof(stream));
    if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8,
                     Z_DEFAULT_STRATEGY) != Z_OK) {
        {
            std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
            input.close();
            temp.close();
            std::remove(tempPath.c_str());
        }
        error = "Compression could not start.";
        return false;
    }

    std::vector<uint8_t> inputBuffer(IO_BUFFER_SIZE);
    std::vector<uint8_t> outputBuffer(IO_BUFFER_SIZE);
    uLong checksum = crc32(0L, Z_NULL, 0);
    uint64_t uncompressedSize = 0;
    uint64_t compressedSize = 0;
    bool fileOk = true;

    while (true) {
        if (state.abort.load()) {
            fileOk = false;
            break;
        }
        std::streamsize bytesRead = 0;
        bool readBad = false;
        {
            std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
            input.read(reinterpret_cast<char*>(inputBuffer.data()),
                       static_cast<std::streamsize>(inputBuffer.size()));
            bytesRead = input.gcount();
            readBad = input.bad();
        }
        if (bytesRead <= 0) {
            if (readBad) {
                fileOk = false;
            }
            break;
        }

        checksum = crc32(checksum, inputBuffer.data(), static_cast<uInt>(bytesRead));
        uncompressedSize += static_cast<uint64_t>(bytesRead);
        stream.next_in = inputBuffer.data();
        stream.avail_in = static_cast<uInt>(bytesRead);

        while (stream.avail_in > 0) {
            if (state.abort.load()) {
                fileOk = false;
                break;
            }
            stream.next_out = outputBuffer.data();
            stream.avail_out = static_cast<uInt>(outputBuffer.size());
            int resultCode = deflate(&stream, Z_NO_FLUSH);
            if (resultCode != Z_OK) {
                error = "Could not write the ZIP file.";
                fileOk = false;
                break;
            }
            size_t produced = outputBuffer.size() - stream.avail_out;
            if (produced > 0) {
                bool writeGood = true;
                {
                    std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                    temp.write(reinterpret_cast<const char*>(outputBuffer.data()),
                               static_cast<std::streamsize>(produced));
                    writeGood = temp.good();
                }
                if (!writeGood) {
                    error = "Could not write the ZIP file.";
                    fileOk = false;
                    break;
                }
                compressedSize += produced;
            }
        }
        if (!fileOk) {
            break;
        }
        {
            std::lock_guard<std::mutex> lock(state.lock);
            state.bytesDone += static_cast<uint64_t>(bytesRead);
        }
    }

    if (fileOk) {
        int resultCode = Z_OK;
        while (resultCode != Z_STREAM_END) {
            stream.next_out = outputBuffer.data();
            stream.avail_out = static_cast<uInt>(outputBuffer.size());
            resultCode = deflate(&stream, Z_FINISH);
            if (resultCode != Z_OK && resultCode != Z_STREAM_END) {
                error = "Could not write the ZIP file.";
                fileOk = false;
                break;
            }
            size_t produced = outputBuffer.size() - stream.avail_out;
            if (produced > 0) {
                bool writeGood = true;
                {
                    std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                    temp.write(reinterpret_cast<const char*>(outputBuffer.data()),
                               static_cast<std::streamsize>(produced));
                    writeGood = temp.good();
                }
                if (!writeGood) {
                    error = "Could not write the ZIP file.";
                    fileOk = false;
                    break;
                }
                compressedSize += produced;
            }
        }
    }

    deflateEnd(&stream);

    bool closeGood = false;
    {
        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
        input.close();
        temp.close();
        closeGood = temp.good();
    }
    if (fileOk && !closeGood) {
        error = "Could not write the ZIP file.";
        fileOk = false;
    }

    if (!fileOk) {
        {
            std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
            std::remove(tempPath.c_str());
        }
        if (error.empty()) {
            error = "Could not read " + BaseName(item.name) + ".";
        }
        return false;
    }

    result.ok = true;
    result.crc = static_cast<uint32_t>(checksum);
    result.compressedSize = compressedSize;
    result.uncompressedSize = uncompressedSize;
    return true;
}

bool CompressZipArchiveSequential(const std::vector<ZipSourceItem>& items,
                                  const std::string& destinationRealPath,
                                  uint64_t totalBytes,
                                  ParallelArchiveProgress& state) {
    std::string error;
    std::ofstream output;
    {
        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
        output.open(destinationRealPath.c_str(), std::ios::binary | std::ios::trunc);
    }
    if (!output.is_open()) {
        SetArchiveError(state, "The ZIP file could not be created.");
        return false;
    }

    WHBLogPrintf("Archive: compressing %zu items (%llu bytes) into %s", items.size(),
                 static_cast<unsigned long long>(totalBytes), destinationRealPath.c_str());

    uint64_t bytesWritten = 0;
    uint64_t bytesDone = 0;
    std::vector<uint8_t> inputBuffer(IO_BUFFER_SIZE);
    std::vector<uint8_t> outputBuffer(IO_BUFFER_SIZE);
    std::vector<ZipWriteEntry> entries;
    entries.reserve(items.size());

    bool ok = true;
    for (const auto& item : items) {
        if (!ok) {
            break;
        }
        if (item.name.size() > 0xFFFFu) {
            error = "An item name is too long for a ZIP archive.";
            ok = false;
            break;
        }

        ZipWriteEntry zipEntry;
        zipEntry.name = item.name;
        zipEntry.flags = 0x0800;
        zipEntry.method = item.isDirectory ? 0 : 8;
        zipEntry.isDirectory = item.isDirectory;
        zipEntry.localHeaderOffset = bytesWritten;
        EncodeDosDateTime(item.modifiedTime, zipEntry.dosTime, zipEntry.dosDate);

        const bool zip64Sizes = !item.isDirectory && item.size >= 0xFF000000ull;
        zipEntry.zip64Sizes = zip64Sizes;

        const uint16_t nameLength = static_cast<uint16_t>(item.name.size());
        const uint16_t extraLength = zip64Sizes ? 20 : 0;
        const uint16_t versionNeeded = zip64Sizes ? 45 : 20;

        uint8_t localHeader[30] = {};
        PutU32(localHeader, 0x04034b50u);
        PutU16(localHeader + 4, versionNeeded);
        PutU16(localHeader + 6, zipEntry.flags);
        PutU16(localHeader + 8, zipEntry.method);
        PutU16(localHeader + 10, zipEntry.dosTime);
        PutU16(localHeader + 12, zipEntry.dosDate);
        PutU32(localHeader + 14, 0);
        PutU32(localHeader + 18, zip64Sizes ? 0xFFFFFFFFu : 0);
        PutU32(localHeader + 22, zip64Sizes ? 0xFFFFFFFFu : 0);
        PutU16(localHeader + 26, nameLength);
        PutU16(localHeader + 28, extraLength);

        if (!WriteBytes(output, localHeader, sizeof(localHeader), bytesWritten)
            || !WriteBytes(output, item.name.data(), item.name.size(), bytesWritten)) {
            error = "Could not write the ZIP file.";
            ok = false;
            break;
        }

        if (zip64Sizes) {
            uint8_t extra[20] = {};
            PutU16(extra, 0x0001);
            PutU16(extra + 2, 16);
            PutU64(extra + 4, 0);
            PutU64(extra + 12, 0);
            if (!WriteBytes(output, extra, sizeof(extra), bytesWritten)) {
                error = "Could not write the ZIP file.";
                ok = false;
                break;
            }
        }

        if (!item.isDirectory) {
            SetArchiveProgressName(state, item.name);
            std::ifstream input;
            {
                std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                input.open(item.realPath.c_str(), std::ios::binary);
            }
            if (!input.is_open()) {
                error = "Could not open " + BaseName(item.name) + ".";
                ok = false;
                break;
            }

            z_stream stream;
            std::memset(&stream, 0, sizeof(stream));
            if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8,
                             Z_DEFAULT_STRATEGY) != Z_OK) {
                error = "Compression could not start.";
                ok = false;
                break;
            }

            uLong checksum = crc32(0L, Z_NULL, 0);
            uint64_t uncompressedSize = 0;
            uint64_t compressedSize = 0;
            bool fileOk = true;

            while (true) {
                std::streamsize bytesRead = 0;
                bool readBad = false;
                {
                    std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                    input.read(reinterpret_cast<char*>(inputBuffer.data()),
                               static_cast<std::streamsize>(inputBuffer.size()));
                    bytesRead = input.gcount();
                    readBad = input.bad();
                }
                if (bytesRead <= 0) {
                    if (readBad) {
                        fileOk = false;
                    }
                    break;
                }

                checksum = crc32(checksum, inputBuffer.data(), static_cast<uInt>(bytesRead));
                uncompressedSize += static_cast<uint64_t>(bytesRead);
                stream.next_in = inputBuffer.data();
                stream.avail_in = static_cast<uInt>(bytesRead);

                while (stream.avail_in > 0) {
                    stream.next_out = outputBuffer.data();
                    stream.avail_out = static_cast<uInt>(outputBuffer.size());
                    int resultCode = deflate(&stream, Z_NO_FLUSH);
                    if (resultCode != Z_OK) {
                        fileOk = false;
                        break;
                    }
                    size_t produced = outputBuffer.size() - stream.avail_out;
                    if (produced > 0) {
                        if (!WriteBytes(output, outputBuffer.data(), produced, bytesWritten)) {
                            error = "Could not write the ZIP file.";
                            fileOk = false;
                            break;
                        }
                        compressedSize += produced;
                    }
                }
                if (!fileOk) {
                    break;
                }

                bytesDone += static_cast<uint64_t>(bytesRead);
                {
                    std::lock_guard<std::mutex> lock(state.lock);
                    state.bytesDone = bytesDone;
                }
            }

            if (fileOk) {
                int resultCode = Z_OK;
                while (resultCode != Z_STREAM_END) {
                    stream.next_out = outputBuffer.data();
                    stream.avail_out = static_cast<uInt>(outputBuffer.size());
                    resultCode = deflate(&stream, Z_FINISH);
                    if (resultCode != Z_OK && resultCode != Z_STREAM_END) {
                        fileOk = false;
                        break;
                    }
                    size_t produced = outputBuffer.size() - stream.avail_out;
                    if (produced > 0) {
                        if (!WriteBytes(output, outputBuffer.data(), produced, bytesWritten)) {
                            error = "Could not write the ZIP file.";
                            fileOk = false;
                            break;
                        }
                        compressedSize += produced;
                    }
                }
            }

            deflateEnd(&stream);

            if (!fileOk) {
                if (error.empty()) {
                    error = "Could not read " + BaseName(item.name) + ".";
                }
                ok = false;
                break;
            }

            zipEntry.crc = static_cast<uint32_t>(checksum);
            zipEntry.compressedSize = compressedSize;
            zipEntry.uncompressedSize = uncompressedSize;

            output.seekp(static_cast<std::streamoff>(zipEntry.localHeaderOffset + 14),
                         std::ios::beg);
            uint8_t patch[12];
            PutU32(patch, zipEntry.crc);
            PutU32(patch + 4, zip64Sizes ? 0xFFFFFFFFu : static_cast<uint32_t>(compressedSize));
            PutU32(patch + 8, zip64Sizes ? 0xFFFFFFFFu : static_cast<uint32_t>(uncompressedSize));
            output.write(reinterpret_cast<const char*>(patch), sizeof(patch));
            if (!output.good()) {
                error = "Could not write the ZIP file.";
                ok = false;
                break;
            }
            if (zip64Sizes) {
                output.seekp(static_cast<std::streamoff>(zipEntry.localHeaderOffset + 30
                                                         + nameLength + 8),
                             std::ios::beg);
                uint8_t sizes[16];
                PutU64(sizes, uncompressedSize);
                PutU64(sizes + 8, compressedSize);
                output.write(reinterpret_cast<const char*>(sizes), sizeof(sizes));
                if (!output.good()) {
                    error = "Could not write the ZIP file.";
                    ok = false;
                    break;
                }
            }
            output.seekp(0, std::ios::end);
            if (!output.good()) {
                error = "Could not write the ZIP file.";
                ok = false;
                break;
            }
        }

        entries.push_back(zipEntry);
    }

    if (ok) {
        ok = WriteZipCentralDirectory(output, entries, bytesWritten, error);
    }

    {
        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
        output.close();
    }
    if (ok && !output.good()) {
        error = "Could not write the ZIP file.";
        ok = false;
    }

    if (!ok) {
        {
            std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
            std::remove(destinationRealPath.c_str());
        }
        SetArchiveError(state, error.empty() ? "Could not write the ZIP file." : error);
        return false;
    }
    return true;
}

bool CompressZipArchiveParallel(const std::vector<ZipSourceItem>& items,
                                const std::string& destinationRealPath,
                                uint64_t totalBytes,
                                ParallelArchiveProgress& state) {
    std::vector<std::string> tempPaths(items.size());
    std::vector<CompressedFileData> compressed(items.size());
    std::vector<std::function<void()>> tasks;

    for (size_t i = 0; i < items.size(); i++) {
        if (items[i].isDirectory) {
            continue;
        }
        std::string candidate = destinationRealPath + ".part" + std::to_string(i);
        int suffix = 0;
        while (true) {
            bool exists = false;
            {
                std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                struct stat existing{};
                exists = stat(candidate.c_str(), &existing) == 0;
            }
            if (!exists) {
                break;
            }
            suffix++;
            candidate = destinationRealPath + ".part" + std::to_string(i) + "_" + std::to_string(suffix);
        }
        tempPaths[i] = candidate;
        tasks.emplace_back([&items, &compressed, &tempPaths, i, &state]() {
            if (state.abort.load()) {
                return;
            }
            SetArchiveProgressName(state, items[i].name);
            std::string taskError;
            if (!CompressFileToTemp(items[i], tempPaths[i], state, compressed[i], taskError)) {
                SetArchiveError(state, taskError);
            }
        });
    }

    FileWorkPool::RunParallel(std::move(tasks));

    auto removeTemps = [&tempPaths]() {
        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
        for (const auto& path : tempPaths) {
            if (!path.empty()) {
                std::remove(path.c_str());
            }
        }
    };

    if (state.failed.load()) {
        removeTemps();
        return false;
    }

    std::ofstream output;
    {
        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
        output.open(destinationRealPath.c_str(), std::ios::binary | std::ios::trunc);
    }
    if (!output.is_open()) {
        removeTemps();
        SetArchiveError(state, "The ZIP file could not be created.");
        return false;
    }

    WHBLogPrintf("Archive: compressing %zu items (%llu bytes) into %s", items.size(),
                 static_cast<unsigned long long>(totalBytes), destinationRealPath.c_str());

    uint64_t bytesWritten = 0;
    std::vector<ZipWriteEntry> entries;
    entries.reserve(items.size());
    std::string error;
    bool ok = true;

    for (size_t i = 0; i < items.size(); i++) {
        const auto& item = items[i];
        if (!ok) {
            break;
        }
        if (item.name.size() > 0xFFFFu) {
            error = "An item name is too long for a ZIP archive.";
            ok = false;
            break;
        }

        ZipWriteEntry zipEntry;
        zipEntry.name = item.name;
        zipEntry.flags = 0x0800;
        zipEntry.method = item.isDirectory ? 0 : 8;
        zipEntry.isDirectory = item.isDirectory;
        zipEntry.localHeaderOffset = bytesWritten;
        EncodeDosDateTime(item.modifiedTime, zipEntry.dosTime, zipEntry.dosDate);
        if (!item.isDirectory) {
            zipEntry.crc = compressed[i].crc;
            zipEntry.compressedSize = compressed[i].compressedSize;
            zipEntry.uncompressedSize = compressed[i].uncompressedSize;
        }

        const bool zip64Sizes = !item.isDirectory && item.size >= 0xFF000000ull;
        zipEntry.zip64Sizes = zip64Sizes;

        const uint16_t nameLength = static_cast<uint16_t>(item.name.size());
        const uint16_t extraLength = zip64Sizes ? 20 : 0;
        const uint16_t versionNeeded = zip64Sizes ? 45 : 20;

        uint8_t localHeader[30] = {};
        PutU32(localHeader, 0x04034b50u);
        PutU16(localHeader + 4, versionNeeded);
        PutU16(localHeader + 6, zipEntry.flags);
        PutU16(localHeader + 8, zipEntry.method);
        PutU16(localHeader + 10, zipEntry.dosTime);
        PutU16(localHeader + 12, zipEntry.dosDate);
        PutU32(localHeader + 14, zipEntry.crc);
        PutU32(localHeader + 18, zip64Sizes ? 0xFFFFFFFFu : static_cast<uint32_t>(zipEntry.compressedSize));
        PutU32(localHeader + 22, zip64Sizes ? 0xFFFFFFFFu : static_cast<uint32_t>(zipEntry.uncompressedSize));
        PutU16(localHeader + 26, nameLength);
        PutU16(localHeader + 28, extraLength);

        if (!WriteBytes(output, localHeader, sizeof(localHeader), bytesWritten)
            || !WriteBytes(output, item.name.data(), item.name.size(), bytesWritten)) {
            error = "Could not write the ZIP file.";
            ok = false;
            break;
        }

        if (zip64Sizes) {
            uint8_t extra[20] = {};
            PutU16(extra, 0x0001);
            PutU16(extra + 2, 16);
            PutU64(extra + 4, zipEntry.uncompressedSize);
            PutU64(extra + 12, zipEntry.compressedSize);
            if (!WriteBytes(output, extra, sizeof(extra), bytesWritten)) {
                error = "Could not write the ZIP file.";
                ok = false;
                break;
            }
        }

        if (!item.isDirectory) {
            std::ifstream input;
            {
                std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                input.open(tempPaths[i].c_str(), std::ios::binary);
            }
            if (!input.is_open()) {
                error = "Could not write the ZIP file.";
                ok = false;
                break;
            }
            std::vector<uint8_t> copyBuffer(IO_BUFFER_SIZE);
            while (true) {
                std::streamsize bytesRead = 0;
                bool readBad = false;
                {
                    std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                    input.read(reinterpret_cast<char*>(copyBuffer.data()),
                               static_cast<std::streamsize>(copyBuffer.size()));
                    bytesRead = input.gcount();
                    readBad = input.bad();
                }
                if (bytesRead <= 0) {
                    if (readBad) {
                        error = "Could not write the ZIP file.";
                        ok = false;
                    }
                    break;
                }
                if (!WriteBytes(output, copyBuffer.data(), static_cast<size_t>(bytesRead), bytesWritten)) {
                    error = "Could not write the ZIP file.";
                    ok = false;
                    break;
                }
            }
            {
                std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                input.close();
                std::remove(tempPaths[i].c_str());
            }
            tempPaths[i].clear();
            if (!ok) {
                break;
            }
        }

        entries.push_back(zipEntry);
    }

    if (ok) {
        ok = WriteZipCentralDirectory(output, entries, bytesWritten, error);
    }

    {
        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
        output.close();
    }
    if (ok && !output.good()) {
        error = "Could not write the ZIP file.";
        ok = false;
    }

    removeTemps();

    if (!ok) {
        {
            std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
            std::remove(destinationRealPath.c_str());
        }
        SetArchiveError(state, error.empty() ? "Could not write the ZIP file." : error);
        return false;
    }
    return true;
}

bool CompressZipArchive(const std::string& sourcePath, const std::string& destinationRealPath,
                        const ArchiveExtractor::ProgressCallback& progress, std::string& error) {
    std::string displayPath = sourcePath;
    while (displayPath.size() > 1 && displayPath.back() == '/') {
        displayPath.pop_back();
    }
    std::string sourceName = BaseName(displayPath);
    if (sourceName.empty() || sourceName == "." || sourceName == "..") {
        error = "This item name cannot be used in a ZIP archive.";
        return false;
    }

    std::string realSource = PathConverter::ToRealPath(sourcePath);
    while (realSource.size() > 1 && realSource.back() == '/') {
        realSource.pop_back();
    }

    struct stat sourceStat;
    if (stat(realSource.c_str(), &sourceStat) != 0) {
        error = "The item could not be found.";
        return false;
    }

    std::vector<ZipSourceItem> items;
    if (S_ISDIR(sourceStat.st_mode)) {
        ZipSourceItem root;
        root.realPath = realSource;
        root.name = sourceName + "/";
        root.isDirectory = true;
        root.modifiedTime = sourceStat.st_mtime;
        items.push_back(root);
        if (!CollectZipItems(realSource, root.name, items, error)) {
            return false;
        }
    } else {
        ZipSourceItem root;
        root.realPath = realSource;
        root.name = sourceName;
        root.isDirectory = false;
        root.size = sourceStat.st_size > 0 ? static_cast<uint64_t>(sourceStat.st_size) : 0;
        root.modifiedTime = sourceStat.st_mtime;
        items.push_back(root);
    }

    uint64_t totalBytes = 0;
    size_t fileCount = 0;
    for (const auto& item : items) {
        if (!item.isDirectory) {
            totalBytes += item.size;
            fileCount++;
        }
    }

    auto state = std::make_shared<ParallelArchiveProgress>();
    {
        std::lock_guard<std::mutex> lock(state->lock);
        state->bytesTotal = totalBytes;
    }

    auto job = FileWorkPool::Submit([items, destinationRealPath, totalBytes, fileCount, state]() {
        if (fileCount > 1) {
            CompressZipArchiveParallel(items, destinationRealPath, totalBytes, *state);
        } else {
            CompressZipArchiveSequential(items, destinationRealPath, totalBytes, *state);
        }
    });

    WaitForArchiveJob(job, state, progress);
    if (state->failed.load()) {
        std::lock_guard<std::mutex> lock(state->lock);
        error = state->error;
        return false;
    }
    return true;
}

}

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
        auto state = std::make_shared<ParallelArchiveProgress>();
        auto job = FileWorkPool::Submit([archiveRealPath, destinationRealPath, state]() {
            auto report = [state](const std::string& currentFile, uint64_t bytesDone, uint64_t bytesTotal) {
                std::lock_guard<std::mutex> lock(state->lock);
                state->name = currentFile;
                state->bytesDone = bytesDone;
                state->bytesTotal = bytesTotal;
            };
            std::string jobError;
            if (!ExtractRarArchive(archiveRealPath, destinationRealPath, report, jobError)) {
                SetArchiveError(*state, jobError.empty() ? "The archive could not be extracted." : jobError);
            }
        });
        WaitForArchiveJob(job, state, throttledProgress);
        if (state->failed.load()) {
            std::lock_guard<std::mutex> lock(state->lock);
            error = state->error;
            return false;
        }
        return true;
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
        auto state = std::make_shared<ParallelArchiveProgress>();
        auto job = FileWorkPool::Submit([archiveRealPath, selection, destinationRealPath, state]() {
            auto report = [state](const std::string& currentFile, uint64_t bytesDone, uint64_t bytesTotal) {
                std::lock_guard<std::mutex> lock(state->lock);
                state->name = currentFile;
                state->bytesDone = bytesDone;
                state->bytesTotal = bytesTotal;
            };
            std::string jobError;
            if (!ExtractRarEntry(archiveRealPath, selection, destinationRealPath, report, jobError)) {
                SetArchiveError(*state, jobError.empty() ? "The archive could not be extracted." : jobError);
            }
        });
        WaitForArchiveJob(job, state, throttledProgress);
        if (state->failed.load()) {
            std::lock_guard<std::mutex> lock(state->lock);
            error = state->error;
            return false;
        }
        return true;
    }
    return ExtractZipSelection(archiveRealPath, selection, destinationRealPath,
                               throttledProgress, error);
}

bool Compress(const std::string& sourcePath,
              const std::string& destinationZipPath,
              const ProgressCallback& progress,
              std::string& error) {
    error.clear();

    std::string destinationRealPath = PathConverter::ToRealPath(destinationZipPath);
    uint64_t lastReportedBytes = 0;
    ProgressCallback throttledProgress = ThrottleProgress(progress, lastReportedBytes);
    return CompressZipArchive(sourcePath, destinationRealPath, throttledProgress, error);
}

}

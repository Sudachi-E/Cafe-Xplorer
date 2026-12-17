#include "WuhbReader.hpp"

#include <zlib.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace wup {

namespace {

struct WuhbHeader {
    uint64_t dirHashOfs;
    uint64_t dirHashSize;
    uint64_t dirOfs;
    uint64_t dirSize;
    uint64_t fileHashOfs;
    uint64_t fileHashSize;
    uint64_t fileOfs;
    uint64_t fileSize;
    uint64_t partOfs;
    uint64_t totalSize;
};

struct WuhbDirEntry {
    uint32_t parent = 0;
    uint32_t listNext = 0;
    uint32_t dirListHead = 0;
    uint32_t fileListHead = 0;
    uint32_t hash = 0;
    std::string name;
};

struct WuhbFileEntry {
    uint32_t parent = 0;
    uint32_t listNext = 0;
    uint64_t offset = 0;
    uint64_t size = 0;
    uint32_t hash = 0;
    std::string name;
};

uint32_t ReadBE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint64_t ReadBE64(const uint8_t* p) {
    return (static_cast<uint64_t>(ReadBE32(p)) << 32) | ReadBE32(p + 4);
}

bool ReadAt(FILE* file, uint64_t offset, void* buffer, size_t size) {
    if (fseeko(file, static_cast<off_t>(offset), SEEK_SET) != 0) {
        return false;
    }
    return std::fread(buffer, 1, size, file) == size;
}

bool ReadDirEntry(FILE* file, const WuhbHeader& header, uint32_t offset, WuhbDirEntry& out) {
    if (static_cast<uint64_t>(offset) + 24 > header.dirSize) {
        return false;
    }
    uint8_t raw[24];
    if (!ReadAt(file, header.dirOfs + offset, raw, sizeof(raw))) {
        return false;
    }
    out.parent = ReadBE32(raw + 0);
    out.listNext = ReadBE32(raw + 4);
    out.dirListHead = ReadBE32(raw + 8);
    out.fileListHead = ReadBE32(raw + 12);
    out.hash = ReadBE32(raw + 16);
    const uint32_t nameSize = ReadBE32(raw + 20);
    if (nameSize > 1024 || static_cast<uint64_t>(offset) + 24 + nameSize > header.dirSize) {
        return false;
    }
    out.name.resize(nameSize);
    if (nameSize > 0 && !ReadAt(file, header.dirOfs + offset + 24, out.name.data(), nameSize)) {
        return false;
    }
    return true;
}

bool ReadFileEntry(FILE* file, const WuhbHeader& header, uint32_t offset, WuhbFileEntry& out) {
    if (static_cast<uint64_t>(offset) + 32 > header.fileSize) {
        return false;
    }
    uint8_t raw[32];
    if (!ReadAt(file, header.fileOfs + offset, raw, sizeof(raw))) {
        return false;
    }
    out.parent = ReadBE32(raw + 0);
    out.listNext = ReadBE32(raw + 4);
    out.offset = ReadBE64(raw + 8);
    out.size = ReadBE64(raw + 16);
    out.hash = ReadBE32(raw + 24);
    const uint32_t nameSize = ReadBE32(raw + 28);
    if (nameSize > 1024 || static_cast<uint64_t>(offset) + 32 + nameSize > header.fileSize) {
        return false;
    }
    out.name.resize(nameSize);
    if (nameSize > 0 && !ReadAt(file, header.fileOfs + offset + 32, out.name.data(), nameSize)) {
        return false;
    }
    return true;
}

bool FindFile(FILE* file, const WuhbHeader& header, const std::string& path, WuhbFileEntry& out) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (start < path.size()) {
        const size_t slash = path.find('/', start);
        if (slash == std::string::npos) {
            parts.push_back(path.substr(start));
            break;
        }
        if (slash > start) {
            parts.push_back(path.substr(start, slash - start));
        }
        start = slash + 1;
    }
    if (parts.empty()) {
        return false;
    }

    uint32_t dirOffset = 0;
    for (size_t i = 0; i + 1 < parts.size(); i++) {
        WuhbDirEntry dir;
        if (!ReadDirEntry(file, header, dirOffset, dir)) {
            return false;
        }
        uint32_t child = dir.dirListHead;
        bool found = false;
        for (int guard = 0; child != 0xFFFFFFFFu && guard < 10000; guard++) {
            WuhbDirEntry entry;
            if (!ReadDirEntry(file, header, child, entry)) {
                return false;
            }
            if (entry.name == parts[i]) {
                dirOffset = child;
                found = true;
                break;
            }
            child = entry.listNext;
        }
        if (!found) {
            return false;
        }
    }

    WuhbDirEntry dir;
    if (!ReadDirEntry(file, header, dirOffset, dir)) {
        return false;
    }
    uint32_t fileOffset = dir.fileListHead;
    for (int guard = 0; fileOffset != 0xFFFFFFFFu && guard < 10000; guard++) {
        WuhbFileEntry entry;
        if (!ReadFileEntry(file, header, fileOffset, entry)) {
            return false;
        }
        if (entry.name == parts.back()) {
            out = entry;
            return true;
        }
        fileOffset = entry.listNext;
    }
    return false;
}

bool ReadFileData(FILE* file, const WuhbHeader& header, const WuhbFileEntry& entry,
                  size_t maxSize, std::vector<uint8_t>& out) {
    if (entry.size > maxSize) {
        return false;
    }
    const uint64_t start = header.partOfs + entry.offset;
    if (start > header.totalSize || entry.size > header.totalSize - start) {
        return false;
    }
    out.resize(static_cast<size_t>(entry.size));
    if (entry.size > 0 && !ReadAt(file, start, out.data(), out.size())) {
        return false;
    }
    return true;
}

std::string Trim(const std::string& text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '\t' ||
                           text[begin] == '\r' || text[begin] == '\n')) {
        begin++;
    }
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' ||
                           text[end - 1] == '\r' || text[end - 1] == '\n')) {
        end--;
    }
    return text.substr(begin, end - begin);
}

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

void ParseMetaIni(const std::string& text, WuhbInfo& out) {
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = Trim(text.substr(start, end - start));
        start = end + 1;
        if (line.empty() || line[0] == '[' || line[0] == ';' || line[0] == '#') {
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = Lower(Trim(line.substr(0, eq)));
        const std::string value = Trim(line.substr(eq + 1));
        if (key == "longname") {
            out.longName = value;
        } else if (key == "shortname") {
            out.shortName = value;
        } else if (key == "author") {
            out.author = value;
        }
    }
}

bool InflateGzip(const std::vector<uint8_t>& input, std::vector<uint8_t>& output, size_t maxSize) {
    z_stream stream{};
    if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK) {
        return false;
    }
    stream.next_in = const_cast<Bytef*>(input.data());
    stream.avail_in = static_cast<uInt>(input.size());

    uint8_t chunk[16384];
    int result = Z_OK;
    do {
        stream.next_out = chunk;
        stream.avail_out = sizeof(chunk);
        result = inflate(&stream, Z_NO_FLUSH);
        if (result != Z_OK && result != Z_STREAM_END) {
            inflateEnd(&stream);
            return false;
        }
        const size_t have = sizeof(chunk) - stream.avail_out;
        output.insert(output.end(), chunk, chunk + have);
        if (output.size() > maxSize) {
            inflateEnd(&stream);
            return false;
        }
    } while (result != Z_STREAM_END);

    inflateEnd(&stream);
    return true;
}

bool IsValidTga(const std::vector<uint8_t>& tga, uint16_t expectedWidth, uint16_t expectedHeight) {
    if (tga.size() < 18) {
        return false;
    }
    const uint8_t imageType = tga[2];
    if (imageType != 2 && imageType != 10) {
        return false;
    }
    const uint16_t width = static_cast<uint16_t>(tga[12] | (tga[13] << 8));
    const uint16_t height = static_cast<uint16_t>(tga[14] | (tga[15] << 8));
    const uint8_t bpp = tga[16];
    if (width != expectedWidth || height != expectedHeight || (bpp != 24 && bpp != 32)) {
        return false;
    }
    if (imageType == 2) {
        const size_t offset = 18u + tga[0];
        const size_t pixels = static_cast<size_t>(width) * height * (bpp / 8);
        if (tga.size() < offset + pixels) {
            return false;
        }
    }
    return true;
}

bool IsValidH264(const std::vector<uint8_t>& data) {
    if (data.size() < 16) {
        return false;
    }
    const size_t limit = std::min<size_t>(data.size() - 3, 64);
    for (size_t i = 0; i < limit; i++) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            return true;
        }
    }
    return false;
}

bool ReadMetaFile(FILE* file, const WuhbHeader& header, const char* path,
                  size_t maxSize, std::vector<uint8_t>& out) {
    WuhbFileEntry entry;
    if (!FindFile(file, header, path, entry)) {
        return false;
    }
    std::vector<uint8_t> data;
    if (!ReadFileData(file, header, entry, maxSize, data)) {
        return false;
    }
    if (data.size() >= 2 && data[0] == 0x1F && data[1] == 0x8B) {
        std::vector<uint8_t> inflated;
        if (!InflateGzip(data, inflated, maxSize)) {
            return false;
        }
        out = std::move(inflated);
    } else {
        out = std::move(data);
    }
    return true;
}

bool ReadImage(FILE* file, const WuhbHeader& header, const char* gzPath, const char* plainPath,
               uint16_t width, uint16_t height, std::vector<uint8_t>& out) {
    std::vector<uint8_t> data;
    const size_t maxSize = 8 * 1024 * 1024;
    if (ReadMetaFile(file, header, gzPath, maxSize, data) ||
        ReadMetaFile(file, header, plainPath, maxSize, data)) {
        if (IsValidTga(data, width, height)) {
            out = std::move(data);
            return true;
        }
    }
    return false;
}

}

bool ReadWuhbInfo(const std::string& realPath, WuhbInfo& out, std::string& error,
                  bool includeBootAssets) {
    FILE* file = std::fopen(realPath.c_str(), "rb");
    if (!file) {
        error = "Could not open the WUHB file.";
        return false;
    }

    if (fseeko(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        error = "Could not read the WUHB file.";
        return false;
    }
    const off_t fileLength = ftello(file);
    if (fileLength < 0x50) {
        std::fclose(file);
        error = "This file is not a valid WUHB file.";
        return false;
    }

    uint8_t raw[0x50];
    if (!ReadAt(file, 0, raw, sizeof(raw)) || std::memcmp(raw, "WUHB", 4) != 0) {
        std::fclose(file);
        error = "This file is not a valid WUHB file.";
        return false;
    }

    WuhbHeader header{};
    header.dirHashOfs = ReadBE64(raw + 0x08);
    header.dirHashSize = ReadBE64(raw + 0x10);
    header.dirOfs = ReadBE64(raw + 0x18);
    header.dirSize = ReadBE64(raw + 0x20);
    header.fileHashOfs = ReadBE64(raw + 0x28);
    header.fileHashSize = ReadBE64(raw + 0x30);
    header.fileOfs = ReadBE64(raw + 0x38);
    header.fileSize = ReadBE64(raw + 0x40);
    header.partOfs = ReadBE64(raw + 0x48);
    header.totalSize = static_cast<uint64_t>(fileLength);

    if (header.dirOfs > header.totalSize || header.dirSize > header.totalSize - header.dirOfs ||
        header.fileOfs > header.totalSize || header.fileSize > header.totalSize - header.fileOfs ||
        header.partOfs > header.totalSize) {
        std::fclose(file);
        error = "This WUHB file is damaged.";
        return false;
    }

    WuhbFileEntry entry;
    std::vector<uint8_t> entryData;
    if (FindFile(file, header, "meta/meta.ini", entry)) {
        std::vector<uint8_t> data;
        if (ReadFileData(file, header, entry, 64 * 1024, data)) {
            ParseMetaIni(std::string(data.begin(), data.end()), out);
        }
    }

    ReadImage(file, header, "meta/iconTex.tga.gz", "meta/iconTex.tga", 128, 128, out.iconTga);
    if (!includeBootAssets) {
        std::fclose(file);
        return true;
    }
    ReadImage(file, header, "meta/bootLogoTex.tga.gz", "meta/bootLogoTex.tga",
              170, 42, out.bootLogoTex);
    ReadImage(file, header, "meta/bootTvTex.tga.gz", "meta/bootTvTex.tga",
              1280, 720, out.bootTvTex);
    ReadImage(file, header, "meta/bootDrcTex.tga.gz", "meta/bootDrcTex.tga",
              854, 480, out.bootDrcTex);

    if (ReadMetaFile(file, header, "meta/bootMovie.h264", 16 * 1024 * 1024, entryData) ||
        ReadMetaFile(file, header, "meta/bootMovie.h264.gz", 16 * 1024 * 1024, entryData)) {
        if (IsValidH264(entryData)) {
            out.bootMovie = std::move(entryData);
        }
    }

    std::fclose(file);
    return true;
}

}

#include "StorePackages.hpp"

#include <cstdio>
#include <cstdlib>

namespace {

using store::Package;

constexpr int kMaxDepth = 64;

struct Reader {
    const std::string &text;
    size_t             pos   = 0;
    std::string       &error;
    bool               ok    = true;

    explicit Reader(const std::string &source, std::string &errorText)
        : text(source), error(errorText) {}

    void SkipSpace() {
        while (pos < text.size()) {
            const char c = text[pos];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                pos++;
                continue;
            }
            break;
        }
    }

    bool Fail(const char *why) {
        if (ok) {
            error = why;
        }
        ok = false;
        return false;
    }

    bool Peek(char &out) {
        SkipSpace();
        if (pos >= text.size()) {
            return Fail("The app list ended too early.");
        }
        out = text[pos];
        return true;
    }

    bool Expect(char wanted) {
        char c = 0;
        if (!Peek(c)) {
            return false;
        }
        if (c != wanted) {
            return Fail("The app list is not in the expected shape.");
        }
        pos++;
        return true;
    }

    void AppendCodePoint(unsigned int codePoint, std::string &out) {
        if (codePoint < 0x80) {
            out.push_back(static_cast<char>(codePoint));
        } else if (codePoint < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
            out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
        } else if (codePoint < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
            out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
            out.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
        }
    }

    bool ReadHex4(unsigned int &value) {
        if (pos + 4 > text.size()) {
            return Fail("The app list is damaged.");
        }
        value = 0;
        for (int i = 0; i < 4; i++) {
            const char c = text[pos++];
            value <<= 4;
            if (c >= '0' && c <= '9') {
                value |= static_cast<unsigned int>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                value |= static_cast<unsigned int>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                value |= static_cast<unsigned int>(c - 'A' + 10);
            } else {
                return Fail("The app list is damaged.");
            }
        }
        return true;
    }

    bool ReadString(std::string &out) {
        out.clear();
        if (!Expect('"')) {
            return false;
        }
        while (pos < text.size()) {
            const unsigned char c = static_cast<unsigned char>(text[pos++]);
            if (c == '"') {
                return true;
            }
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos >= text.size()) {
                return Fail("The app list is damaged.");
            }
            const char escaped = text[pos++];
            switch (escaped) {
                case '"':  out.push_back('"');  break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/');  break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                case 'u': {
                    unsigned int codePoint = 0;
                    if (!ReadHex4(codePoint)) {
                        return false;
                    }
                    // A UTF-16 surrogate pair carries one character above 0xFFFF.
                    if (codePoint >= 0xD800 && codePoint <= 0xDBFF && pos + 6 <= text.size()
                        && text[pos] == '\\' && text[pos + 1] == 'u') {
                        pos += 2;
                        unsigned int low = 0;
                        if (!ReadHex4(low)) {
                            return false;
                        }
                        if (low >= 0xDC00 && low <= 0xDFFF) {
                            codePoint = 0x10000
                                      + ((codePoint - 0xD800) << 10)
                                      + (low - 0xDC00);
                        }
                    }
                    if (codePoint == 0) {
                        codePoint = ' ';
                    }
                    AppendCodePoint(codePoint, out);
                    break;
                }
                default:
                    out.push_back(escaped);
                    break;
            }
        }
        return Fail("The app list is damaged.");
    }

    bool ReadNumber(long long &out) {
        SkipSpace();
        const size_t start = pos;
        while (pos < text.size()) {
            const char c = text[pos];
            if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.'
                || c == 'e' || c == 'E') {
                pos++;
                continue;
            }
            break;
        }
        if (pos == start) {
            return Fail("The app list is damaged.");
        }
        out = std::strtoll(text.substr(start, pos - start).c_str(), nullptr, 10);
        return true;
    }

    bool SkipValue(int depth) {
        if (depth > kMaxDepth) {
            return Fail("The app list is nested too deeply.");
        }

        char c = 0;
        if (!Peek(c)) {
            return false;
        }

        if (c == '"') {
            std::string ignored;
            return ReadString(ignored);
        }

        if (c == '{' || c == '[') {
            const char close = (c == '{') ? '}' : ']';
            pos++;
            SkipSpace();
            if (pos < text.size() && text[pos] == close) {
                pos++;
                return true;
            }
            for (;;) {
                if (c == '{') {
                    std::string key;
                    if (!ReadString(key) || !Expect(':')) {
                        return false;
                    }
                }
                if (!SkipValue(depth + 1)) {
                    return false;
                }
                char next = 0;
                if (!Peek(next)) {
                    return false;
                }
                if (next == ',') {
                    pos++;
                    continue;
                }
                if (next == close) {
                    pos++;
                    return true;
                }
                return Fail("The app list is not in the expected shape.");
            }
        }

        if (c == 't' || c == 'f' || c == 'n') {
            while (pos < text.size()) {
                const char letter = text[pos];
                if ((letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z')) {
                    pos++;
                    continue;
                }
                break;
            }
            return true;
        }

        long long ignored = 0;
        return ReadNumber(ignored);
    }

    bool ReadPackage(Package &package) {
        if (!Expect('{')) {
            return false;
        }

        char next = 0;
        if (!Peek(next)) {
            return false;
        }
        if (next == '}') {
            pos++;
            return true;
        }

        for (;;) {
            std::string key;
            if (!ReadString(key) || !Expect(':')) {
                return false;
            }

            if (key == "filesize") {
                long long kib = 0;
                if (!ReadNumber(kib)) {
                    return false;
                }
                package.downloadBytes = kib * 1024;
            } else if (key == "extracted") {
                long long kib = 0;
                if (!ReadNumber(kib)) {
                    return false;
                }
                package.extractedBytes = kib * 1024;
            } else if (key == "app_dls") {
                long long count = 0;
                if (!ReadNumber(count)) {
                    return false;
                }
                package.downloads = count;
            } else if (key == "screens") {
                long long count = 0;
                if (!ReadNumber(count)) {
                    return false;
                }
                if (count < 0) {
                    count = 0;
                }
                if (count > 99) {
                    count = 99;
                }
                package.screens = static_cast<int>(count);
            } else if (key == "name" || key == "title" || key == "author"
                       || key == "category" || key == "version" || key == "description"
                       || key == "details" || key == "changelog" || key == "updated"
                       || key == "binary") {
                std::string value;
                if (!ReadString(value)) {
                    return false;
                }
                if (key == "name")             package.name = value;
                else if (key == "title")       package.title = value;
                else if (key == "author")      package.author = value;
                else if (key == "category")    package.category = value;
                else if (key == "version")     package.version = value;
                else if (key == "description") package.description = value;
                else if (key == "details")     package.details = value;
                else if (key == "changelog")   package.changelog = value;
                else if (key == "updated")     package.updated = value;
                else                           package.binary = value;
            } else if (!SkipValue(0)) {
                return false;
            }

            if (!Peek(next)) {
                return false;
            }
            if (next == ',') {
                pos++;
                continue;
            }
            if (next == '}') {
                pos++;
                return true;
            }
            return Fail("The app list is not in the expected shape.");
        }
    }

    bool ReadPackages(std::vector<Package> &packages) {
        if (!Expect('[')) {
            return false;
        }

        char next = 0;
        if (!Peek(next)) {
            return false;
        }
        if (next == ']') {
            pos++;
            return true;
        }

        for (;;) {
            Package package;
            if (!ReadPackage(package)) {
                return false;
            }
            if (!package.name.empty()) {
                if (package.title.empty()) {
                    package.title = package.name;
                }
                packages.push_back(package);
            }

            if (!Peek(next)) {
                return false;
            }
            if (next == ',') {
                pos++;
                continue;
            }
            if (next == ']') {
                pos++;
                return true;
            }
            return Fail("The app list is not in the expected shape.");
        }
    }
};

}

namespace store {

bool ParseRepo(const std::string &json, std::vector<Package> &packages, std::string &error) {
    error.clear();
    packages.clear();

    if (json.empty()) {
        error = "The app list is empty.";
        return false;
    }

    Reader reader(json, error);
    if (!reader.Expect('{')) {
        return false;
    }

    bool sawPackages = false;
    char next = 0;
    for (;;) {
        if (!reader.Peek(next)) {
            return false;
        }
        if (next == '}') {
            reader.pos++;
            break;
        }

        std::string key;
        if (!reader.ReadString(key) || !reader.Expect(':')) {
            return false;
        }

        if (key == "packages") {
            sawPackages = true;
            if (!reader.ReadPackages(packages)) {
                return false;
            }
        } else if (!reader.SkipValue(0)) {
            return false;
        }

        if (!reader.Peek(next)) {
            return false;
        }
        if (next == ',') {
            reader.pos++;
            continue;
        }
        if (next == '}') {
            reader.pos++;
            break;
        }
        return reader.Fail("The app list is not in the expected shape.");
    }

    if (!sawPackages) {
        error = "The app list has no packages in it.";
        return false;
    }
    if (packages.empty()) {
        error = "The app list has no packages in it.";
        return false;
    }

    for (Package &package : packages) {
        unsigned day = 0, month = 0, year = 0;
        if (std::sscanf(package.updated.c_str(), "%u/%u/%u", &day, &month, &year) == 3) {
            package.updatedNum = static_cast<long long>(day) +
                                 static_cast<long long>(month) * 100 +
                                 static_cast<long long>(year) * 10000;
        }
    }

    return true;
}

std::string ZipUrl(const Package &package) {
    return std::string(kZipUrlBase) + package.name + kZipUrlEnd;
}

std::string IconUrl(const Package &package) {
    return std::string(kIconUrlBase) + package.name + kIconUrlEnd;
}

std::string BannerUrl(const Package &package) {
    return std::string(kIconUrlBase) + package.name + kBannerUrlEnd;
}

std::string ScreenUrl(const Package &package, int number) {
    if (number < 1) {
        number = 1;
    }
    char end[24] = {0};
    std::snprintf(end, sizeof(end), "/screen%d.png", number);
    return std::string(kIconUrlBase) + package.name + end;
}

}

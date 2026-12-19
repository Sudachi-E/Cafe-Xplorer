#include "FtpClient.hpp"

#include <curl/curl.h>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <cctype>
#include <ctime>
#include <mutex>
#include <sstream>

#include "../DateTimeUtils.hpp"

namespace {

std::once_flag sCurlInit;

std::string LowerCopy(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string TrimSpaces(const std::string& text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r')) {
        begin++;
    }
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r')) {
        end--;
    }
    return text.substr(begin, end - begin);
}

bool ParseUnsigned(const std::string& text, uint64_t& value) {
    if (text.empty()) {
        return false;
    }
    uint64_t result = 0;
    for (char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
        result = result * 10 + static_cast<uint64_t>(c - '0');
    }
    value = result;
    return true;
}

std::string FormatFtpTimestamp(const std::string& modify) {
    if (modify.size() < 12) {
        return std::string();
    }
    for (char c : modify.substr(0, 14)) {
        if (c < '0' || c > '9') {
            return std::string();
        }
    }
    auto number = [&modify](size_t offset, size_t length) -> int {
        int value = 0;
        for (size_t i = 0; i < length && offset + i < modify.size(); i++) {
            value = value * 10 + (modify[offset + i] - '0');
        }
        return value;
    };
    struct tm stamp{};
    stamp.tm_year = number(0, 4) - 1900;
    stamp.tm_mon  = number(4, 2) - 1;
    stamp.tm_mday = number(6, 2);
    stamp.tm_hour = number(8, 2);
    stamp.tm_min  = number(10, 2);
    stamp.tm_sec  = modify.size() >= 14 ? number(12, 2) : 0;
    if (stamp.tm_mon < 0 || stamp.tm_mon > 11 || stamp.tm_mday < 1 || stamp.tm_mday > 31) {
        return std::string();
    }
    return FormatCalendarTime(stamp, false);
}

void ParseMlsdLine(const std::string& rawLine, std::vector<FtpEntry>& entries) {
    const std::string line = TrimSpaces(rawLine);
    if (line.empty()) {
        return;
    }
    const size_t space = line.find(' ');
    if (space == std::string::npos) {
        return;
    }
    const std::string facts = line.substr(0, space);
    const std::string name = line.substr(space + 1);
    if (name.empty() || name == "." || name == "..") {
        return;
    }

    FtpEntry entry;
    entry.name = name;
    bool isDirectory = false;
    bool skip = false;
    size_t start = 0;
    while (start < facts.size()) {
        size_t end = facts.find(';', start);
        const std::string fact = facts.substr(start, end == std::string::npos ? std::string::npos : end - start);
        const size_t equals = fact.find('=');
        if (equals != std::string::npos) {
            const std::string key = LowerCopy(fact.substr(0, equals));
            const std::string value = fact.substr(equals + 1);
            if (key == "type") {
                const std::string type = LowerCopy(value);
                if (type == "dir") {
                    isDirectory = true;
                } else if (type == "cdir" || type == "pdir") {
                    skip = true;
                }
            } else if (key == "size") {
                ParseUnsigned(value, entry.size);
            } else if (key == "modify") {
                entry.dateText = FormatFtpTimestamp(value);
            }
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    if (skip) {
        return;
    }
    entry.isDirectory = isDirectory;
    if (entry.isDirectory) {
        entry.size = 0;
    }
    entries.push_back(std::move(entry));
}

void ParseListLine(const std::string& rawLine, std::vector<FtpEntry>& entries) {
    const std::string line = TrimSpaces(rawLine);
    if (line.empty()) {
        return;
    }
    if (line[0] == 'd' || line[0] == '-' || line[0] == 'l') {
        std::istringstream stream(line);
        std::string perms, links, owner, group, sizeText, month, day, timeOrYear;
        if (!(stream >> perms >> links >> owner >> group >> sizeText >> month >> day >> timeOrYear)) {
            return;
        }
        std::string name;
        std::getline(stream, name);
        name = TrimSpaces(name);
        const size_t arrow = name.find(" -> ");
        if (!name.empty() && name[0] != '.' && arrow != std::string::npos) {
            name = name.substr(0, arrow);
        }
        if (name.empty() || name == "." || name == "..") {
            return;
        }
        FtpEntry entry;
        entry.name = name;
        entry.isDirectory = (perms[0] == 'd');
        if (!entry.isDirectory) {
            ParseUnsigned(sizeText, entry.size);
        }
        entry.dateText = month + " " + day;
        entries.push_back(std::move(entry));
        return;
    }

    if (line.size() > 24 && line.find('-') != std::string::npos) {
        std::istringstream stream(line);
        std::string dateText, timeText, sizeOrDir;
        if (!(stream >> dateText >> timeText >> sizeOrDir)) {
            return;
        }
        std::string name;
        std::getline(stream, name);
        name = TrimSpaces(name);
        if (name.empty() || name == "." || name == "..") {
            return;
        }
        FtpEntry entry;
        entry.name = name;
        entry.isDirectory = (LowerCopy(sizeOrDir) == "<dir>");
        if (!entry.isDirectory) {
            ParseUnsigned(sizeOrDir, entry.size);
        }
        entry.dateText = dateText + " " + timeText;
        entries.push_back(std::move(entry));
    }
}

std::string EncodeAbsolutePath(CURL* curl, const std::string& path) {
    std::string result;
    size_t index = 0;
    while (index < path.size()) {
        while (index < path.size() && path[index] == '/') {
            index++;
        }
        if (index >= path.size()) {
            break;
        }
        size_t slash = path.find('/', index);
        const std::string segment = path.substr(index, slash == std::string::npos ? std::string::npos : slash - index);
        if (!segment.empty()) {
            char* escaped = curl_easy_escape(curl, segment.c_str(), static_cast<int>(segment.size()));
            if (escaped) {
                result += '/';
                result += escaped;
                curl_free(escaped);
            }
        }
        if (slash == std::string::npos) {
            break;
        }
        index = slash + 1;
    }
    return result.empty() ? "/" : result;
}

struct WriteSink {
    FILE* file = nullptr;
    std::string* text = nullptr;
};

size_t WriteToString(char* ptr, size_t size, size_t nmemb, void* userdata) {
    const size_t count = size * nmemb;
    static_cast<std::string*>(userdata)->append(ptr, count);
    return count;
}

size_t WriteToFileCb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    return std::fwrite(ptr, size, nmemb, static_cast<FILE*>(userdata)) * size;
}

size_t ReadFromFileCb(char* buffer, size_t size, size_t nitems, void* userdata) {
    return std::fread(buffer, size, nitems, static_cast<FILE*>(userdata));
}

size_t DiscardSink(char*, size_t size, size_t nmemb, void*) {
    return size * nmemb;
}

struct ProgressBridge {
    const FtpClient::ProgressCallback* callback = nullptr;
    bool upload = false;
};

int XferInfoCb(void* clientp, long long, long long dlnow, long long, long long ulnow) {
    auto* bridge = static_cast<ProgressBridge*>(clientp);
    if (bridge && bridge->callback && *bridge->callback) {
        const uint64_t done = static_cast<uint64_t>(bridge->upload ? ulnow : dlnow);
        (*bridge->callback)(done, 0);
    }
    return 0;
}

std::string CurlError(CURLcode code, const char* buffer) {
    if (buffer && buffer[0] != '\0') {
        return std::string(buffer);
    }
    return std::string(curl_easy_strerror(code));
}

void ApplyCommon(CURL* curl, const std::string& url, const std::string& userpwd, char* errbuf) {
    errbuf[0] = '\0';
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERPWD, userpwd.c_str());
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_FTP_RESPONSE_TIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);
    curl_easy_setopt(curl, CURLOPT_IPRESOLVE, static_cast<long>(CURL_IPRESOLVE_V4));
}

} // namespace

FtpClient::~FtpClient() {
    Disconnect();
}

void FtpClient::Disconnect() {
    mConnected = false;
}

std::string FtpClient::JoinPath(const std::string& dir, const std::string& name) {
    if (dir.empty() || dir == "/") {
        return "/" + name;
    }
    if (dir.back() == '/') {
        return dir + name;
    }
    return dir + "/" + name;
}

std::string FtpClient::ParentPath(const std::string& path) {
    if (path.empty() || path == "/") {
        return "/";
    }
    std::string trimmed = path;
    if (trimmed.back() == '/') {
        trimmed.pop_back();
    }
    const size_t slash = trimmed.find_last_of('/');
    if (slash == std::string::npos || slash == 0) {
        return "/";
    }
    return trimmed.substr(0, slash);
}

std::string FtpClient::BuildUrl(void* curlPtr, const std::string& remotePath, bool directory) const {
    CURL* curl = static_cast<CURL*>(curlPtr);
    std::string url = "ftp://" + mHost + ":" + std::to_string(mPort);
    url += EncodeAbsolutePath(curl, remotePath);
    if (directory && (url.empty() || url.back() != '/')) {
        url += '/';
    }
    return url;
}

bool FtpClient::Connect(const std::string& host, int port, const std::string& user,
                        const std::string& password, std::string& error) {
    Disconnect();
    if (host.empty() || port <= 0 || port > 65535 || user.empty() || password.empty()) {
        error = "The FTP info is incomplete.";
        return false;
    }
    std::call_once(sCurlInit, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });

    mHost = host;
    mPort = port;
    mUser = user;
    mPassword = password;
    mConnected = true;

    std::vector<FtpEntry> entries;
    if (!ListDirectory("/", entries, error)) {
        mConnected = false;
        mHost.clear();
        mPort = 21;
        mUser.clear();
        mPassword.clear();
        if (!error.empty()) {
            error = "Could not connect: " + error;
        } else {
            error = "Could not connect.";
        }
        return false;
    }
    return true;
}

bool FtpClient::ListRaw(const std::string& remotePath, const char* command, std::string& out,
                        std::string& error) const {
    CURL* curl = curl_easy_init();
    if (!curl) {
        error = "Out of memory.";
        return false;
    }
    out.clear();
    const std::string url = BuildUrl(curl, remotePath, true);
    const std::string userpwd = mUser + ":" + mPassword;
    char errbuf[CURL_ERROR_SIZE];
    ApplyCommon(curl, url, userpwd, errbuf);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteToString);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out);
    if (command != nullptr) {
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, command);
    }
    const CURLcode result = curl_easy_perform(curl);
    if (result != CURLE_OK) {
        error = CurlError(result, errbuf);
        curl_easy_cleanup(curl);
        return false;
    }
    curl_easy_cleanup(curl);
    return true;
}

bool FtpClient::ListDirectory(const std::string& remotePath, std::vector<FtpEntry>& entries,
                              std::string& error) {
    if (!mConnected) {
        error = "Not connected.";
        return false;
    }
    entries.clear();
    std::string raw;
    std::string firstError;
    std::vector<FtpEntry> parsed;
    if (ListRaw(remotePath, "MLSD", raw, firstError)) {
        std::istringstream stream(raw);
        std::string line;
        while (std::getline(stream, line)) {
            ParseMlsdLine(line, parsed);
        }
    }
    if (parsed.empty()) {
        parsed.clear();
        raw.clear();
        std::string listError;
        if (!ListRaw(remotePath, nullptr, raw, listError)) {
            error = firstError.empty() ? listError : firstError;
            return false;
        }
        std::istringstream stream(raw);
        std::string line;
        while (std::getline(stream, line)) {
            ParseListLine(line, parsed);
        }
    }
    std::sort(parsed.begin(), parsed.end(), [](const FtpEntry& a, const FtpEntry& b) {
        if (a.isDirectory != b.isDirectory) {
            return a.isDirectory;
        }
        return LowerCopy(a.name) < LowerCopy(b.name);
    });
    entries = std::move(parsed);
    return true;
}

bool FtpClient::DownloadFile(const std::string& remotePath, const std::string& localRealPath,
                             const ProgressCallback& progress, std::string& error) const {
    FILE* file = std::fopen(localRealPath.c_str(), "wb");
    if (!file) {
        error = "Could not write the local file.";
        return false;
    }
    CURL* curl = curl_easy_init();
    if (!curl) {
        std::fclose(file);
        error = "Out of memory.";
        return false;
    }
    const std::string url = BuildUrl(curl, remotePath, false);
    const std::string userpwd = mUser + ":" + mPassword;
    char errbuf[CURL_ERROR_SIZE];
    ApplyCommon(curl, url, userpwd, errbuf);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteToFileCb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, file);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
    ProgressBridge bridge;
    bridge.callback = &progress;
    bridge.upload = false;
    if (progress) {
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, XferInfoCb);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &bridge);
    }
    const CURLcode result = curl_easy_perform(curl);
    std::fclose(file);
    curl_easy_cleanup(curl);
    if (result != CURLE_OK) {
        error = CurlError(result, errbuf);
        std::remove(localRealPath.c_str());
        return false;
    }
    return true;
}

bool FtpClient::UploadFile(const std::string& localRealPath, const std::string& remotePath,
                           const ProgressCallback& progress, std::string& error) const {
    FILE* file = std::fopen(localRealPath.c_str(), "rb");
    if (!file) {
        error = "Could not read the local file.";
        return false;
    }
    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    std::fseek(file, 0, SEEK_SET);
    CURL* curl = curl_easy_init();
    if (!curl) {
        std::fclose(file);
        error = "Out of memory.";
        return false;
    }
    const std::string url = BuildUrl(curl, remotePath, false);
    const std::string userpwd = mUser + ":" + mPassword;
    char errbuf[CURL_ERROR_SIZE];
    ApplyCommon(curl, url, userpwd, errbuf);
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L);
    curl_easy_setopt(curl, CURLOPT_READFUNCTION, ReadFromFileCb);
    curl_easy_setopt(curl, CURLOPT_READDATA, file);
    curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, static_cast<curl_off_t>(size > 0 ? size : 0));
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
    ProgressBridge bridge;
    bridge.callback = &progress;
    bridge.upload = true;
    if (progress) {
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, XferInfoCb);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &bridge);
    }
    const CURLcode result = curl_easy_perform(curl);
    std::fclose(file);
    curl_easy_cleanup(curl);
    if (result != CURLE_OK) {
        error = CurlError(result, errbuf);
        return false;
    }
    return true;
}

bool FtpClient::RunQuote(const std::string& command, std::string& error) const {
    CURL* curl = curl_easy_init();
    if (!curl) {
        error = "Out of memory.";
        return false;
    }
    const std::string url = BuildUrl(curl, "/", true);
    const std::string userpwd = mUser + ":" + mPassword;
    char errbuf[CURL_ERROR_SIZE];
    ApplyCommon(curl, url, userpwd, errbuf);
    struct curl_slist* list = nullptr;
    list = curl_slist_append(list, command.c_str());
    curl_easy_setopt(curl, CURLOPT_QUOTE, list);
    curl_easy_setopt(curl, CURLOPT_DIRLISTONLY, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, DiscardSink);
    const CURLcode result = curl_easy_perform(curl);
    curl_slist_free_all(list);
    curl_easy_cleanup(curl);
    if (result != CURLE_OK) {
        error = CurlError(result, errbuf);
        return false;
    }
    return true;
}

bool FtpClient::CreateDirectory(const std::string& remotePath, std::string& error) {
    if (!mConnected) {
        error = "Not connected.";
        return false;
    }
    CURL* curl = curl_easy_init();
    if (!curl) {
        error = "Out of memory.";
        return false;
    }
    const std::string encoded = EncodeAbsolutePath(curl, remotePath);
    curl_easy_cleanup(curl);
    std::string quoteError;
    
    if (!RunQuote("MKD " + encoded, quoteError)) {
        std::vector<FtpEntry> entries;
        std::string listError;
        const std::string parent = ParentPath(remotePath);
        const std::string name = remotePath.substr(remotePath.find_last_of('/') + 1);
        if (ListDirectory(parent, entries, listError)) {
            for (const auto& entry : entries) {
                if (entry.isDirectory && entry.name == name) {
                    return true;
                }
            }
        }
        error = quoteError;
        return false;
    }
    return true;
}

bool FtpClient::DeletePath(const std::string& remotePath, bool isDirectory, std::string& error) {
    if (!mConnected) {
        error = "Not connected.";
        return false;
    }
    if (isDirectory) {
        std::vector<FtpEntry> entries;
        std::string listError;
        if (ListDirectory(remotePath, entries, listError)) {
            for (const auto& entry : entries) {
                std::string childError;
                DeletePath(JoinPath(remotePath, entry.name), entry.isDirectory, childError);
            }
        }
    }
    CURL* curl = curl_easy_init();
    if (!curl) {
        error = "Out of memory.";
        return false;
    }
    const std::string encoded = EncodeAbsolutePath(curl, remotePath);
    curl_easy_cleanup(curl);
    std::string quoteError;
    if (!RunQuote((isDirectory ? "RMD " : "DELE ") + encoded, quoteError)) {
        error = quoteError;
        return false;
    }
    return true;
}

#include "UpdateNet.hpp"

#include "CaBundle.hpp"

#include <arpa/inet.h>
#include <coreinit/thread.h>
#include <curl/curl.h>
#include <curl/easy.h>
#include <malloc.h>
#include <mbedtls/sha256.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <nn/ac.h>
#include <nn/nets2/somemopt.h>
#include <sys/socket.h>
#include <unistd.h>
#include <whb/log.h>

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

extern "C" void socket_lib_init();

namespace {

constexpr const char *kUserAgent = "Cafe-Xplorer-WiiU";

constexpr uint32_t SOCKET_POOL_SIZE = 0x300000;
constexpr int      SOCKET_RCVBUF    = 256 * 1024;

constexpr bool kTuneSockets = false;

bool     sStarted  = false;
uint32_t sConfigId = 0;
std::atomic<uint32_t> sAddress{0};
void *sPoolMemory = nullptr;
bool  sPoolReady  = false;
bool  sCurlReady  = false;

CURLSH *sShare = nullptr;
std::mutex sShareLocks[CURL_LOCK_DATA_LAST];
int sShareLockCount = 0;
std::mutex sPoolLock;

std::mutex                    sResolveLock;
std::map<std::string, curl_slist *> sResolveLists;

struct PooledHandle {
    CURL       *handle;
    std::string host;
};
std::vector<PooledHandle> sPool;

void TuneSocket(int fd) {
    auto set = [fd](int option, int value) {
        return setsockopt(fd, SOL_SOCKET, option, &value, sizeof(value)) == 0;
    };
    set(SO_WINSCALE, 1);
    set(SO_TCPSACK, 1);
    set(SO_SNDBUF, 16 * 1024);
    const bool fromPool = sPoolReady && set(SO_RUSRBUF, 1);

    int got = 0;
    for (int want = SOCKET_RCVBUF;; want /= 2) {
        set(SO_RCVBUF, want);
        socklen_t length = sizeof(got);
        got = 0;
        getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &got, &length);
        if (got >= want || want <= 64 * 1024) {
            break;
        }
    }

    static std::atomic<int> sLeast{-1};
    const int was = sLeast.load();
    if (was < 0 || got < was) {
        sLeast = got;
        WHBLogPrintf("[Update] socket %d: receive buffer %d KB%s", fd, got / 1024,
                     fromPool ? " (pool buffers)" : " (no pool buffers)");
    }
}

int SocketOptions(void *, curl_socket_t fd, curlsocktype) {
    TuneSocket(static_cast<int>(fd));
    return CURL_SOCKOPT_OK;
}

void DonateSocketPool() {
    sPoolMemory = memalign(0x40, SOCKET_POOL_SIZE);
    if (!sPoolMemory) {
        WHBLogPrintf("[Update] network: no memory for the socket pool");
        return;
    }

    static OSThread thread;
    static uint8_t  stack[16 * 1024];
    if (!OSCreateThread(&thread, (OSThreadEntryPointFn)[](int, const char *[]) -> int {
                            const int answer = somemopt(SOMEMOPT_REQUEST_INIT, sPoolMemory,
                                                        SOCKET_POOL_SIZE,
                                                        SOMEMOPT_FLAGS_BIG_BUFFERS);
                            if (answer != 0) {
                                WHBLogPrintf("[Update] network: the socket pool donation "
                                             "ended with %d", answer);
                            }
                            return 0;
                        },
                        0, nullptr, stack + sizeof(stack), sizeof(stack), 20,
                        OS_THREAD_ATTRIB_DETACHED)) {
        WHBLogPrintf("[Update] network: could not start the socket pool thread");
        free(sPoolMemory);
        sPoolMemory = nullptr;
        return;
    }
    OSResumeThread(&thread);

    for (int waited = 0; waited < 1000; waited += 10) {
        if (somemopt(SOMEMOPT_REQUEST_GET_BYTES_USED, nullptr, 0, SOMEMOPT_FLAGS_NONE) > 0) {
            sPoolReady = true;
            WHBLogPrintf("[Update] network: socket pool donated");
            return;
        }
        usleep(10 * 1000);
    }
    WHBLogPrintf("[Update] network: socket pool not available");
}

int AddressWatchThread(int, const char *[]) {
    for (;;) {
        uint32_t address = 0;
        if (nn::ac::GetAssignedAddress(&address) && address != 0) {
            const uint32_t was = sAddress.exchange(address);
            if (was != address) {
                WHBLogPrintf("[Update] network: address %u.%u.%u.%u", address >> 24,
                             (address >> 16) & 255, (address >> 8) & 255, address & 255);
            }
        } else if (sAddress.exchange(0) != 0) {
            WHBLogPrintf("[Update] network: the address went away");
        }
        usleep(2 * 1000 * 1000);
    }
}

int ConnectThread(int, const char *[]) {
    WHBLogPrintf("[Update] network: connecting with profile %u", sConfigId);
    const bool answered = nn::ac::Connect(sConfigId);
    WHBLogPrintf("[Update] network: connect %s",
                 answered ? "answered with a connection" : "failed");
    DonateSocketPool();
    return 0;
}

void ShareLock(CURL *, curl_lock_data data, curl_lock_access, void *) {
    if (static_cast<int>(data) < sShareLockCount) {
        sShareLocks[data].lock();
    }
}

void ShareUnlock(CURL *, curl_lock_data data, curl_lock_access, void *) {
    if (static_cast<int>(data) < sShareLockCount) {
        sShareLocks[data].unlock();
    }
}

bool EnsureCurl() {
    if (sCurlReady) {
        return true;
    }
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        WHBLogPrintf("[Update] curl_global_init failed");
        return false;
    }

    sShare = curl_share_init();
    if (sShare) {
        curl_share_setopt(sShare, CURLSHOPT_LOCKFUNC, ShareLock);
        curl_share_setopt(sShare, CURLSHOPT_UNLOCKFUNC, ShareUnlock);
        curl_share_setopt(sShare, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
        curl_share_setopt(sShare, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
        sShareLockCount = CURL_LOCK_DATA_LAST;
    }

    sCurlReady = true;
    return true;
}

std::string HostOf(const std::string &url) {
    const size_t scheme = url.find("://");
    if (scheme == std::string::npos) {
        return url;
    }
    const size_t start = scheme + 3;
    const size_t end   = url.find_first_of("/?#", start);
    return url.substr(start, (end == std::string::npos) ? std::string::npos : end - start);
}

CURL *AcquireHandle(const std::string &host) {
    std::lock_guard<std::mutex> lock(sPoolLock);
    for (size_t i = sPool.size(); i-- > 0;) {
        if (sPool[i].host == host) {
            CURL *handle = sPool[i].handle;
            sPool.erase(sPool.begin() + static_cast<long>(i));
            return handle;
        }
    }
    return curl_easy_init();
}

void ReleaseHandle(CURL *handle, const std::string &host) {
    std::lock_guard<std::mutex> lock(sPoolLock);
    if (sPool.size() < 4) {
        sPool.push_back({handle, host});
    } else {
        curl_easy_cleanup(handle);
    }
}

void ApplyTrust(CURL *curl) {
    static curl_blob blob = {const_cast<char *>(kCaBundle), strlen(kCaBundle),
                             CURL_BLOB_NOCOPY};
    curl_easy_setopt(curl, CURLOPT_CAINFO_BLOB, &blob);
}

std::string ResolveEntry(const std::string &url) {
    const std::string host = HostOf(url);
    if (host.empty()) {
        return {};
    }
    const std::string port = (url.rfind("https://", 0) == 0) ? "443" : "80";

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *found = nullptr;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &found) != 0 || !found) {
        if (found) {
            freeaddrinfo(found);
        }
        return {};
    }
    char ip[64] = {0};
    const struct sockaddr_in *in =
        reinterpret_cast<struct sockaddr_in *>(found->ai_addr);
    inet_ntop(AF_INET, &in->sin_addr, ip, sizeof(ip));
    freeaddrinfo(found);
    if (!ip[0]) {
        return {};
    }
    return host + ":" + port + ":" + std::string(ip);
}

void ApplyOptions(CURL *curl, const std::string &url) {
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, kUserAgent);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_IPRESOLVE, static_cast<long>(CURL_IPRESOLVE_V4));
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    ApplyTrust(curl);
    curl_easy_setopt(curl, CURLOPT_DNS_CACHE_TIMEOUT, 600L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXCONNECTS, 1L);
    if (sShare) {
        curl_easy_setopt(curl, CURLOPT_SHARE, sShare);
    }
    if constexpr (kTuneSockets) {
        curl_easy_setopt(curl, CURLOPT_SOCKOPTFUNCTION, SocketOptions);
    }

    const std::string entry = ResolveEntry(url);
    if (!entry.empty()) {
        std::lock_guard<std::mutex> lock(sResolveLock);
        curl_slist                *list = nullptr;
        auto                       it   = sResolveLists.find(entry);
        if (it != sResolveLists.end()) {
            list = it->second;
        } else {
            list = curl_slist_append(nullptr, entry.c_str());
            if (list) {
                sResolveLists[entry] = list;
            }
        }
        if (list) {
            curl_easy_setopt(curl, CURLOPT_RESOLVE, list);
        }
    }
}

size_t WriteToString(char *ptr, size_t size, size_t nmemb, void *userdata) {
    static_cast<std::string *>(userdata)->append(ptr, size * nmemb);
    return size * nmemb;
}

struct DownloadSink {
    FILE               *file        = nullptr;
    long long           expected    = 0;
    long long           written     = 0;
    bool                tooBig      = false;
    bool                writeFailed = false;
    const volatile bool *cancel     = nullptr;
    void (*progress)(long long, long long) = nullptr;
};

size_t WriteToFile(char *ptr, size_t size, size_t nmemb, void *userdata) {
    DownloadSink *sink = static_cast<DownloadSink *>(userdata);
    const size_t bytes = size * nmemb;
    if (sink->expected > 0 &&
        sink->written + static_cast<long long>(bytes) > sink->expected) {
        sink->tooBig = true;
        return 0;
    }
    if (fwrite(ptr, 1, bytes, sink->file) != bytes) {
        sink->writeFailed = true;
        return 0;
    }
    sink->written += static_cast<long long>(bytes);
    if (sink->progress) {
        sink->progress(sink->written, sink->expected);
    }
    return bytes;
}

int TransferProgress(void *userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    const DownloadSink *sink = static_cast<DownloadSink *>(userdata);
    return (sink->cancel && *sink->cancel) ? 1 : 0;
}

}

namespace UpdateNet {

void Start() {
    if (sStarted) {
        return;
    }
    sStarted = true;

    socket_lib_init();
    WHBLogPrintf("[Update] network: socket library up");

    nn::ac::Initialize();
    if (!nn::ac::GetStartupId(&sConfigId)) {
        WHBLogPrintf("[Update] network: the console has no connection profile");
    }

    uint32_t address = 0;
    if (nn::ac::GetAssignedAddress(&address) && address != 0) {
        sAddress = address;
        WHBLogPrintf("[Update] network: address %u.%u.%u.%u", address >> 24,
                     (address >> 16) & 255, (address >> 8) & 255, address & 255);
    }

    static OSThread watch;
    static uint8_t  watchStack[16 * 1024];
    if (OSCreateThread(&watch, (OSThreadEntryPointFn)AddressWatchThread, 0, nullptr,
                       watchStack + sizeof(watchStack), sizeof(watchStack), 20,
                       OS_THREAD_ATTRIB_DETACHED)) {
        OSResumeThread(&watch);
    } else {
        WHBLogPrintf("[Update] network: could not start the address watch");
    }

    static OSThread connect;
    static uint8_t  connectStack[32 * 1024];
    if (OSCreateThread(&connect, (OSThreadEntryPointFn)ConnectThread, 0, nullptr,
                       connectStack + sizeof(connectStack), sizeof(connectStack), 16,
                       OS_THREAD_ATTRIB_DETACHED)) {
        OSResumeThread(&connect);
    } else {
        WHBLogPrintf("[Update] network: could not start the connect");
    }
}

bool Connected() {
    return sAddress.load() != 0;
}

bool Get(const std::string &url, const char *extraHeader, std::string &out,
         std::string &error, long timeoutSeconds) {
    if (!Connected()) {
        error = "The console is not connected to the internet";
        return false;
    }
    if (!EnsureCurl()) {
        error = "Networking is not available";
        return false;
    }

    const std::string host  = HostOf(url);
    CURL             *curl  = AcquireHandle(host);
    if (!curl) {
        error = "Could not start the request";
        return false;
    }
    curl_easy_reset(curl);

    curl_slist *headers = nullptr;
    headers = curl_slist_append(headers, "Accept: application/vnd.github+json");
    if (extraHeader) {
        headers = curl_slist_append(headers, extraHeader);
    }

    ApplyOptions(curl, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteToString);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeoutSeconds);

    char errorBuffer[CURL_ERROR_SIZE] = {0};
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errorBuffer);

    out.clear();
    const CURLcode result = curl_easy_perform(curl);

    long   status      = 0;
    double connectTime = 0.0;
    char  *ip          = nullptr;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_getinfo(curl, CURLINFO_CONNECT_TIME, &connectTime);
    curl_easy_getinfo(curl, CURLINFO_PRIMARY_IP, &ip);
    WHBLogPrintf("[Update] http: code=%d (%s) ip=%s connect=%.1fs http=%ld url=%s",
                 static_cast<int>(result), curl_easy_strerror(result),
                 (ip && *ip) ? ip : "none", connectTime, status, url.c_str());

    curl_slist_free_all(headers);
    ReleaseHandle(curl, host);

    if (result != CURLE_OK) {
        if (errorBuffer[0]) {
            WHBLogPrintf("[Update] curl error: %s", errorBuffer);
        }
        error = curl_easy_strerror(result);
        return false;
    }
    if (status != 200) {
        error = "GitHub returned HTTP " + std::to_string(status);
        return false;
    }
    return true;
}

bool Download(const std::string &url, long long expected, const std::string &path,
              std::string &error, const volatile bool *cancel,
              void (*progress)(long long, long long)) {
    if (!Connected()) {
        error = "The console is not connected to the internet";
        return false;
    }
    if (!EnsureCurl()) {
        error = "Networking is not available";
        return false;
    }

    FILE *file = fopen(path.c_str(), "wb");
    if (!file) {
        error = "Could not write to the SD card";
        return false;
    }

    const std::string host = HostOf(url);
    CURL             *curl = AcquireHandle(host);
    if (!curl) {
        fclose(file);
        error = "Could not start the download";
        return false;
    }
    curl_easy_reset(curl);

    DownloadSink sink;
    sink.file      = file;
    sink.expected  = expected;
    sink.cancel    = cancel;
    sink.progress  = progress;

    ApplyOptions(curl, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteToFile);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, TransferProgress);
    curl_easy_setopt(curl, CURLOPT_PROGRESSDATA, &sink);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 512L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30 * 60L);
    curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 128L * 1024);

    const CURLcode result = curl_easy_perform(curl);

    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    const bool closed = fclose(file) == 0;

    WHBLogPrintf("[Update] download: code=%d (%s) http=%ld bytes=%lld of %lld",
                 static_cast<int>(result), curl_easy_strerror(result), status,
                 sink.written, expected);

    if (cancel && *cancel) {
        error = "Download cancelled";
        return false;
    }
    if (sink.writeFailed || !closed) {
        error = "Could not save the download. Is the SD card full?";
        return false;
    }
    if (sink.tooBig) {
        error = "The download was bigger than GitHub said";
        return false;
    }
    if (result != CURLE_OK) {
        error = curl_easy_strerror(result);
        return false;
    }
    if (status != 200) {
        error = "GitHub returned HTTP " + std::to_string(status);
        return false;
    }
    if (expected > 0 && sink.written != expected) {
        error = "The download stopped early";
        return false;
    }
    return true;
}

bool Sha256File(const std::string &path, std::string &hex, long long *size) {
    FILE *file = fopen(path.c_str(), "rb");
    if (!file) {
        return false;
    }

    mbedtls_sha256_context context;
    mbedtls_sha256_init(&context);
    mbedtls_sha256_starts(&context, 0);

    std::vector<char> buffer(256 * 1024);
    long long         total = 0;
    size_t            read  = 0;
    while ((read = fread(buffer.data(), 1, buffer.size(), file)) > 0) {
        mbedtls_sha256_update(&context, reinterpret_cast<const unsigned char *>(buffer.data()),
                              read);
        total += static_cast<long long>(read);
    }
    const bool ok = !ferror(file);
    fclose(file);

    unsigned char digest[32];
    mbedtls_sha256_finish(&context, digest);
    mbedtls_sha256_free(&context);

    if (!ok) {
        return false;
    }
    if (size) {
        *size = total;
    }
    static const char *kHex = "0123456789abcdef";
    hex.assign(64, '0');
    for (int i = 0; i < 32; i++) {
        hex[i * 2]     = kHex[digest[i] >> 4];
        hex[i * 2 + 1] = kHex[digest[i] & 0x0f];
    }
    return true;
}

}

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct FtpEntry {
    std::string name;
    bool isDirectory = false;
    uint64_t size = 0;
    std::string dateText;
};

class FtpClient {
public:
    using ProgressCallback = std::function<void(uint64_t done, uint64_t total)>;

    FtpClient() = default;
    ~FtpClient();
    FtpClient(const FtpClient&) = delete;
    FtpClient& operator=(const FtpClient&) = delete;

    bool Connect(const std::string& host, int port, const std::string& user,
                 const std::string& password, std::string& error);
    void Disconnect();
    bool IsConnected() const { return mConnected; }
    const std::string& Host() const { return mHost; }
    int Port() const { return mPort; }

    bool ListDirectory(const std::string& remotePath, std::vector<FtpEntry>& entries,
                       std::string& error);
    bool DownloadFile(const std::string& remotePath, const std::string& localRealPath,
                      const ProgressCallback& progress, std::string& error) const;
    bool UploadFile(const std::string& localRealPath, const std::string& remotePath,
                    const ProgressCallback& progress, std::string& error) const;
    bool CreateDirectory(const std::string& remotePath, std::string& error);
    bool DeletePath(const std::string& remotePath, bool isDirectory, std::string& error);

    static std::string JoinPath(const std::string& dir, const std::string& name);
    static std::string ParentPath(const std::string& path);

private:
    std::string mHost;
    int mPort = 21;
    std::string mUser;
    std::string mPassword;
    bool mConnected = false;

    std::string BuildUrl(void* curl, const std::string& remotePath, bool directory) const;
    bool ListRaw(const std::string& remotePath, const char* command, std::string& out,
                 std::string& error) const;
    bool RunQuote(const std::string& command, std::string& error) const;
};

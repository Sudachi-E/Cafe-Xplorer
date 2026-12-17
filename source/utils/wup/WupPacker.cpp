#include "WupPacker.hpp"

#include <mbedtls/aes.h>
#include <mbedtls/sha1.h>
#include <mbedtls/sha256.h>
#include <coreinit/time.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <functional>
#include <sstream>

namespace wup {

namespace {

constexpr size_t kBlockSize = 0xFC00;
constexpr size_t kHashHeaderSize = 0x400;

struct ContentFile {
    std::string path;
    const uint8_t* data = nullptr;
    size_t size = 0;
    uint32_t offsetInContent = 0;
};

struct Content {
    int id = 0;
    bool hashed = false;
    bool isFst = false;
    uint32_t groupId = 0;
    uint64_t parentTitleId = 0;
    uint16_t fstFlags = 0;
    std::vector<ContentFile> files;
    std::vector<uint8_t> plain;
    uint64_t encryptedSize = 0;
    uint8_t hash[0x20] = {0};
    std::vector<std::array<uint8_t, 20>> h0;
    std::vector<std::array<uint8_t, 20>> h1;
    std::vector<std::array<uint8_t, 20>> h2;
    std::vector<std::array<uint8_t, 20>> h3;
};

struct FstNode {
    std::string name;
    bool isDir = false;
    int contentId = 0;
    uint16_t flags = 0;
    uint32_t size = 0;
    uint32_t offsetInContent = 0;
    uint32_t entryOffset = 0;
    uint32_t nameOffset = 0;
    uint32_t parentOffset = 0;
    uint32_t nextOffset = 0;
    std::vector<FstNode> children;
};

size_t AlignUp(size_t value, size_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

void WriteBE16(uint8_t* p, uint16_t value) {
    p[0] = static_cast<uint8_t>(value >> 8);
    p[1] = static_cast<uint8_t>(value);
}

void WriteBE32(uint8_t* p, uint32_t value) {
    p[0] = static_cast<uint8_t>(value >> 24);
    p[1] = static_cast<uint8_t>(value >> 16);
    p[2] = static_cast<uint8_t>(value >> 8);
    p[3] = static_cast<uint8_t>(value);
}

void WriteBE64(uint8_t* p, uint64_t value) {
    WriteBE32(p, static_cast<uint32_t>(value >> 32));
    WriteBE32(p + 4, static_cast<uint32_t>(value));
}

void PutBE16(std::vector<uint8_t>& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value));
}

void PutBE32(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value >> 24));
    out.push_back(static_cast<uint8_t>(value >> 16));
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value));
}

void PutBE64(std::vector<uint8_t>& out, uint64_t value) {
    PutBE32(out, static_cast<uint32_t>(value >> 32));
    PutBE32(out, static_cast<uint32_t>(value));
}

uint32_t NextRandom() {
    static uint32_t state = 0;
    if (state == 0) {
        const uint64_t now = static_cast<uint64_t>(OSGetSystemTime());
        state = static_cast<uint32_t>(now ^ (now >> 32)) | 1u;
    }
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

void FillRandom(uint8_t* out, size_t size) {
    for (size_t i = 0; i < size; i++) {
        out[i] = static_cast<uint8_t>(NextRandom() >> 24);
    }
}

void Sha1(const uint8_t* data, size_t size, uint8_t out[20]) {
    mbedtls_sha1_context ctx;
    mbedtls_sha1_init(&ctx);
    mbedtls_sha1_starts(&ctx);
    if (size > 0) {
        mbedtls_sha1_update(&ctx, data, size);
    }
    mbedtls_sha1_finish(&ctx, out);
    mbedtls_sha1_free(&ctx);
}

void Sha256(const uint8_t* data, size_t size, uint8_t out[32]) {
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    if (size > 0) {
        mbedtls_sha256_update(&ctx, data, size);
    }
    mbedtls_sha256_finish(&ctx, out);
    mbedtls_sha256_free(&ctx);
}

bool AesCbcEncrypt(const uint8_t key[16], const uint8_t iv[16],
                   const uint8_t* input, uint8_t* output, size_t size) {
    mbedtls_aes_context ctx;
    mbedtls_aes_init(&ctx);
    if (mbedtls_aes_setkey_enc(&ctx, key, 128) != 0) {
        mbedtls_aes_free(&ctx);
        return false;
    }
    uint8_t ivCopy[16];
    std::memcpy(ivCopy, iv, 16);
    const int result = mbedtls_aes_crypt_cbc(&ctx, MBEDTLS_AES_ENCRYPT, size,
                                             ivCopy, input, output);
    mbedtls_aes_free(&ctx);
    return result == 0;
}

std::vector<uint8_t> HexBytes(const char* hex) {
    std::vector<uint8_t> out;
    const size_t length = std::strlen(hex);
    auto nibble = [](char c) -> uint8_t {
        if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
        if (c >= 'A' && c <= 'F') return static_cast<uint8_t>(c - 'A' + 10);
        if (c >= 'a' && c <= 'f') return static_cast<uint8_t>(c - 'a' + 10);
        return 0;
    };
    for (size_t i = 0; i + 1 < length; i += 2) {
        out.push_back(static_cast<uint8_t>((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
    }
    return out;
}

std::string Hex32(uint32_t value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%08X", value);
    return buffer;
}

std::string Hex64(uint64_t value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%016llX", static_cast<unsigned long long>(value));
    return buffer;
}

std::string XmlEscape(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

std::string TruncateUtf8(const std::string& text, size_t maxBytes) {
    if (text.size() <= maxBytes) {
        return text;
    }
    size_t length = maxBytes;
    while (length > 0 && (static_cast<uint8_t>(text[length]) & 0xC0) == 0x80) {
        length--;
    }
    return text.substr(0, length);
}

std::string BuildAppXml(uint64_t titleId) {
    const uint32_t group = static_cast<uint32_t>((titleId >> 8) & 0xFFFF);
    std::ostringstream ss;
    ss << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
       << "<app type=\"complex\" access=\"777\">\n"
       << "  <version type=\"unsignedInt\" length=\"4\">15</version>\n"
       << "  <os_version type=\"hexBinary\" length=\"8\">000500101000400A</os_version>\n"
       << "  <title_id type=\"hexBinary\" length=\"8\">" << Hex64(titleId) << "</title_id>\n"
       << "  <title_version type=\"hexBinary\" length=\"2\">0000</title_version>\n"
       << "  <sdk_version type=\"unsignedInt\" length=\"4\">21012</sdk_version>\n"
       << "  <app_type type=\"hexBinary\" length=\"4\">80000000</app_type>\n"
       << "  <group_id type=\"hexBinary\" length=\"4\">0000" << Hex32(group).substr(4) << "</group_id>\n"
       << "  <os_mask type=\"hexBinary\" length=\"32\">0000000000000000000000000000000000000000000000000000000000000000</os_mask>\n"
       << "</app>\n";
    return ss.str();
}

std::string BuildCosXml() {
    std::ostringstream ss;
    ss << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
       << "<app type=\"complex\" access=\"777\">\n"
       << "  <version type=\"unsignedInt\" length=\"4\">20</version>\n"
       << "  <cmdFlags type=\"unsignedInt\" length=\"4\">0</cmdFlags>\n"
       << "  <argstr type=\"string\" length=\"4096\">forwarder_loader.rpx</argstr>\n"
       << "  <avail_size type=\"hexBinary\" length=\"4\">00000000</avail_size>\n"
       << "  <codegen_size type=\"hexBinary\" length=\"4\">00000000</codegen_size>\n"
       << "  <codegen_core type=\"hexBinary\" length=\"4\">00000001</codegen_core>\n"
       << "  <max_size type=\"hexBinary\" length=\"4\">40000000</max_size>\n"
       << "  <max_codesize type=\"hexBinary\" length=\"4\">01000000</max_codesize>\n"
       << "  <permissions type=\"complex\">\n";
    const uint32_t groups[] = {1, 3, 9, 12, 11, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22};
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); i++) {
        ss << "    <p" << i << " type=\"complex\">\n"
           << "      <group type=\"unsignedInt\" length=\"4\">" << groups[i] << "</group>\n"
           << "      <mask type=\"hexBinary\" length=\"8\">FFFFFFFFFFFFFFFF</mask>\n"
           << "    </p" << i << ">\n";
    }
    ss << "  </permissions>\n"
       << "  <default_stack0_size type=\"hexBinary\" length=\"4\">00000000</default_stack0_size>\n"
       << "  <default_stack1_size type=\"hexBinary\" length=\"4\">00000000</default_stack1_size>\n"
       << "  <default_stack2_size type=\"hexBinary\" length=\"4\">00000000</default_stack2_size>\n"
       << "  <default_redzone0_size type=\"hexBinary\" length=\"4\">00000000</default_redzone0_size>\n"
       << "  <default_redzone1_size type=\"hexBinary\" length=\"4\">00000000</default_redzone1_size>\n"
       << "  <default_redzone2_size type=\"hexBinary\" length=\"4\">00000000</default_redzone2_size>\n"
       << "  <exception_stack0_size type=\"hexBinary\" length=\"4\">00001000</exception_stack0_size>\n"
       << "  <exception_stack1_size type=\"hexBinary\" length=\"4\">00001000</exception_stack1_size>\n"
       << "  <exception_stack2_size type=\"hexBinary\" length=\"4\">00001000</exception_stack2_size>\n"
       << "</app>\n";
    return ss.str();
}

std::string BuildMetaXml(uint64_t titleId, const std::string& name,
                         const std::string& publisher) {
    const uint32_t group = static_cast<uint32_t>((titleId >> 8) & 0xFFFF);
    std::ostringstream ss;
    ss << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
       << "<menu type=\"complex\" access=\"777\">\n"
       << "  <version type=\"unsignedInt\" length=\"4\">1</version>\n"
       << "  <product_code type=\"string\" length=\"32\">WUP-N-CXFW</product_code>\n"
       << "  <content_platform type=\"string\" length=\"32\">WUP</content_platform>\n"
       << "  <company_code type=\"string\" length=\"8\">0000</company_code>\n"
       << "  <mastering_date type=\"string\" length=\"32\"></mastering_date>\n"
       << "  <logo_type type=\"unsignedInt\" length=\"4\">0</logo_type>\n"
       << "  <app_launch_type type=\"hexBinary\" length=\"4\">00000000</app_launch_type>\n"
       << "  <invisible_flag type=\"hexBinary\" length=\"4\">00000000</invisible_flag>\n"
       << "  <no_managed_flag type=\"hexBinary\" length=\"4\">00000000</no_managed_flag>\n"
       << "  <no_event_log type=\"hexBinary\" length=\"4\">00000000</no_event_log>\n"
       << "  <no_icon_database type=\"hexBinary\" length=\"4\">00000000</no_icon_database>\n"
       << "  <launching_flag type=\"hexBinary\" length=\"4\">00000004</launching_flag>\n"
       << "  <install_flag type=\"hexBinary\" length=\"4\">00000000</install_flag>\n"
       << "  <closing_msg type=\"unsignedInt\" length=\"4\">1</closing_msg>\n"
       << "  <title_version type=\"unsignedInt\" length=\"4\">0</title_version>\n"
       << "  <title_id type=\"hexBinary\" length=\"8\">" << Hex64(titleId) << "</title_id>\n"
       << "  <group_id type=\"hexBinary\" length=\"4\">0000" << Hex32(group).substr(4) << "</group_id>\n"
       << "  <boss_id type=\"hexBinary\" length=\"8\">0000000000000000</boss_id>\n"
       << "  <os_version type=\"hexBinary\" length=\"8\">000500101000400A</os_version>\n"
       << "  <app_size type=\"hexBinary\" length=\"8\">0000000000000000</app_size>\n"
       << "  <common_save_size type=\"hexBinary\" length=\"8\">0000000000000000</common_save_size>\n"
       << "  <account_save_size type=\"hexBinary\" length=\"8\">0000000000000000</account_save_size>\n"
       << "  <common_boss_size type=\"hexBinary\" length=\"8\">0000000000000000</common_boss_size>\n"
       << "  <account_boss_size type=\"hexBinary\" length=\"8\">0000000000000000</account_boss_size>\n"
       << "  <save_no_rollback type=\"unsignedInt\" length=\"4\">0</save_no_rollback>\n"
       << "  <join_game_id type=\"hexBinary\" length=\"4\">00000000</join_game_id>\n"
       << "  <join_game_mode_mask type=\"hexBinary\" length=\"8\">0000000000000000</join_game_mode_mask>\n"
       << "  <bg_daemon_enable type=\"unsignedInt\" length=\"4\">1</bg_daemon_enable>\n"
       << "  <olv_accesskey type=\"unsignedInt\" length=\"4\">0</olv_accesskey>\n"
       << "  <wood_tin type=\"unsignedInt\" length=\"4\">0</wood_tin>\n"
       << "  <e_manual type=\"unsignedInt\" length=\"4\">0</e_manual>\n"
       << "  <e_manual_version type=\"unsignedInt\" length=\"4\">0</e_manual_version>\n"
       << "  <region type=\"hexBinary\" length=\"4\">FFFFFFFF</region>\n"
       << "  <pc_cero type=\"unsignedInt\" length=\"4\">128</pc_cero>\n"
       << "  <pc_esrb type=\"unsignedInt\" length=\"4\">128</pc_esrb>\n"
       << "  <pc_bbfc type=\"unsignedInt\" length=\"4\">192</pc_bbfc>\n"
       << "  <pc_usk type=\"unsignedInt\" length=\"4\">128</pc_usk>\n"
       << "  <pc_pegi_gen type=\"unsignedInt\" length=\"4\">128</pc_pegi_gen>\n"
       << "  <pc_pegi_fin type=\"unsignedInt\" length=\"4\">192</pc_pegi_fin>\n"
       << "  <pc_pegi_prt type=\"unsignedInt\" length=\"4\">128</pc_pegi_prt>\n"
       << "  <pc_pegi_bbfc type=\"unsignedInt\" length=\"4\">128</pc_pegi_bbfc>\n"
       << "  <pc_cob type=\"unsignedInt\" length=\"4\">128</pc_cob>\n"
       << "  <pc_grb type=\"unsignedInt\" length=\"4\">128</pc_grb>\n"
       << "  <pc_cgsrr type=\"unsignedInt\" length=\"4\">128</pc_cgsrr>\n"
       << "  <pc_oflc type=\"unsignedInt\" length=\"4\">128</pc_oflc>\n"
       << "  <pc_reserved0 type=\"unsignedInt\" length=\"4\">192</pc_reserved0>\n"
       << "  <pc_reserved1 type=\"unsignedInt\" length=\"4\">192</pc_reserved1>\n"
       << "  <pc_reserved2 type=\"unsignedInt\" length=\"4\">192</pc_reserved2>\n"
       << "  <pc_reserved3 type=\"unsignedInt\" length=\"4\">192</pc_reserved3>\n"
       << "  <ext_dev_nunchaku type=\"unsignedInt\" length=\"4\">0</ext_dev_nunchaku>\n"
       << "  <ext_dev_classic type=\"unsignedInt\" length=\"4\">0</ext_dev_classic>\n"
       << "  <ext_dev_urcc type=\"unsignedInt\" length=\"4\">0</ext_dev_urcc>\n"
       << "  <ext_dev_board type=\"unsignedInt\" length=\"4\">0</ext_dev_board>\n"
       << "  <ext_dev_usb_keyboard type=\"unsignedInt\" length=\"4\">0</ext_dev_usb_keyboard>\n"
       << "  <ext_dev_etc type=\"unsignedInt\" length=\"4\">0</ext_dev_etc>\n"
       << "  <ext_dev_etc_name type=\"string\" length=\"512\"></ext_dev_etc_name>\n"
       << "  <eula_version type=\"unsignedInt\" length=\"4\">0</eula_version>\n"
       << "  <drc_use type=\"unsignedInt\" length=\"4\">1</drc_use>\n"
       << "  <network_use type=\"unsignedInt\" length=\"4\">1</network_use>\n"
       << "  <online_account_use type=\"unsignedInt\" length=\"4\">0</online_account_use>\n"
       << "  <direct_boot type=\"unsignedInt\" length=\"4\">0</direct_boot>\n"
       << "  <reserved_flag0 type=\"hexBinary\" length=\"4\">00010002</reserved_flag0>\n"
       << "  <reserved_flag1 type=\"hexBinary\" length=\"4\">00000000</reserved_flag1>\n"
       << "  <reserved_flag2 type=\"hexBinary\" length=\"4\">00000000</reserved_flag2>\n"
       << "  <reserved_flag3 type=\"hexBinary\" length=\"4\">00000000</reserved_flag3>\n"
       << "  <reserved_flag4 type=\"hexBinary\" length=\"4\">00000000</reserved_flag4>\n"
       << "  <reserved_flag5 type=\"hexBinary\" length=\"4\">00000000</reserved_flag5>\n"
       << "  <reserved_flag6 type=\"hexBinary\" length=\"4\">00000003</reserved_flag6>\n"
       << "  <reserved_flag7 type=\"hexBinary\" length=\"4\">00000000</reserved_flag7>\n";

    const char* locales[] = {"ja", "en", "fr", "de", "it", "es", "zhs", "ko", "nl", "pt", "ru", "zht"};
    const std::string escapedName = XmlEscape(name);
    const std::string escapedPublisher = XmlEscape(publisher);
    for (const char* locale : locales) {
        ss << "  <longname_" << locale << " type=\"string\" length=\"512\">"
           << escapedName << "</longname_" << locale << ">\n";
    }
    for (const char* locale : locales) {
        ss << "  <shortname_" << locale << " type=\"string\" length=\"256\">"
           << escapedName << "</shortname_" << locale << ">\n";
    }
    for (const char* locale : locales) {
        ss << "  <publisher_" << locale << " type=\"string\" length=\"256\">"
           << escapedPublisher << "</publisher_" << locale << ">\n";
    }
    for (int i = 0; i < 32; i++) {
        ss << "  <add_on_unique_id" << i << " type=\"hexBinary\" length=\"4\">00000000</add_on_unique_id" << i << ">\n";
    }
    ss << "</menu>\n";
    return ss.str();
}

void BuildHashLevel(const std::vector<std::array<uint8_t, 20>>& input,
                    std::vector<std::array<uint8_t, 20>>& output) {
    size_t count = (input.size() + 15) / 16;
    if (count == 0) {
        count = 1;
    }
    output.resize(count);
    uint8_t buffer[16 * 20];
    for (size_t j = 0; j < count; j++) {
        std::memset(buffer, 0, sizeof(buffer));
        for (size_t i = 0; i < 16; i++) {
            const size_t index = j * 16 + i;
            if (index < input.size()) {
                std::memcpy(buffer + i * 20, input[index].data(), 20);
            }
        }
        Sha1(buffer, sizeof(buffer), output[j].data());
    }
}

bool WriteFileData(const std::string& path, const uint8_t* data, size_t size,
                   std::string& error) {
    FILE* file = std::fopen(path.c_str(), "wb");
    if (!file) {
        error = "Could not write a title file.";
        return false;
    }
    bool ok = (size == 0) || (std::fwrite(data, 1, size, file) == size);
    if (std::fclose(file) != 0) {
        ok = false;
    }
    if (!ok) {
        error = "Could not write a title file.";
    }
    return ok;
}

} // namespace

bool PackForwarderWup(const PackRequest& request, const uint8_t commonKey[16],
                      std::atomic<bool>& cancel, std::atomic<int>& percent,
                      std::string& error) {
    const uint64_t titleId = request.titleId;
    const std::string name = TruncateUtf8(request.titleName, 64);
    const std::string publisher = TruncateUtf8(request.publisher, 64);

    const std::string appXml = BuildAppXml(titleId);
    const std::string cosXml = BuildCosXml();
    const std::string metaXml = BuildMetaXml(titleId, name, publisher);
    const std::string infoTxt = "Cafe-Xplorer forwarder\n";

    std::vector<Content> contents(7);

    contents[0].id = 0;
    contents[0].isFst = true;
    contents[0].hashed = false;
    contents[0].fstFlags = 0x0000;

    contents[1].id = 1;
    contents[1].hashed = false;
    contents[1].fstFlags = 0x0000;
    contents[1].files.push_back({"code/app.xml", reinterpret_cast<const uint8_t*>(appXml.data()), appXml.size(), 0});

    contents[2].id = 2;
    contents[2].hashed = false;
    contents[2].fstFlags = 0x0000;
    contents[2].files.push_back({"code/cos.xml", reinterpret_cast<const uint8_t*>(cosXml.data()), cosXml.size(), 0});

    contents[3].id = 3;
    contents[3].hashed = true;
    contents[3].groupId = 0x400;
    contents[3].fstFlags = 0x0040;
    contents[3].files.push_back({"meta/meta.xml", reinterpret_cast<const uint8_t*>(metaXml.data()), metaXml.size(), 0});

    contents[4].id = 4;
    contents[4].hashed = true;
    contents[4].groupId = 0x400;
    contents[4].fstFlags = 0x0040;
    if (request.drcTga != nullptr && request.drcTgaSize > 0) {
        contents[4].files.push_back({"meta/bootDrcTex.tga", request.drcTga, request.drcTgaSize, 0});
    }
    contents[4].files.push_back({"meta/bootLogoTex.tga", request.bootLogo, request.bootLogoSize, 0});
    contents[4].files.push_back({"meta/bootMovie.h264", request.bootMovie, request.bootMovieSize, 0});
    if (request.tvTga != nullptr && request.tvTgaSize > 0) {
        contents[4].files.push_back({"meta/bootTvTex.tga", request.tvTga, request.tvTgaSize, 0});
    }
    contents[4].files.push_back({"meta/iconTex.tga", request.iconTga.data(), request.iconTga.size(), 0});

    contents[5].id = 5;
    contents[5].hashed = false;
    contents[5].fstFlags = 0x0000;
    contents[5].files.push_back({"code/forwarder_loader.rpx", request.loaderRpx, request.loaderRpxSize, 0});

    contents[6].id = 6;
    contents[6].hashed = true;
    contents[6].groupId = static_cast<uint32_t>((titleId >> 8) & 0xFFFF);
    contents[6].parentTitleId = titleId;
    contents[6].fstFlags = 0x0400;
    contents[6].files.push_back({"content/info.txt", reinterpret_cast<const uint8_t*>(infoTxt.data()), infoTxt.size(), 0});

    // Build the plaintext of each content and its hashes.
    for (int id = 1; id < 7; id++) {
        Content& content = contents[id];
        size_t offset = 0;
        for (auto& file : content.files) {
            offset = AlignUp(offset, 0x20);
            file.offsetInContent = static_cast<uint32_t>(offset);
            content.plain.resize(offset + file.size);
            if (file.size > 0 && file.data != nullptr) {
                std::memcpy(content.plain.data() + offset, file.data, file.size);
            }
            offset += file.size;
        }

        if (content.hashed) {
            size_t blockCount = (content.plain.size() + kBlockSize - 1) / kBlockSize;
            if (blockCount == 0) {
                blockCount = 1;
            }
            content.encryptedSize = static_cast<uint64_t>(blockCount) * 0x10000;
            content.h0.resize(blockCount);
            std::vector<uint8_t> block(kBlockSize);
            for (size_t b = 0; b < blockCount; b++) {
                std::memset(block.data(), 0, kBlockSize);
                const size_t start = b * kBlockSize;
                if (start < content.plain.size()) {
                    const size_t count = std::min(kBlockSize, content.plain.size() - start);
                    std::memcpy(block.data(), content.plain.data() + start, count);
                }
                Sha1(block.data(), kBlockSize, content.h0[b].data());
            }
            BuildHashLevel(content.h0, content.h1);
            BuildHashLevel(content.h1, content.h2);
            BuildHashLevel(content.h2, content.h3);

            std::vector<uint8_t> h3Bytes;
            h3Bytes.reserve(content.h3.size() * 20);
            for (const auto& hash : content.h3) {
                h3Bytes.insert(h3Bytes.end(), hash.begin(), hash.end());
            }
            Sha1(h3Bytes.data(), h3Bytes.size(), content.hash);
        } else {
            size_t padded = AlignUp(content.plain.size(), 0x8000);
            if (padded == 0) {
                padded = 0x8000;
            }
            content.encryptedSize = padded;

            mbedtls_sha1_context ctx;
            mbedtls_sha1_init(&ctx);
            mbedtls_sha1_starts(&ctx);
            if (!content.plain.empty()) {
                mbedtls_sha1_update(&ctx, content.plain.data(), content.plain.size());
            }
            size_t remaining = padded - content.plain.size();
            if (remaining > 0) {
                std::vector<uint8_t> zeros(std::min<size_t>(remaining, 0x8000), 0);
                while (remaining > 0) {
                    const size_t count = std::min(remaining, zeros.size());
                    mbedtls_sha1_update(&ctx, zeros.data(), count);
                    remaining -= count;
                }
            }
            mbedtls_sha1_finish(&ctx, content.hash);
            mbedtls_sha1_free(&ctx);
        }
    }

    // Builds the FST tree.
    auto makeFile = [&](const std::string& nodeName, int contentId, uint16_t flags,
                        const std::string& path) -> FstNode {
        FstNode node;
        node.name = nodeName;
        node.isDir = false;
        node.contentId = contentId;
        node.flags = flags;
        for (const auto& file : contents[contentId].files) {
            if (file.path == path) {
                node.size = static_cast<uint32_t>(file.size);
                node.offsetInContent = file.offsetInContent;
                break;
            }
        }
        return node;
    };

    FstNode root;
    root.isDir = true;
    root.name = "";
    root.contentId = 0;
    root.flags = 0;

    FstNode codeDir;
    codeDir.name = "code";
    codeDir.isDir = true;
    codeDir.contentId = 5;
    codeDir.flags = 0x0000;
    codeDir.children.push_back(makeFile("app.xml", 1, 0x0000, "code/app.xml"));
    codeDir.children.push_back(makeFile("cos.xml", 2, 0x0000, "code/cos.xml"));
    codeDir.children.push_back(makeFile("forwarder_loader.rpx", 5, 0x0000, "code/forwarder_loader.rpx"));

    FstNode contentDir;
    contentDir.name = "content";
    contentDir.isDir = true;
    contentDir.contentId = 6;
    contentDir.flags = 0x0400;
    contentDir.children.push_back(makeFile("info.txt", 6, 0x0400, "content/info.txt"));

    FstNode metaDir;
    metaDir.name = "meta";
    metaDir.isDir = true;
    metaDir.contentId = 4;
    metaDir.flags = 0x0040;
    if (request.drcTga != nullptr && request.drcTgaSize > 0) {
        metaDir.children.push_back(makeFile("bootDrcTex.tga", 4, 0x0040, "meta/bootDrcTex.tga"));
    }
    metaDir.children.push_back(makeFile("bootLogoTex.tga", 4, 0x0040, "meta/bootLogoTex.tga"));
    metaDir.children.push_back(makeFile("bootMovie.h264", 4, 0x0040, "meta/bootMovie.h264"));
    if (request.tvTga != nullptr && request.tvTgaSize > 0) {
        metaDir.children.push_back(makeFile("bootTvTex.tga", 4, 0x0040, "meta/bootTvTex.tga"));
    }
    metaDir.children.push_back(makeFile("iconTex.tga", 4, 0x0040, "meta/iconTex.tga"));
    metaDir.children.push_back(makeFile("meta.xml", 3, 0x0040, "meta/meta.xml"));

    root.children.push_back(std::move(codeDir));
    root.children.push_back(std::move(contentDir));
    root.children.push_back(std::move(metaDir));

    uint32_t entryCounter = 0;
    uint32_t nameCounter = 1;
    std::vector<uint8_t> strings;
    strings.push_back(0);

    std::function<void(FstNode&, uint32_t)> assignOffsets = [&](FstNode& node, uint32_t parentEntry) {
        node.entryOffset = entryCounter++;
        node.parentOffset = parentEntry;
        if (node.entryOffset != 0) {
            node.nameOffset = nameCounter;
            strings.insert(strings.end(), node.name.begin(), node.name.end());
            strings.push_back(0);
            nameCounter += static_cast<uint32_t>(node.name.size()) + 1;
        }
        for (auto& child : node.children) {
            assignOffsets(child, node.entryOffset);
        }
    };
    assignOffsets(root, 0);

    const uint32_t totalEntries = entryCounter;
    root.nextOffset = totalEntries;

    std::function<void(FstNode&)> linkDirectories = [&](FstNode& dir) {
        std::vector<FstNode*> childDirs;
        for (auto& child : dir.children) {
            if (child.isDir) {
                childDirs.push_back(&child);
            }
        }
        for (size_t i = 0; i < childDirs.size(); i++) {
            childDirs[i]->nextOffset = (i + 1 < childDirs.size())
                                     ? childDirs[i + 1]->entryOffset
                                     : dir.nextOffset;
        }
        for (auto* child : childDirs) {
            linkDirectories(*child);
        }
    };
    linkDirectories(root);

    std::vector<uint8_t> fst;
    fst.insert(fst.end(), {'F', 'S', 'T', 0});
    PutBE32(fst, 0x20);
    PutBE32(fst, 7);
    fst.resize(fst.size() + 0x14, 0);

    uint32_t contentOffset = 0;
    for (int id = 0; id < 7; id++) {
        const Content& content = contents[id];
        uint32_t fstContentSize = static_cast<uint32_t>(content.encryptedSize / 0x8000);
        uint32_t written = fstContentSize;
        uint8_t flag = 0;
        if (content.hashed) {
            flag = 2;
            const int64_t value = static_cast<int64_t>(fstContentSize) -
                                  ((static_cast<int64_t>(fstContentSize) / 64) + 1) * 2;
            written = static_cast<uint32_t>(value < 0 ? 0 : value);
        } else {
            flag = 1;
        }
        const uint32_t headerOffset = contentOffset;
        if (content.isFst) {
            flag = 0;
            if (fstContentSize == 1) {
                fstContentSize = 0;
            }
            contentOffset += fstContentSize + 2;
            written = 0;
        } else {
            contentOffset += fstContentSize;
        }
        PutBE32(fst, headerOffset);
        PutBE32(fst, written);
        PutBE64(fst, content.parentTitleId);
        PutBE32(fst, content.groupId);
        fst.push_back(flag);
        fst.resize(fst.size() + (0x20 - 0x15), 0);
    }

    std::function<void(const FstNode&)> writeEntry = [&](const FstNode& node) {
        if (node.entryOffset == 0) {
            fst.push_back(0x01);
            fst.resize(fst.size() + 7, 0);
            PutBE32(fst, totalEntries);
            fst.resize(fst.size() + 4, 0);
        } else {
            fst.push_back(node.isDir ? 0x01 : 0x00);
            fst.push_back(static_cast<uint8_t>((node.nameOffset >> 16) & 0xFF));
            fst.push_back(static_cast<uint8_t>((node.nameOffset >> 8) & 0xFF));
            fst.push_back(static_cast<uint8_t>(node.nameOffset & 0xFF));
            if (node.isDir) {
                PutBE32(fst, node.parentOffset);
                PutBE32(fst, node.nextOffset);
            } else {
                PutBE32(fst, node.offsetInContent >> 5);
                PutBE32(fst, node.size);
            }
            PutBE16(fst, node.flags);
            PutBE16(fst, static_cast<uint16_t>(node.contentId));
        }
        for (const auto& child : node.children) {
            writeEntry(child);
        }
    };
    writeEntry(root);
    fst.insert(fst.end(), strings.begin(), strings.end());
    fst.resize(AlignUp(fst.size(), 0x8000), 0);

    contents[0].plain = fst;
    contents[0].encryptedSize = fst.size();
    Sha1(fst.data(), fst.size(), contents[0].hash);

    // Content records and content info for the TMD.
    std::vector<uint8_t> contentRecords;
    contentRecords.reserve(7 * 0x30);
    for (int id = 0; id < 7; id++) {
        const Content& content = contents[id];
        PutBE32(contentRecords, static_cast<uint32_t>(content.id));
        PutBE16(contentRecords, static_cast<uint16_t>(content.id));
        PutBE16(contentRecords, content.hashed ? 0x2003 : 0x2001);
        PutBE64(contentRecords, content.encryptedSize);
        contentRecords.insert(contentRecords.end(), content.hash, content.hash + 0x20);
    }

    std::vector<uint8_t> contentInfos(64 * 0x24, 0);
    uint8_t recordsHash[32];
    Sha256(contentRecords.data(), contentRecords.size(), recordsHash);
    WriteBE16(contentInfos.data() + 0, 0);
    WriteBE16(contentInfos.data() + 2, 7);
    std::memcpy(contentInfos.data() + 4, recordsHash, 32);
    uint8_t infosHash[32];
    Sha256(contentInfos.data(), contentInfos.size(), infosHash);

    std::vector<uint8_t> tmd;
    tmd.reserve(0x204 + contentInfos.size() + contentRecords.size());
    PutBE32(tmd, 0x00010004);
    tmd.resize(tmd.size() + 0x100, 0);
    tmd.resize(tmd.size() + 0x3C, 0);
    const char* tmdIssuer = "Root-CA00000003-CP0000000b";
    tmd.insert(tmd.end(), tmdIssuer, tmdIssuer + std::strlen(tmdIssuer));
    tmd.resize(tmd.size() + (0x40 - std::strlen(tmdIssuer)), 0);
    tmd.push_back(0x01);
    tmd.push_back(0x00);
    tmd.push_back(0x00);
    tmd.push_back(0x00);
    PutBE64(tmd, 0x000500101000400AULL);
    PutBE64(tmd, titleId);
    PutBE32(tmd, 0x000100);
    PutBE16(tmd, static_cast<uint16_t>((titleId >> 8) & 0xFFFF));
    PutBE32(tmd, 0x80000000);
    PutBE32(tmd, 0);
    PutBE32(tmd, 0);
    tmd.resize(tmd.size() + 50, 0);
    PutBE32(tmd, 0);
    PutBE16(tmd, 0);
    PutBE16(tmd, 7);
    PutBE16(tmd, 0);
    tmd.resize(tmd.size() + 2, 0);
    tmd.insert(tmd.end(), infosHash, infosHash + 32);
    tmd.insert(tmd.end(), contentInfos.begin(), contentInfos.end());
    tmd.insert(tmd.end(), contentRecords.begin(), contentRecords.end());

    // Ticket.
    uint8_t titleKey[16];
    FillRandom(titleKey, 16);
    uint8_t ticketIv[16] = {0};
    WriteBE64(ticketIv, titleId);
    uint8_t encryptedKey[16];
    if (!AesCbcEncrypt(commonKey, ticketIv, titleKey, encryptedKey, 16)) {
        error = "Could not encrypt the title key.";
        return false;
    }

    std::vector<uint8_t> tik;
    PutBE32(tik, 0x00010004);
    uint8_t randomData[0x100];
    FillRandom(randomData, sizeof(randomData));
    tik.insert(tik.end(), randomData, randomData + sizeof(randomData));
    tik.resize(tik.size() + 0x3C, 0);
    const std::vector<uint8_t> tikIssuer = HexBytes(
        "526F6F742D434130303030303030332D58533030303030303063000000000000");
    tik.insert(tik.end(), tikIssuer.begin(), tikIssuer.end());
    tik.resize(tik.size() + 0x5C, 0);
    tik.push_back(0x01);
    tik.push_back(0x00);
    tik.push_back(0x00);
    tik.insert(tik.end(), encryptedKey, encryptedKey + 16);
    tik.push_back(0x00);
    tik.push_back(0x00);
    tik.push_back(0x05);
    uint8_t random6[6];
    FillRandom(random6, sizeof(random6));
    tik.insert(tik.end(), random6, random6 + sizeof(random6));
    tik.resize(tik.size() + 4, 0);
    PutBE64(tik, titleId);
    const std::vector<uint8_t> tikTail = HexBytes("00000011000000000000000000000005");
    tik.insert(tik.end(), tikTail.begin(), tikTail.end());
    tik.resize(tik.size() + 0xB0, 0);
    const std::vector<uint8_t> tikTemplate = HexBytes(
        "00010014000000AC000000140001001400000000000000280000000100000084000000840003000000000000FFFFFF01");
    tik.insert(tik.end(), tikTemplate.begin(), tikTemplate.end());
    tik.resize(tik.size() + 0x7C, 0);

    // Certificate chain.
    std::vector<uint8_t> cert(0xA00, 0);
    WriteBE32(cert.data() + 0x000, 0x00010003);
    WriteBE32(cert.data() + 0x400, 0x00010004);
    WriteBE32(cert.data() + 0x700, 0x00010004);
    const std::vector<uint8_t> certRootName = HexBytes("526F6F74000000000000000000000000");
    const std::vector<uint8_t> certCa = HexBytes("00000001434130303030303030330000");
    const std::vector<uint8_t> certRootCa = HexBytes("526F6F742D4341303030303030303300");
    const std::vector<uint8_t> certCp = HexBytes("00000001435030303030303030620000");
    const std::vector<uint8_t> certXs = HexBytes("00000001585330303030303030630000");
    std::memcpy(cert.data() + 0x240, certRootName.data(), certRootName.size());
    std::memcpy(cert.data() + 0x280, certCa.data(), certCa.size());
    std::memcpy(cert.data() + 0x540, certRootCa.data(), certRootCa.size());
    std::memcpy(cert.data() + 0x580, certCp.data(), certCp.size());
    std::memcpy(cert.data() + 0x840, certRootCa.data(), certRootCa.size());
    std::memcpy(cert.data() + 0x880, certXs.data(), certXs.size());

    if (cancel.load()) {
        error = "Cancelled.";
        return false;
    }

    if (!WriteFileData(request.outDirReal + "/title.tmd", tmd.data(), tmd.size(), error) ||
        !WriteFileData(request.outDirReal + "/title.tik", tik.data(), tik.size(), error) ||
        !WriteFileData(request.outDirReal + "/title.cert", cert.data(), cert.size(), error)) {
        return false;
    }

    // Writes the content files.
    for (int id = 0; id < 7; id++) {
        if (cancel.load()) {
            error = "Cancelled.";
            return false;
        }
        const Content& content = contents[id];
        char fileName[32];
        std::snprintf(fileName, sizeof(fileName), "%08X.app", id);
        const std::string outPath = request.outDirReal + "/" + fileName;
        FILE* out = std::fopen(outPath.c_str(), "wb");
        if (!out) {
            error = "Could not write a title content file.";
            return false;
        }
        bool ok = true;
        if (content.hashed) {
            char h3Name[32];
            std::snprintf(h3Name, sizeof(h3Name), "%08X.h3", id);
            std::vector<uint8_t> h3Bytes;
            h3Bytes.reserve(content.h3.size() * 20);
            for (const auto& hash : content.h3) {
                h3Bytes.insert(h3Bytes.end(), hash.begin(), hash.end());
            }
            if (!WriteFileData(request.outDirReal + "/" + h3Name, h3Bytes.data(), h3Bytes.size(), error)) {
                std::fclose(out);
                return false;
            }

            std::vector<uint8_t> plainBlock(kBlockSize);
            std::vector<uint8_t> encHeader(kHashHeaderSize);
            std::vector<uint8_t> encData(kBlockSize);
            std::vector<uint8_t> outBlock(0x10000);
            uint8_t headerIv[16] = {0};
            headerIv[0] = static_cast<uint8_t>((id >> 8) & 0xFF);
            headerIv[1] = static_cast<uint8_t>(id & 0xFF);

            for (size_t b = 0; b < content.h0.size(); b++) {
                if (cancel.load()) {
                    ok = false;
                    error = "Cancelled.";
                    break;
                }
                std::vector<uint8_t> header(kHashHeaderSize, 0);
                const size_t h0Start = (b / 16) * 16;
                for (size_t i = 0; i < 16; i++) {
                    const size_t index = h0Start + i;
                    if (index < content.h0.size()) {
                        std::memcpy(header.data() + i * 20, content.h0[index].data(), 20);
                    }
                }
                const size_t h1Start = (b / 256) * 16;
                for (size_t i = 0; i < 16; i++) {
                    const size_t index = h1Start + i;
                    if (index < content.h1.size()) {
                        std::memcpy(header.data() + 0x140 + i * 20, content.h1[index].data(), 20);
                    }
                }
                const size_t h2Start = (b / 4096) * 16;
                for (size_t i = 0; i < 16; i++) {
                    const size_t index = h2Start + i;
                    if (index < content.h2.size()) {
                        std::memcpy(header.data() + 0x280 + i * 20, content.h2[index].data(), 20);
                    }
                }
                header[1] ^= static_cast<uint8_t>(id);
                if (!AesCbcEncrypt(titleKey, headerIv, header.data(), encHeader.data(), kHashHeaderSize)) {
                    ok = false;
                    error = "Could not encrypt the title content.";
                    break;
                }
                header[1] ^= static_cast<uint8_t>(id);

                std::memset(plainBlock.data(), 0, kBlockSize);
                const size_t start = b * kBlockSize;
                if (start < content.plain.size()) {
                    const size_t count = std::min(kBlockSize, content.plain.size() - start);
                    std::memcpy(plainBlock.data(), content.plain.data() + start, count);
                }
                uint8_t dataIv[16];
                std::memcpy(dataIv, header.data() + (b % 16) * 20, 16);
                if (!AesCbcEncrypt(titleKey, dataIv, plainBlock.data(), encData.data(), kBlockSize)) {
                    ok = false;
                    error = "Could not encrypt the title content.";
                    break;
                }
                std::memcpy(outBlock.data(), encHeader.data(), kHashHeaderSize);
                std::memcpy(outBlock.data() + kHashHeaderSize, encData.data(), kBlockSize);
                if (std::fwrite(outBlock.data(), 1, outBlock.size(), out) != outBlock.size()) {
                    ok = false;
                    error = "Could not write a title content file.";
                    break;
                }
            }
        } else {
            size_t padded = AlignUp(content.plain.size(), 0x8000);
            if (padded == 0) {
                padded = 0x8000;
            }
            std::vector<uint8_t> plain(padded, 0);
            if (!content.plain.empty()) {
                std::memcpy(plain.data(), content.plain.data(), content.plain.size());
            }
            std::vector<uint8_t> encrypted(padded);
            uint8_t iv[16] = {0};
            iv[0] = static_cast<uint8_t>((id >> 8) & 0xFF);
            iv[1] = static_cast<uint8_t>(id & 0xFF);
            if (!AesCbcEncrypt(titleKey, iv, plain.data(), encrypted.data(), padded)) {
                ok = false;
                error = "Could not encrypt the title content.";
            } else if (std::fwrite(encrypted.data(), 1, encrypted.size(), out) != encrypted.size()) {
                ok = false;
                error = "Could not write a title content file.";
            }
        }
        if (std::fclose(out) != 0 && ok) {
            ok = false;
            error = "Could not write a title content file.";
        }
        if (!ok) {
            return false;
        }
        percent.store(static_cast<int>((id + 1) * 100 / 7));
    }

    return true;
}

}

#include "FileManagerScreen.hpp"
#include "../audio/Sfx.hpp"
#include "../utils/network/FtpServer.hpp"
#include "../utils/ui/Keyboard.hpp"

#include <coreinit/mcp.h>
#include <nn/acp.h>
#include <malloc.h>
#include <sysapp/launch.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr int GAME_COLS      = 3;
constexpr int GAME_ROWS      = 3;
constexpr int GAME_TILE_W    = 555;
constexpr int GAME_TILE_H    = 232;
constexpr int GAME_GAP_X     = 15;
constexpr int GAME_GAP_Y     = 15;
constexpr int GAME_GRID_LEFT = 112;
constexpr int GAME_GRID_TOP  = 160;
constexpr int GAME_ICON_SIZE = 172;
constexpr int GAME_ICON_LEFT = 30;
constexpr int GAME_ICON_TOP  = 30;
constexpr int GAME_TEXT_LEFT = 222;
constexpr int GAME_NAME_SIZE = 28;
constexpr int GAME_INFO_SIZE = 24;

std::string LowerText(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

int CompareNames(const std::string& a, const std::string& b) {
    const std::string lowerA = LowerText(a);
    const std::string lowerB = LowerText(b);
    if (lowerA < lowerB) return -1;
    if (lowerA > lowerB) return 1;
    return 0;
}

bool GameMatchesQuery(const uint64_t titleId, const std::string& name,
                      const std::string& publisher, const std::string& device,
                      const std::string& query) {
    if (query.empty()) {
        return true;
    }
    char idText[17];
    std::snprintf(idText, sizeof(idText), "%08X%08X",
                  static_cast<uint32_t>(titleId >> 32),
                  static_cast<uint32_t>(titleId & 0xFFFFFFFFULL));
    const std::string needle = LowerText(query);
    return LowerText(name).find(needle) != std::string::npos ||
           LowerText(publisher).find(needle) != std::string::npos ||
           LowerText(device).find(needle) != std::string::npos ||
           LowerText(idText).find(needle) != std::string::npos;
}

std::string GameCachePath() {
    return "fs:/vol/external01/wiiu/apps/Cafe-Xplorer/gamecache.txt";
}

std::string SanitizeGameField(std::string text) {
    for (char& c : text) {
        if (c == '\t' || c == '\r' || c == '\n') {
            c = ' ';
        }
    }
    return text;
}

void LoadGameCache(std::map<uint64_t, std::pair<std::string, std::string>>& cache) {
    cache.clear();
    std::ifstream file(GameCachePath());
    if (!file.is_open()) {
        return;
    }
    std::string line;
    while (std::getline(file, line)) {
        if (line.empty()) {
            continue;
        }
        const size_t tab1 = line.find('\t');
        if (tab1 == std::string::npos || tab1 == 0) {
            continue;
        }
        const std::string idText = line.substr(0, tab1);
        char* end = nullptr;
        const unsigned long long id = std::strtoull(idText.c_str(), &end, 16);
        if (!end || end == idText.c_str() || *end != '\0') {
            continue;
        }
        std::string name;
        std::string publisher;
        const size_t tab2 = line.find('\t', tab1 + 1);
        if (tab2 == std::string::npos) {
            name = line.substr(tab1 + 1);
        } else {
            name = line.substr(tab1 + 1, tab2 - tab1 - 1);
            publisher = line.substr(tab2 + 1);
        }
        if (name.empty()) {
            continue;
        }
        cache[static_cast<uint64_t>(id)] = {name, publisher};
    }
}

std::string MapVolPathToFs(const std::string& path) {
    struct Prefix {
        const char* vol;
        const char* fs;
    };
    static const Prefix prefixes[] = {
        {"/vol/storage_usb01/", "storage_usb01:/"},
        {"/vol/storage_usb02/", "storage_usb02:/"},
        {"/vol/storage_mlc01/", "storage_mlc:/"},
        {"/vol/storage_slc01/", "storage_slc:/"},
    };
    for (const Prefix& prefix : prefixes) {
        const size_t len = std::strlen(prefix.vol);
        if (path.compare(0, len, prefix.vol) == 0) {
            return std::string(prefix.fs) + path.substr(len);
        }
    }
    return path;
}

bool ReadFileBytes(const std::string& path, std::vector<uint8_t>& out) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) {
        return false;
    }
    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    if (size <= 0 || size > 4 * 1024 * 1024) {
        std::fclose(file);
        return false;
    }
    std::fseek(file, 0, SEEK_SET);
    out.resize(static_cast<size_t>(size));
    const size_t read = std::fread(out.data(), 1, out.size(), file);
    std::fclose(file);
    if (read != out.size()) {
        out.clear();
        return false;
    }
    return true;
}

SDL_Surface* DecodeTgaSurface(const std::vector<uint8_t>& data) {
    if (data.size() < 18) {
        return nullptr;
    }
    const uint8_t idLength = data[0];
    const uint8_t imageType = data[2];
    if (imageType != 2 && imageType != 10) {
        return nullptr;
    }
    const int width = data[12] | (data[13] << 8);
    const int height = data[14] | (data[15] << 8);
    const int bpp = data[16];
    if (width <= 0 || height <= 0 || (bpp != 24 && bpp != 32)) {
        return nullptr;
    }
    const int bytesPerPixel = bpp / 8;
    const bool topOrigin = (data[17] & 0x20) != 0;
    const size_t pixelCount = static_cast<size_t>(width) * height;
    size_t pos = 18u + idLength;
    if (pos > data.size()) {
        return nullptr;
    }

    std::vector<uint32_t> pixels(pixelCount);
    size_t out = 0;
    auto readPixel = [&](uint32_t& value) -> bool {
        if (pos + bytesPerPixel > data.size()) {
            return false;
        }
        const uint8_t blue = data[pos];
        const uint8_t green = data[pos + 1];
        const uint8_t red = data[pos + 2];
        const uint8_t alpha = (bytesPerPixel == 4) ? data[pos + 3] : 255;
        pos += bytesPerPixel;
        value = (static_cast<uint32_t>(alpha) << 24) |
                (static_cast<uint32_t>(red) << 16) |
                (static_cast<uint32_t>(green) << 8) |
                static_cast<uint32_t>(blue);
        return true;
    };

    if (imageType == 2) {
        for (; out < pixelCount; out++) {
            if (!readPixel(pixels[out])) {
                return nullptr;
            }
        }
    } else {
        while (out < pixelCount) {
            if (pos >= data.size()) {
                return nullptr;
            }
            const uint8_t packet = data[pos++];
            const size_t count = static_cast<size_t>(packet & 0x7F) + 1;
            if (packet & 0x80) {
                uint32_t value = 0;
                if (!readPixel(value)) {
                    return nullptr;
                }
                for (size_t i = 0; i < count && out < pixelCount; i++) {
                    pixels[out++] = value;
                }
            } else {
                for (size_t i = 0; i < count && out < pixelCount; i++) {
                    if (!readPixel(pixels[out])) {
                        return nullptr;
                    }
                    out++;
                }
            }
        }
    }

    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(
        0, width, height, 32, SDL_PIXELFORMAT_RGBA32);
    if (!surface) {
        return nullptr;
    }
    if (SDL_LockSurface(surface) != 0) {
        SDL_FreeSurface(surface);
        return nullptr;
    }
    auto* base = static_cast<uint8_t*>(surface->pixels);
    for (int y = 0; y < height; y++) {
        const int sourceY = topOrigin ? y : (height - 1 - y);
        const uint32_t* row = &pixels[static_cast<size_t>(sourceY) * width];
        auto* target = reinterpret_cast<uint32_t*>(base + y * surface->pitch);
        for (int x = 0; x < width; x++) {
            const uint32_t p = row[x];
            target[x] = SDL_MapRGBA(surface->format,
                                    (p >> 16) & 0xFF, (p >> 8) & 0xFF,
                                    p & 0xFF, (p >> 24) & 0xFF);
        }
    }
    SDL_UnlockSurface(surface);
    return surface;
}

bool GameTileIndex(int x, int y, int scrollRow, size_t count, size_t& index) {
    if (x < GAME_GRID_LEFT || y < GAME_GRID_TOP) {
        return false;
    }
    const int relX = x - GAME_GRID_LEFT;
    const int relY = y - GAME_GRID_TOP;
    const int col = relX / (GAME_TILE_W + GAME_GAP_X);
    const int visibleRow = relY / (GAME_TILE_H + GAME_GAP_Y);
    if (col < 0 || col >= GAME_COLS || visibleRow < 0 || visibleRow >= GAME_ROWS) {
        return false;
    }
    const int tileX = GAME_GRID_LEFT + col * (GAME_TILE_W + GAME_GAP_X);
    const int tileY = GAME_GRID_TOP + visibleRow * (GAME_TILE_H + GAME_GAP_Y);
    if (x < tileX || x >= tileX + GAME_TILE_W || y < tileY || y >= tileY + GAME_TILE_H) {
        return false;
    }
    const int row = scrollRow + visibleRow;
    const size_t candidate = static_cast<size_t>(row * GAME_COLS + col);
    if (candidate >= count) {
        return false;
    }
    index = candidate;
    return true;
}

}

void FileManagerScreen::OpenGamesView() {
    mGamesView = true;
    mTouchTracking = false;
    mTouchScrolling = false;
    mPointerHint = -1;
    mPointerHintButton = 0;
    mGameOptionsOpen = false;
    mGameOptionRow = GAME_OPT_FILTER;
    mGameFilter = GAME_FILTER_ALL;
    mGameSort = GAME_SORT_NAME;
    mGameOrder = GAME_ORDER_ASCENDING;
    mGameQuery.clear();
    mGameVisible.clear();
    mGameSelected = 0;
    mGameScroll = 0;
    mLastUpdateTick = 0;
    mHoldTimer = 0.0f;
    mRepeatAccum = 0.0f;
    RefreshHomebrewGames();
    EnsureGameVisible();
}

void FileManagerScreen::CloseGamesView() {
    if (mGameCacheDirty) {
        SaveGameCache();
    }
    if (mGameAcpOwned) {
        ACPFinalize();
        mGameAcpOwned = false;
    }
    mPendingGameMeta.clear();
    mGamesView = false;
    mGameOptionsOpen = false;
    mTouchTracking = false;
    mTouchScrolling = false;
    mPointerHint = -1;
    mPointerHintButton = 0;
    for (GameEntry& game : mHomebrewGames) {
        if (game.iconTexture) {
            SDL_DestroyTexture(game.iconTexture);
            game.iconTexture = nullptr;
        }
    }
    mHomebrewGames.clear();
    mGameVisible.clear();
    mGameSelected = 0;
    mGameScroll = 0;
    mGameCacheDirty = false;
}

void FileManagerScreen::RefreshHomebrewGames() {
    if (mGameCacheDirty) {
        SaveGameCache();
    }
    if (mGameAcpOwned) {
        ACPFinalize();
        mGameAcpOwned = false;
    }
    mPendingGameMeta.clear();
    for (GameEntry& game : mHomebrewGames) {
        if (game.iconTexture) {
            SDL_DestroyTexture(game.iconTexture);
            game.iconTexture = nullptr;
        }
    }
    mHomebrewGames.clear();
    mGameVisible.clear();
    mGameSelected = 0;
    mGameScroll = 0;
    mGameCacheDirty = false;

    const int32_t handle = MCP_Open();
    if (handle < 0) {
        return;
    }
    const uint32_t count = MCP_TitleCount(handle);
    if (count == 0) {
        MCP_Close(handle);
        return;
    }
    std::vector<MCPTitleListType> list(count);
    uint32_t fetched = count;
    MCP_TitleList(handle, &fetched, list.data(),
                  static_cast<uint32_t>(list.size() * sizeof(MCPTitleListType)));
    MCP_Close(handle);
    if (fetched > list.size()) {
        fetched = static_cast<uint32_t>(list.size());
    }

    std::map<uint64_t, std::pair<std::string, std::string>> cache;
    LoadGameCache(cache);

    for (uint32_t i = 0; i < fetched; i++) {
        const MCPTitleListType& info = list[i];
        if (info.appType != MCP_APP_TYPE_GAME && info.appType != MCP_APP_TYPE_GAME_WII) {
            continue;
        }
        const uint64_t high = info.titleId >> 32;
        if (high != 0x00050000ULL && high != 0x00050002ULL) {
            continue;
        }
        const std::string indexed(info.indexedDevice,
                                  strnlen(info.indexedDevice, sizeof(info.indexedDevice)));
        const std::string path(info.path, strnlen(info.path, sizeof(info.path)));
        const std::string lowerIndexed = LowerText(indexed);
        const std::string lowerPath = LowerText(path);
        std::string device;
        if (lowerIndexed.find("usb") != std::string::npos ||
            lowerPath.find("usb") != std::string::npos) {
            device = "USB";
        } else if (lowerIndexed.find("mlc") != std::string::npos ||
                   lowerPath.find("mlc") != std::string::npos) {
            device = "NAND";
        } else {
            continue;
        }

        GameEntry game;
        game.titleId = info.titleId;
        game.appType = static_cast<uint32_t>(info.appType);
        game.titleInfo = info;
        game.device = device;
        char idText[17];
        std::snprintf(idText, sizeof(idText), "%08X%08X",
                      static_cast<uint32_t>(info.titleId >> 32),
                      static_cast<uint32_t>(info.titleId & 0xFFFFFFFFULL));
        game.name = idText;
        auto cached = cache.find(info.titleId);
        if (cached != cache.end()) {
            game.name = cached->second.first;
            game.publisher = cached->second.second;
        } else {
            game.metaPending = true;
        }
        mHomebrewGames.push_back(std::move(game));
    }

    std::sort(mHomebrewGames.begin(), mHomebrewGames.end(),
              [](const GameEntry& a, const GameEntry& b) {
                  const int cmp = CompareNames(a.name, b.name);
                  if (cmp != 0) return cmp < 0;
                  return a.titleId < b.titleId;
              });
    for (size_t i = 0; i < mHomebrewGames.size(); i++) {
        if (mHomebrewGames[i].metaPending) {
            mPendingGameMeta.push_back(i);
            mGameCacheDirty = true;
        }
    }
    RebuildGamesVisible();
}

void FileManagerScreen::RebuildGamesVisible(uint64_t keepTitleId) {
    if (keepTitleId == 0 && mGameSelected < mGameVisible.size() &&
        mGameVisible[mGameSelected] < mHomebrewGames.size()) {
        keepTitleId = mHomebrewGames[mGameVisible[mGameSelected]].titleId;
    }

    mGameVisible.clear();
    for (size_t i = 0; i < mHomebrewGames.size(); i++) {
        const GameEntry& game = mHomebrewGames[i];
        const uint64_t high = game.titleId >> 32;
        if (mGameFilter == GAME_FILTER_WIIU &&
            (game.appType != MCP_APP_TYPE_GAME || high != 0x00050000ULL)) {
            continue;
        }
        if (mGameFilter == GAME_FILTER_WII && game.appType != MCP_APP_TYPE_GAME_WII) {
            continue;
        }
        if (mGameFilter == GAME_FILTER_NAND && game.device != "NAND") {
            continue;
        }
        if (mGameFilter == GAME_FILTER_USB && game.device != "USB") {
            continue;
        }
        if (!GameMatchesQuery(game.titleId, game.name, game.publisher, game.device, mGameQuery)) {
            continue;
        }
        mGameVisible.push_back(i);
    }

    std::stable_sort(mGameVisible.begin(), mGameVisible.end(),
                     [this](size_t lhsIndex, size_t rhsIndex) {
                         const GameEntry& lhs = mHomebrewGames[lhsIndex];
                         const GameEntry& rhs = mHomebrewGames[rhsIndex];
                         int cmp = 0;
                         switch (mGameSort) {
                             case GAME_SORT_PUBLISHER:
                                 cmp = CompareNames(lhs.publisher, rhs.publisher);
                                 break;
                             case GAME_SORT_DEVICE:
                                 cmp = CompareNames(lhs.device, rhs.device);
                                 break;
                             case GAME_SORT_ID:
                                 cmp = (lhs.titleId < rhs.titleId) ? -1
                                     : (lhs.titleId > rhs.titleId ? 1 : 0);
                                 break;
                             case GAME_SORT_NAME:
                             default:
                                 cmp = CompareNames(lhs.name, rhs.name);
                                 break;
                         }
                         if (cmp == 0) {
                             return lhs.titleId < rhs.titleId;
                         }
                         return (mGameOrder == GAME_ORDER_ASCENDING) ? (cmp < 0) : (cmp > 0);
                     });

    mGameSelected = 0;
    if (keepTitleId != 0) {
        for (size_t i = 0; i < mGameVisible.size(); i++) {
            if (mHomebrewGames[mGameVisible[i]].titleId == keepTitleId) {
                mGameSelected = i;
                break;
            }
        }
    }
    if (mGameSelected >= mGameVisible.size()) {
        mGameSelected = mGameVisible.empty() ? 0 : mGameVisible.size() - 1;
    }
    mGameScroll = 0;
    EnsureGameVisible();
}

void FileManagerScreen::ProcessGameMetadata() {
    if (mPendingGameMeta.empty()) {
        if (mGameAcpOwned) {
            ACPFinalize();
            mGameAcpOwned = false;
        }
        if (mGameCacheDirty) {
            SaveGameCache();
        }
        return;
    }
    if (!mGameAcpOwned && !FtpServer::IsRunning()) {
        ACPInitialize();
        mGameAcpOwned = true;
    }

    alignas(0x40) static ACPMetaXml meta;
    const size_t index = mPendingGameMeta.back();
    mPendingGameMeta.pop_back();
    if (index < mHomebrewGames.size()) {
        GameEntry& game = mHomebrewGames[index];
        std::memset(&meta, 0, sizeof(ACPMetaXml));
        if (ACPGetTitleMetaXml(game.titleId, &meta) == 0) {
            if (meta.longname_en[0] != '\0') {
                game.name = meta.longname_en;
            } else if (meta.shortname_en[0] != '\0') {
                game.name = meta.shortname_en;
            }
            if (meta.publisher_en[0] != '\0') {
                game.publisher = meta.publisher_en;
            }
            game.metaPending = false;
            mGameCacheDirty = true;
        }
    }

    if (mPendingGameMeta.empty()) {
        if (mGameAcpOwned) {
            ACPFinalize();
            mGameAcpOwned = false;
        }
        const uint64_t selectedId =
            (mGameSelected < mGameVisible.size() &&
             mGameVisible[mGameSelected] < mHomebrewGames.size())
                ? mHomebrewGames[mGameVisible[mGameSelected]].titleId
                : 0;
        std::sort(mHomebrewGames.begin(), mHomebrewGames.end(),
                  [](const GameEntry& a, const GameEntry& b) {
                      const int cmp = CompareNames(a.name, b.name);
                      if (cmp != 0) return cmp < 0;
                      return a.titleId < b.titleId;
                  });
        RebuildGamesVisible(selectedId);
        if (mGameCacheDirty) {
            SaveGameCache();
        }
    }
}

void FileManagerScreen::SaveGameCache() {
    std::map<uint64_t, std::pair<std::string, std::string>> cache;
    LoadGameCache(cache);
    for (const GameEntry& game : mHomebrewGames) {
        if (game.metaPending) {
            continue;
        }
        cache[game.titleId] = {SanitizeGameField(game.name), SanitizeGameField(game.publisher)};
    }
    std::ofstream file(GameCachePath(), std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
        return;
    }
    for (const auto& item : cache) {
        char idText[17];
        std::snprintf(idText, sizeof(idText), "%016llX",
                      static_cast<unsigned long long>(item.first));
        file << idText << '\t' << item.second.first << '\t' << item.second.second << '\n';
    }
    file.close();
    mGameCacheDirty = false;
}

void FileManagerScreen::EnsureGameVisible() {
    if (mGameVisible.empty()) {
        mGameSelected = 0;
        mGameScroll = 0;
        return;
    }
    if (mGameSelected >= mGameVisible.size()) {
        mGameSelected = mGameVisible.size() - 1;
    }
    const int totalRows = static_cast<int>((mGameVisible.size() + GAME_COLS - 1) / GAME_COLS);
    const int maxScroll = std::max(0, totalRows - GAME_ROWS);
    const int selectedRow = static_cast<int>(mGameSelected) / GAME_COLS;
    if (selectedRow < mGameScroll) {
        mGameScroll = selectedRow;
    } else if (selectedRow >= mGameScroll + GAME_ROWS) {
        mGameScroll = selectedRow - GAME_ROWS + 1;
    }
    mGameScroll = std::clamp(mGameScroll, 0, maxScroll);
}

void FileManagerScreen::GameScrollBy(int rows) {
    if (mGameVisible.empty()) {
        return;
    }
    const int totalRows = static_cast<int>((mGameVisible.size() + GAME_COLS - 1) / GAME_COLS);
    const int maxScroll = std::max(0, totalRows - GAME_ROWS);
    const int next = std::clamp(mGameScroll + rows, 0, maxScroll);
    if (next == mGameScroll) {
        return;
    }
    mGameScroll = next;
    const int selectedRow = static_cast<int>(mGameSelected) / GAME_COLS;
    const int clampedRow = std::clamp(selectedRow, mGameScroll, mGameScroll + GAME_ROWS - 1);
    const int col = static_cast<int>(mGameSelected) % GAME_COLS;
    const size_t index = static_cast<size_t>(clampedRow * GAME_COLS + col);
    if (index < mGameVisible.size()) {
        mGameSelected = index;
    }
}

void FileManagerScreen::MoveGameSelection(int dx, int dy) {
    if (mGameVisible.empty()) {
        return;
    }
    const int count = static_cast<int>(mGameVisible.size());
    int index = static_cast<int>(mGameSelected);
    const int col = index % GAME_COLS;
    const int row = index / GAME_COLS;
    if (dx != 0) {
        const int nextCol = col + dx;
        if (nextCol < 0 || nextCol >= GAME_COLS) {
            return;
        }
        const int nextIndex = row * GAME_COLS + nextCol;
        if (nextIndex >= count) {
            return;
        }
        index = nextIndex;
    }
    if (dy != 0) {
        const int nextRow = row + dy;
        if (nextRow < 0) {
            return;
        }
        const int nextIndex = nextRow * GAME_COLS + col;
        if (nextIndex >= count) {
            return;
        }
        index = nextIndex;
    }
    if (index == static_cast<int>(mGameSelected)) {
        return;
    }
    mGameSelected = static_cast<size_t>(index);
    sfx::play(sfx::Id::Move);
    EnsureGameVisible();
}

void FileManagerScreen::GamesHover(int x, int y) {
    size_t index = 0;
    if (GameTileIndex(x, y, mGameScroll, mGameVisible.size(), index)) {
        mGameSelected = index;
    }
}

void FileManagerScreen::ApplyGamesTouch(Input& input) {
    const int tx = input.data.touchX;
    const int ty = input.data.touchY;

    if (mGameOptionsOpen) {
        mTouchTracking = false;
        mTouchScrolling = false;
        if (!input.data.touchPressed) {
            return;
        }
        const int width = 620;
        const int rowH = 92;
        const int height = 120 + GAME_OPT_COUNT * rowH;
        const int x = static_cast<int>(Gfx::SCREEN_WIDTH) - width - 40;
        const int y = 110;
        if (ty >= static_cast<int>(Gfx::SCREEN_HEIGHT) - BOTTOM_BAR_HEIGHT) {
            return;
        }
        if (tx < x || tx >= x + width || ty < y || ty >= y + height) {
            input.data.buttons_d |= Input::BUTTON_B;
            return;
        }
        for (int row = 0; row < GAME_OPT_COUNT; row++) {
            const int rowY = y + 96 + row * rowH;
            if (ty < rowY || ty >= rowY + rowH - 16) {
                continue;
            }
            if (row != mGameOptionRow) {
                mGameOptionRow = row;
                sfx::play(sfx::Id::Move);
                return;
            }
            if (row == GAME_OPT_SEARCH) {
                input.data.buttons_d |= Input::BUTTON_A;
                return;
            }
            input.data.buttons_d |= (tx > x + width / 2) ? Input::BUTTON_RIGHT : Input::BUTTON_LEFT;
            return;
        }
        return;
    }

    if (input.data.touchPressed) {
        mTouchTracking = (ty >= GAME_GRID_TOP &&
                          ty < static_cast<int>(Gfx::SCREEN_HEIGHT) - BOTTOM_BAR_HEIGHT);
        mTouchScrolling = false;
        mTouchStartY = ty;
        mTouchLastY = ty;
        mTouchAccum = 0;
        mTouchTapIndex = mGameVisible.size();
        size_t index = 0;
        if (mTouchTracking &&
            GameTileIndex(tx, ty, mGameScroll, mGameVisible.size(), index)) {
            mTouchTapIndex = index;
        }
        return;
    }

    if (!mTouchTracking) {
        return;
    }

    if (!input.data.touched) {
        if (!mTouchScrolling && mTouchTapIndex < mGameVisible.size()) {
            mGameSelected = mTouchTapIndex;
            EnsureGameVisible();
            input.data.buttons_d |= Input::BUTTON_A;
        }
        mTouchTracking = false;
        mTouchScrolling = false;
        mTouchTapIndex = 0;
        return;
    }

    const int travel = ty - mTouchStartY;
    if (!mTouchScrolling) {
        if (travel > -20 && travel < 20) {
            return;
        }
        mTouchScrolling = true;
        mTouchLastY = mTouchStartY;
        mTouchAccum = 0;
    }

    mTouchAccum += ty - mTouchLastY;
    mTouchLastY = ty;
    const int step = GAME_TILE_H + GAME_GAP_Y;
    while (mTouchAccum <= -step) {
        mTouchAccum += step;
        GameScrollBy(1);
    }
    while (mTouchAccum >= step) {
        mTouchAccum -= step;
        GameScrollBy(-1);
    }
}

void FileManagerScreen::LaunchHomebrewGame(const GameEntry& entry) {
    _SYSLaunchTitleWithStdArgsInNoSplash(entry.titleId, nullptr);
}

SDL_Texture* FileManagerScreen::GameIconTexture(GameEntry& entry) {
    if (entry.iconTried) {
        return entry.iconTexture;
    }
    entry.iconTried = true;

    std::vector<std::string> candidates;
    if (entry.titleInfo.path[0] != '\0') {
        const std::string base(entry.titleInfo.path,
                               strnlen(entry.titleInfo.path, sizeof(entry.titleInfo.path)));
        candidates.push_back(base + "/meta/iconTex.tga");
        const std::string mapped = MapVolPathToFs(base);
        if (mapped != base) {
            candidates.push_back(mapped + "/meta/iconTex.tga");
        }
    }
    char path[128];
    const uint32_t high = static_cast<uint32_t>(entry.titleId >> 32);
    const uint32_t low = static_cast<uint32_t>(entry.titleId & 0xFFFFFFFFULL);
    if (entry.device == "USB") {
        for (const char* mount : {"storage_usb01", "storage_usb02"}) {
            std::snprintf(path, sizeof(path), "%s:/usr/title/%08X/%08X/meta/iconTex.tga",
                          mount, high, low);
            candidates.push_back(path);
        }
    } else {
        std::snprintf(path, sizeof(path), "storage_mlc:/usr/title/%08X/%08X/meta/iconTex.tga",
                      high, low);
        candidates.push_back(path);
    }

    std::vector<uint8_t> data;
    for (const std::string& candidate : candidates) {
        if (!ReadFileBytes(candidate, data)) {
            continue;
        }
        SDL_Surface* surface = DecodeTgaSurface(data);
        if (!surface) {
            continue;
        }
        entry.iconTexture = SDL_CreateTextureFromSurface(Gfx::GetRenderer(), surface);
        SDL_FreeSurface(surface);
        if (entry.iconTexture) {
            SDL_SetTextureBlendMode(entry.iconTexture, SDL_BLENDMODE_BLEND);
            return entry.iconTexture;
        }
    }
    return nullptr;
}

void FileManagerScreen::DrawGamesGrid() {
    if (mGameVisible.empty()) {
        if (mHomebrewGames.empty()) {
            Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2 - 20, 32,
                       Gfx::COLOR_ALT_TEXT, "No games found.",
                       Gfx::ALIGN_CENTER);
            Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2 + 40, 26,
                       Gfx::COLOR_TEXT, "Games installed on USB or NAND appear here",
                       Gfx::ALIGN_CENTER);
        } else {
            Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2 - 20, 32,
                       Gfx::COLOR_ALT_TEXT, "No games match.",
                       Gfx::ALIGN_CENTER);
            Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2 + 40, 26,
                       Gfx::COLOR_TEXT, "Change the filter or search to see games.",
                       Gfx::ALIGN_CENTER);
        }
        return;
    }

    EnsureGameVisible();
    const int totalRows = static_cast<int>((mGameVisible.size() + GAME_COLS - 1) / GAME_COLS);
    for (int visibleRow = 0; visibleRow < GAME_ROWS; visibleRow++) {
        const int row = mGameScroll + visibleRow;
        if (row >= totalRows) {
            break;
        }
        for (int col = 0; col < GAME_COLS; col++) {
            const size_t index = static_cast<size_t>(row * GAME_COLS + col);
            if (index >= mGameVisible.size() || mGameVisible[index] >= mHomebrewGames.size()) {
                break;
            }
            GameEntry& game = mHomebrewGames[mGameVisible[index]];
            const int x = GAME_GRID_LEFT + col * (GAME_TILE_W + GAME_GAP_X);
            const int y = GAME_GRID_TOP + visibleRow * (GAME_TILE_H + GAME_GAP_Y);
            const bool selected = (index == mGameSelected);

            Gfx::DrawRectRounded(x, y, GAME_TILE_W, GAME_TILE_H, 16,
                                 selected ? Gfx::COLOR_HIGHLIGHTED
                                          : Gfx::COLOR_ALT_BACKGROUND);
            if (selected) {
                Gfx::DrawHighlightOutline(x, y, GAME_TILE_W, GAME_TILE_H, 16, 6,
                                          Gfx::COLOR_HIGHLIGHTED);
            }

            const int iconX = x + GAME_ICON_LEFT;
            const int iconY = y + GAME_ICON_TOP;
            SDL_Texture* texture = GameIconTexture(game);
            if (texture) {
                int texW = 0;
                int texH = 0;
                SDL_QueryTexture(texture, nullptr, nullptr, &texW, &texH);
                if (texW > 0 && texH > 0) {
                    const float scale =
                        std::min(static_cast<float>(GAME_ICON_SIZE) / texW,
                                 static_cast<float>(GAME_ICON_SIZE) / texH);
                    const int drawW = static_cast<int>(texW * scale);
                    const int drawH = static_cast<int>(texH * scale);
                    SDL_Rect dst{iconX + (GAME_ICON_SIZE - drawW) / 2,
                                 iconY + (GAME_ICON_SIZE - drawH) / 2,
                                 drawW, drawH};
                    SDL_RenderCopy(Gfx::GetRenderer(), texture, nullptr, &dst);
                }
            } else {
                Gfx::DrawRectRounded(iconX, iconY, GAME_ICON_SIZE, GAME_ICON_SIZE, 20,
                                     Gfx::COLOR_BACKGROUND);
                Gfx::DrawDiscIcon(iconX + GAME_ICON_SIZE / 2, iconY + GAME_ICON_SIZE / 2,
                                  GAME_ICON_SIZE - 44, Gfx::COLOR_TEXT, Gfx::ALIGN_CENTER);
            }

            const int textX = x + GAME_TEXT_LEFT;
            const int textW = GAME_TILE_W - GAME_TEXT_LEFT - 26;
            Gfx::Print(textX, y + 68, GAME_NAME_SIZE, Gfx::COLOR_TEXT,
                       Gfx::TruncateToWidth(game.name, GAME_NAME_SIZE, textW),
                       Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
            Gfx::Print(textX, y + 120, GAME_INFO_SIZE, Gfx::COLOR_ALT_TEXT,
                       Gfx::TruncateToWidth(game.device, GAME_INFO_SIZE, textW),
                       Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
            const std::string publisher = game.publisher.empty()
                                              ? std::string("Unknown publisher")
                                              : game.publisher;
            Gfx::Print(textX, y + 172, GAME_INFO_SIZE, Gfx::COLOR_ALT_TEXT,
                       Gfx::TruncateToWidth(publisher, GAME_INFO_SIZE, textW),
                       Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        }
    }
}

void FileManagerScreen::DrawGamesOptions() {
    static const char *kFilterNames[] = {"All", "Wii U", "Wii", "NAND", "USB"};
    static const char *kSortNames[] = {"Name", "Publisher", "Device", "Title ID"};
    static const char *kOrderNames[] = {"Descending", "Ascending"};

    const int width = 620;
    const int rowH = 92;
    const int height = 120 + GAME_OPT_COUNT * rowH;
    const int x = static_cast<int>(Gfx::SCREEN_WIDTH) - width - 40;
    const int y = 110;

    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 120});
    Gfx::DrawPanel(x, y, width, height, 18, 4);
    Gfx::Print(x + 34, y + 50, 30, Gfx::COLOR_WHITE, "Options",
               Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);

    const char *labels[GAME_OPT_COUNT] = {"Filter", "Sort", "Order", "Search"};
    const std::string searchValue = mGameQuery.empty() ? std::string("")
                                                       : ("\"" + mGameQuery + "\"");
    const char *values[GAME_OPT_COUNT] = {kFilterNames[mGameFilter], kSortNames[mGameSort],
                                          kOrderNames[mGameOrder], searchValue.c_str()};

    for (int row = 0; row < GAME_OPT_COUNT; row++) {
        const int rowY = y + 96 + row * rowH;
        const bool selected = (row == mGameOptionRow);
        if (selected) {
            Gfx::DrawHighlightOutline(x + 18, rowY, width - 36, rowH - 16, 14, 4,
                                      Gfx::COLOR_HIGHLIGHTED);
        }
        Gfx::Print(x + 44, rowY + (rowH - 16) / 2, 26, Gfx::COLOR_TEXT, labels[row],
                   Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        Gfx::Print(x + width - 44, rowY + (rowH - 16) / 2, 26, Gfx::COLOR_ALT_TEXT,
                   Gfx::TruncateToWidth(values[row], 26, width - 320),
                   Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);
    }

    DrawBottomBar(BottomBarLeftHint().c_str(), "B: Back", nullptr, mPointerHint, nullptr, true);
}

void FileManagerScreen::OpenGameSearchKeyboard() {
    mGameOptionsOpen = false;

    Keyboard::RequestKeyboard(mGameQuery, "Search games",
        [this](bool confirmed, const std::string &text) {
            if (!confirmed) {
                return;
            }
            mGameQuery = text;
            mGameSelected = 0;
            mGameScroll = 0;
            RebuildGamesVisible();
        });
}

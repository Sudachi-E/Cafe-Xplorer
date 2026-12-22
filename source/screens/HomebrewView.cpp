#include "FileManagerScreen.hpp"
#include "../audio/Sfx.hpp"
#include "../utils/wup/WuhbReader.hpp"

#include <SDL_image.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <dirent.h>
#include <string>
#include <vector>

namespace {

constexpr int HOME_COLS      = 3;
constexpr int HOME_ROWS      = 3;
constexpr int HOME_TILE_W    = 555;
constexpr int HOME_TILE_H    = 232;
constexpr int HOME_GAP_X     = 15;
constexpr int HOME_GAP_Y     = 15;
constexpr int HOME_GRID_LEFT = 112;
constexpr int HOME_GRID_TOP  = 160;
constexpr int HOME_ICON_SIZE = 172;
constexpr int HOME_ICON_LEFT = 30;
constexpr int HOME_ICON_TOP  = 30;
constexpr int HOME_TEXT_LEFT = 222;
constexpr int HOME_NAME_SIZE = 28;
constexpr int HOME_INFO_SIZE = 26;

std::string LowerText(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

std::string StripExtension(const std::string& name) {
    const size_t dot = name.find_last_of('.');
    return (dot == std::string::npos) ? name : name.substr(0, dot);
}

int CompareNames(const std::string& a, const std::string& b) {
    const std::string lowerA = LowerText(a);
    const std::string lowerB = LowerText(b);
    if (lowerA < lowerB) return -1;
    if (lowerA > lowerB) return 1;
    return 0;
}

bool FileExists(const std::string& path) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) {
        return false;
    }
    std::fclose(file);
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

bool HomebrewTileIndex(int x, int y, int scrollRow, size_t count, size_t& index) {
    if (x < HOME_GRID_LEFT || y < HOME_GRID_TOP) {
        return false;
    }
    const int relX = x - HOME_GRID_LEFT;
    const int relY = y - HOME_GRID_TOP;
    const int col = relX / (HOME_TILE_W + HOME_GAP_X);
    const int visibleRow = relY / (HOME_TILE_H + HOME_GAP_Y);
    if (col < 0 || col >= HOME_COLS || visibleRow < 0 || visibleRow >= HOME_ROWS) {
        return false;
    }
    const int tileX = HOME_GRID_LEFT + col * (HOME_TILE_W + HOME_GAP_X);
    const int tileY = HOME_GRID_TOP + visibleRow * (HOME_TILE_H + HOME_GAP_Y);
    if (x < tileX || x >= tileX + HOME_TILE_W || y < tileY || y >= tileY + HOME_TILE_H) {
        return false;
    }
    const int row = scrollRow + visibleRow;
    const size_t candidate = static_cast<size_t>(row * HOME_COLS + col);
    if (candidate >= count) {
        return false;
    }
    index = candidate;
    return true;
}

}

void FileManagerScreen::OpenHomebrewView() {
    mHomebrewView = true;
    mTouchTracking = false;
    mTouchScrolling = false;
    mPointerHint = -1;
    mPointerHintButton = 0;
    mHomebrewSelected = 0;
    mHomebrewScrollRow = 0;
    mLastUpdateTick = 0;
    mHoldTimer = 0.0f;
    mRepeatAccum = 0.0f;
    RefreshHomebrewList();
    EnsureHomebrewVisible();
}

void FileManagerScreen::CloseHomebrewView() {
    mHomebrewView = false;
    mTouchTracking = false;
    mTouchScrolling = false;
    mPointerHint = -1;
    mPointerHintButton = 0;
    for (HomebrewEntry& item : mHomebrewItems) {
        if (item.iconTexture) {
            SDL_DestroyTexture(item.iconTexture);
            item.iconTexture = nullptr;
        }
    }
    mHomebrewItems.clear();
    mHomebrewSelected = 0;
    mHomebrewScrollRow = 0;
}

void FileManagerScreen::RefreshHomebrewList() {
    for (HomebrewEntry& item : mHomebrewItems) {
        if (item.iconTexture) {
            SDL_DestroyTexture(item.iconTexture);
            item.iconTexture = nullptr;
        }
    }
    mHomebrewItems.clear();

    const std::string appsReal = "storage_sd:/wiiu/apps";
    DIR* dir = opendir(appsReal.c_str());
    if (!dir) {
        return;
    }

    auto addItem = [this, &appsReal](const std::string& folder, const std::string& fileName,
                          const std::string& realPath, const std::string& displayPath,
                          bool isWuhb) {
        HomebrewEntry item;
        item.folder = folder;
        item.fileName = fileName;
        item.realPath = realPath;
        item.displayPath = displayPath;
        item.isWuhb = isWuhb;

        if (isWuhb) {
            wup::WuhbInfo info;
            std::string error;

            if (wup::ReadWuhbInfo(realPath, info, error, false)) {
                if (!info.shortName.empty()) {
                    item.name = info.shortName;
                } else if (!info.longName.empty()) {
                    item.name = info.longName;
                }
                if (!info.author.empty()) {
                    item.author = info.author;
                }
                if (!info.iconTga.empty()) {
                    item.iconTga = std::move(info.iconTga);
                }
            }
        }
        if (item.name.empty()) {
            item.name = folder.empty() ? StripExtension(fileName) : folder;
        }
        if (!folder.empty()) {
            const std::string pngPath = appsReal + "/" + folder + "/icon.png";
            if (FileExists(pngPath)) {
                item.iconPngPath = pngPath;
            }
        }
        mHomebrewItems.push_back(std::move(item));
    };

    while (struct dirent* entry = readdir(dir)) {
        const std::string name = entry->d_name;
        if (name == "." || name == "..") {
            continue;
        }
        const std::string lower = LowerText(name);
        const std::string realPath = appsReal + "/" + name;
        const std::string displayPath = "/storage_sd/wiiu/apps/" + name;

        if (lower.size() > 5 && lower.compare(lower.size() - 5, 5, ".wuhb") == 0) {
            addItem(std::string(), name, realPath, displayPath, true);
            continue;
        }
        if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".rpx") == 0) {
            addItem(std::string(), name, realPath, displayPath, false);
            continue;
        }

        DIR* appDir = opendir(realPath.c_str());
        if (!appDir) {
            continue;
        }
        std::string rpxFile;
        std::string wuhbFile;
        while (struct dirent* file = readdir(appDir)) {
            const std::string fileName = file->d_name;
            if (fileName == "." || fileName == "..") {
                continue;
            }
            const std::string fileLower = LowerText(fileName);
            if (rpxFile.empty() && fileLower.size() > 4 &&
                fileLower.compare(fileLower.size() - 4, 4, ".rpx") == 0) {
                rpxFile = fileName;
            } else if (wuhbFile.empty() && fileLower.size() > 5 &&
                       fileLower.compare(fileLower.size() - 5, 5, ".wuhb") == 0) {
                wuhbFile = fileName;
            }
        }
        closedir(appDir);

        // WUHB bundle carries its own name and icon
        const bool isWuhb = !wuhbFile.empty();
        const std::string start = isWuhb ? wuhbFile : rpxFile;
        if (start.empty()) {
            continue;
        }
        addItem(name, start, realPath + "/" + start, displayPath + "/" + start, isWuhb);
    }
    closedir(dir);

    std::sort(mHomebrewItems.begin(), mHomebrewItems.end(),
              [](const HomebrewEntry& a, const HomebrewEntry& b) {
                  return CompareNames(a.name, b.name) < 0;
              });
    if (mHomebrewSelected >= mHomebrewItems.size()) {
        mHomebrewSelected = 0;
    }
}

void FileManagerScreen::EnsureHomebrewVisible() {
    if (mHomebrewItems.empty()) {
        mHomebrewSelected = 0;
        mHomebrewScrollRow = 0;
        return;
    }
    if (mHomebrewSelected >= mHomebrewItems.size()) {
        mHomebrewSelected = mHomebrewItems.size() - 1;
    }
    const int totalRows = static_cast<int>((mHomebrewItems.size() + HOME_COLS - 1) / HOME_COLS);
    const int maxScroll = std::max(0, totalRows - HOME_ROWS);
    const int selectedRow = static_cast<int>(mHomebrewSelected) / HOME_COLS;
    if (selectedRow < mHomebrewScrollRow) {
        mHomebrewScrollRow = selectedRow;
    } else if (selectedRow >= mHomebrewScrollRow + HOME_ROWS) {
        mHomebrewScrollRow = selectedRow - HOME_ROWS + 1;
    }
    mHomebrewScrollRow = std::clamp(mHomebrewScrollRow, 0, maxScroll);
}

void FileManagerScreen::HomebrewScrollByRows(int rows) {
    if (mHomebrewItems.empty()) {
        return;
    }
    const int totalRows = static_cast<int>((mHomebrewItems.size() + HOME_COLS - 1) / HOME_COLS);
    const int maxScroll = std::max(0, totalRows - HOME_ROWS);
    const int next = std::clamp(mHomebrewScrollRow + rows, 0, maxScroll);
    if (next == mHomebrewScrollRow) {
        return;
    }
    mHomebrewScrollRow = next;
    const int selectedRow = static_cast<int>(mHomebrewSelected) / HOME_COLS;
    const int clampedRow = std::clamp(selectedRow, mHomebrewScrollRow,
                                      mHomebrewScrollRow + HOME_ROWS - 1);
    const int col = static_cast<int>(mHomebrewSelected) % HOME_COLS;
    const size_t index = static_cast<size_t>(clampedRow * HOME_COLS + col);
    if (index < mHomebrewItems.size()) {
        mHomebrewSelected = index;
    }
}

void FileManagerScreen::MoveHomebrewSelection(int dx, int dy) {
    if (mHomebrewItems.empty()) {
        return;
    }
    const int count = static_cast<int>(mHomebrewItems.size());
    int index = static_cast<int>(mHomebrewSelected);
    const int col = index % HOME_COLS;
    const int row = index / HOME_COLS;
    if (dx != 0) {
        const int nextCol = col + dx;
        if (nextCol < 0 || nextCol >= HOME_COLS) {
            return;
        }
        const int nextIndex = row * HOME_COLS + nextCol;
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
        const int nextIndex = nextRow * HOME_COLS + col;
        if (nextIndex >= count) {
            return;
        }
        index = nextIndex;
    }
    if (index == static_cast<int>(mHomebrewSelected)) {
        return;
    }
    mHomebrewSelected = static_cast<size_t>(index);
    sfx::play(sfx::Id::Move);
    EnsureHomebrewVisible();
}

void FileManagerScreen::HomebrewHover(int x, int y) {
    size_t index = 0;
    if (HomebrewTileIndex(x, y, mHomebrewScrollRow, mHomebrewItems.size(), index)) {
        mHomebrewSelected = index;
    }
}

void FileManagerScreen::ApplyHomebrewTouch(Input& input) {
    const int tx = input.data.touchX;
    const int ty = input.data.touchY;

    if (input.data.touchPressed) {
        mTouchTracking = (ty >= HOME_GRID_TOP &&
                          ty < static_cast<int>(Gfx::SCREEN_HEIGHT) - BOTTOM_BAR_HEIGHT);
        mTouchScrolling = false;
        mTouchStartY = ty;
        mTouchLastY = ty;
        mTouchAccum = 0;
        mTouchTapIndex = mHomebrewItems.size();
        size_t index = 0;
        if (mTouchTracking &&
            HomebrewTileIndex(tx, ty, mHomebrewScrollRow, mHomebrewItems.size(), index)) {
            mTouchTapIndex = index;
        }
        return;
    }

    if (!mTouchTracking) {
        return;
    }

    if (!input.data.touched) {
        if (!mTouchScrolling && mTouchTapIndex < mHomebrewItems.size()) {
            mHomebrewSelected = mTouchTapIndex;
            EnsureHomebrewVisible();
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
    const int step = HOME_TILE_H + HOME_GAP_Y;
    while (mTouchAccum <= -step) {
        mTouchAccum += step;
        HomebrewScrollByRows(1);
    }
    while (mTouchAccum >= step) {
        mTouchAccum -= step;
        HomebrewScrollByRows(-1);
    }
}

SDL_Texture* FileManagerScreen::HomebrewIconTexture(HomebrewEntry& entry) {
    if (entry.iconTried) {
        return entry.iconTexture;
    }
    entry.iconTried = true;

    SDL_Surface* surface = nullptr;
    if (!entry.iconTga.empty()) {
        surface = DecodeTgaSurface(entry.iconTga);
    }
    if (!surface && !entry.iconPngPath.empty()) {
        static const bool sImageReady = (IMG_Init(IMG_INIT_PNG) & IMG_INIT_PNG) != 0;
        if (sImageReady) {
            surface = IMG_Load(entry.iconPngPath.c_str());
        }
    }
    if (!surface) {
        return nullptr;
    }
    entry.iconTexture = SDL_CreateTextureFromSurface(Gfx::GetRenderer(), surface);
    SDL_FreeSurface(surface);
    if (entry.iconTexture) {
        SDL_SetTextureBlendMode(entry.iconTexture, SDL_BLENDMODE_BLEND);
    }
    return entry.iconTexture;
}

void FileManagerScreen::DrawHomebrewGrid() {
    if (mHomebrewItems.empty()) {
        Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2 - 20, 32,
                   Gfx::COLOR_ALT_TEXT, "No homebrew found on the SD card.",
                   Gfx::ALIGN_CENTER);
        Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2 + 40, 26,
                   Gfx::COLOR_TEXT, "Put apps in storage_sd:/wiiu/apps",
                   Gfx::ALIGN_CENTER);
        return;
    }

    EnsureHomebrewVisible();
    const int totalRows = static_cast<int>((mHomebrewItems.size() + HOME_COLS - 1) / HOME_COLS);
    for (int visibleRow = 0; visibleRow < HOME_ROWS; visibleRow++) {
        const int row = mHomebrewScrollRow + visibleRow;
        if (row >= totalRows) {
            break;
        }
        for (int col = 0; col < HOME_COLS; col++) {
            const size_t index = static_cast<size_t>(row * HOME_COLS + col);
            if (index >= mHomebrewItems.size()) {
                break;
            }
            HomebrewEntry& item = mHomebrewItems[index];
            const int x = HOME_GRID_LEFT + col * (HOME_TILE_W + HOME_GAP_X);
            const int y = HOME_GRID_TOP + visibleRow * (HOME_TILE_H + HOME_GAP_Y);
            const bool selected = (index == mHomebrewSelected);

            Gfx::DrawRectRounded(x, y, HOME_TILE_W, HOME_TILE_H, 16,
                                 selected ? Gfx::COLOR_HIGHLIGHTED
                                          : Gfx::COLOR_ALT_BACKGROUND);
            if (selected) {
                Gfx::DrawRoundedOutline(x, y, HOME_TILE_W, HOME_TILE_H, 16,
                                        Gfx::COLOR_WHITE, 6,
                                        Gfx::COLOR_HIGHLIGHTED);
            }

            const int iconX = x + HOME_ICON_LEFT;
            const int iconY = y + HOME_ICON_TOP;
            SDL_Texture* texture = HomebrewIconTexture(item);
            if (texture) {
                int texW = 0;
                int texH = 0;
                SDL_QueryTexture(texture, nullptr, nullptr, &texW, &texH);
                if (texW > 0 && texH > 0) {
                    const float scale =
                        std::min(static_cast<float>(HOME_ICON_SIZE) / texW,
                                 static_cast<float>(HOME_ICON_SIZE) / texH);
                    const int drawW = static_cast<int>(texW * scale);
                    const int drawH = static_cast<int>(texH * scale);
                    SDL_Rect dst{iconX + (HOME_ICON_SIZE - drawW) / 2,
                                 iconY + (HOME_ICON_SIZE - drawH) / 2,
                                 drawW, drawH};
                    SDL_RenderCopy(Gfx::GetRenderer(), texture, nullptr, &dst);
                }
            } else {
                Gfx::DrawRectRounded(iconX, iconY, HOME_ICON_SIZE, HOME_ICON_SIZE, 20,
                                     Gfx::COLOR_BACKGROUND);
                std::string letter = item.name.empty() ? std::string("?")
                                                       : item.name.substr(0, 1);
                for (char& c : letter) {
                    c = static_cast<char>(
                        std::toupper(static_cast<unsigned char>(c)));
                }
                Gfx::Print(iconX + HOME_ICON_SIZE / 2, iconY + HOME_ICON_SIZE / 2,
                           80, Gfx::COLOR_TEXT, letter, Gfx::ALIGN_CENTER);
            }

            const int textX = x + HOME_TEXT_LEFT;
            const int textW = HOME_TILE_W - HOME_TEXT_LEFT - 26;
            const std::string label =
                Gfx::TruncateToWidth(item.name, HOME_NAME_SIZE, textW);
            Gfx::Print(textX, y + 68, HOME_NAME_SIZE, Gfx::COLOR_TEXT, label,
                       Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);

            const std::string author = item.author.empty()
                                           ? std::string("Unknown author")
                                           : item.author;
            Gfx::Print(textX, y + 120, HOME_INFO_SIZE, Gfx::COLOR_ALT_TEXT,
                       Gfx::TruncateToWidth(author, HOME_INFO_SIZE, textW),
                       Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
            Gfx::Print(textX, y + 172, HOME_INFO_SIZE, Gfx::COLOR_ALT_TEXT,
                       Gfx::TruncateToWidth(item.fileName, HOME_INFO_SIZE, textW),
                       Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        }
    }
}

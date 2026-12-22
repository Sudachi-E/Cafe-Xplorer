#include "ArchiveViewerScreen.hpp"
#include "../Gfx.hpp"
#include "../utils/DateTimeUtils.hpp"

#include <whb/log.h>

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <sstream>
#include <sys/stat.h>

static constexpr int ITEM_NAME_FONT_SIZE = 28;
static constexpr int ITEM_DATE_FONT_SIZE = 22;
static constexpr int ITEM_SIZE_FONT_SIZE = 26;
static constexpr int ITEM_HEIGHT = 60;
static constexpr int ITEM_ROW_TOP = 75;
static constexpr int ITEM_DRAG_DISTANCE = 20;

static std::string BaseName(const std::string& path) {
    size_t lastSlash = path.find_last_of('/');
    return (lastSlash == std::string::npos) ? path : path.substr(lastSlash + 1);
}

static const char* kArchiveTempDirDisplay = "/storage_sd/wiiu/apps/Cafe-Xplorer/archive_tmp";
static const char* kArchiveTempDirReal    = "storage_sd:/wiiu/apps/Cafe-Xplorer/archive_tmp";

static bool EnsureArchiveTempDirectory() {
    mkdir("storage_sd:/wiiu", 0777);
    mkdir("storage_sd:/wiiu/apps", 0777);
    mkdir("storage_sd:/wiiu/apps/Cafe-Xplorer", 0777);
    if (mkdir(kArchiveTempDirReal, 0777) == 0) {
        return true;
    }
    struct stat st;
    return stat(kArchiveTempDirReal, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool IsViewableFileName(const std::string& name) {
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    return lower.ends_with(".txt") || lower.ends_with(".json") ||
           lower.ends_with(".log") || lower.ends_with(".ini") ||
           lower.ends_with(".cfg") || lower.ends_with(".xml") ||
           lower.ends_with(".md") || lower.ends_with(".ignore") ||
           lower.ends_with(".png") || lower.ends_with(".jpg") ||
           lower.ends_with(".jpeg") || lower.ends_with(".gif") ||
           lower.ends_with(".pdf") || lower.ends_with(".epub") ||
           lower.ends_with(".mp4") || lower.ends_with(".avi") ||
           lower.ends_with(".mkv") || lower.ends_with(".mov") ||
           lower.ends_with(".mp3") || lower.ends_with(".wav") ||
           lower.ends_with(".ogg") || lower.ends_with(".flac");
}

ArchiveViewerScreen::ArchiveViewerScreen(const std::string& archivePath)
    : mArchivePath(archivePath), mArchiveName(BaseName(archivePath)),
      mSelectedIndex(0), mScrollOffset(0), mShouldClose(false),
      mLastUpdateTick(0), mHoldTimer(0.0f), mRepeatAccum(0.0f),
      mExtracting(false), mExtractBytes(0), mExtractTotal(0),
      mShowMessageModal(false),
      mTouchTracking(false), mTouchScrolling(false), mTouchStartY(0), mTouchLastY(0),
      mTouchAccum(0), mTouchTapIndex(0) {
    if (!ArchiveExtractor::List(mArchivePath, mEntries, mError)) {
        mEntries.clear();
        return;
    }

    RebuildItems();
}

ArchiveViewerScreen::~ArchiveViewerScreen() = default;

void ArchiveViewerScreen::RebuildItems() {
    mItems.clear();

    std::vector<std::string> seenNames;
    for (const auto& entry : mEntries) {
        if (entry.path.size() <= mCurrentDir.size()) {
            continue;
        }
        if (entry.path.compare(0, mCurrentDir.size(), mCurrentDir) != 0) {
            continue;
        }

        std::string rest = entry.path.substr(mCurrentDir.size());
        size_t slash = rest.find('/');

        Item item;
        if (slash == std::string::npos) {
            item.name = rest;
            item.path = entry.path;
            item.size = entry.size;
            item.dosDateTime = entry.dosDateTime;
            item.isDirectory = entry.isDirectory;
        } else {
            item.name = rest.substr(0, slash);
            item.path = mCurrentDir + item.name;
            item.isDirectory = true;
        }

        if (item.name.empty()) {
            continue;
        }
        if (std::find(seenNames.begin(), seenNames.end(), item.name) != seenNames.end()) {
            continue;
        }

        seenNames.push_back(item.name);
        mItems.push_back(item);
    }

    std::sort(mItems.begin(), mItems.end(),
              [](const Item& left, const Item& right) {
                  if (left.isDirectory != right.isDirectory) {
                      return left.isDirectory;
                  }
                  return std::lexicographical_compare(
                      left.name.begin(), left.name.end(),
                      right.name.begin(), right.name.end(),
                      [](unsigned char a, unsigned char b) {
                          return std::tolower(a) < std::tolower(b);
                      });
              });

    if (mSelectedIndex >= mItems.size()) {
        mSelectedIndex = mItems.empty() ? 0 : mItems.size() - 1;
    }
}

bool ArchiveViewerScreen::TakeOpenRequest(std::string& path) {
    if (mPendingOpenPath.empty()) {
        return false;
    }
    path = mPendingOpenPath;
    mPendingOpenPath.clear();
    return true;
}

void ArchiveViewerScreen::OpenSelected() {
    if (mExtracting || mSelectedIndex >= mItems.size()) {
        return;
    }

    const Item item = mItems[mSelectedIndex];
    if (!item.isDirectory) {
        OpenArchiveFile(item);
        return;
    }

    mDirectoryStack.push_back(mCurrentDir);
    mCurrentDir = item.path;
    if (!mCurrentDir.empty() && mCurrentDir.back() != '/') {
        mCurrentDir += "/";
    }

    mSelectedIndex = 0;
    mScrollOffset = 0;
    RebuildItems();
}

void ArchiveViewerScreen::OpenArchiveFile(const Item& item) {
    if (!IsViewableFileName(item.name)) {
        mMessageTitle = "Open Failed";
        mMessageText = "This file type cannot be opened.";
        mShowMessageModal = true;
        return;
    }
    if (!EnsureArchiveTempDirectory()) {
        mMessageTitle = "Open Failed";
        mMessageText = "Could not create the temp folder.";
        mShowMessageModal = true;
        return;
    }

    mExtracting = true;
    mExtractName = item.name;
    mExtractBytes = 0;
    mExtractTotal = 0;
    Draw();
    Gfx::Render();

    std::string error;
    bool extracted = ArchiveExtractor::ExtractEntry(mArchivePath, item.path,
        kArchiveTempDirDisplay,
        [this](const std::string& currentFile, uint64_t bytesDone, uint64_t bytesTotal) {
            mExtractName = currentFile;
            mExtractBytes = bytesDone;
            mExtractTotal = bytesTotal;
            Draw();
            Gfx::Render();
        }, error);

    mExtracting = false;

    if (!extracted) {
        if (error.empty()) {
            error = "The archive item could not be opened.";
        }
        mMessageTitle = "Open Failed";
        mMessageText = error;
        mShowMessageModal = true;
        WHBLogPrintf("Archive: opening %s failed: %s", item.path.c_str(), error.c_str());
        return;
    }

    mPendingOpenPath = std::string(kArchiveTempDirDisplay) + "/" + BaseName(item.path);
}

void ArchiveViewerScreen::GoUp() {
    std::string current = mCurrentDir;
    while (!current.empty() && current.back() == '/') {
        current.pop_back();
    }
    size_t lastSlash = current.find_last_of('/');
    const std::string folderName = (lastSlash == std::string::npos)
        ? current : current.substr(lastSlash + 1);

    if (!mDirectoryStack.empty()) {
        mCurrentDir = mDirectoryStack.back();
        mDirectoryStack.pop_back();
    } else {
        mCurrentDir.clear();
    }

    mSelectedIndex = 0;
    mScrollOffset = 0;
    RebuildItems();

    for (size_t i = 0; i < mItems.size(); i++) {
        if (mItems[i].isDirectory && mItems[i].name == folderName) {
            mSelectedIndex = i;
            break;
        }
    }
}

std::string ArchiveViewerScreen::Breadcrumb() const {
    std::string title = mArchiveName;
    if (!mCurrentDir.empty()) {
        std::string folder = mCurrentDir;
        while (!folder.empty() && folder.back() == '/') {
            folder.pop_back();
        }
        title += " / " + folder;
    }
    return title;
}

std::string ArchiveViewerScreen::ExtractDestination() const {
    size_t lastSlash = mArchivePath.find_last_of('/');
    if (lastSlash == std::string::npos) {
        return "/";
    }
    return mArchivePath.substr(0, lastSlash + 1);
}

std::string ArchiveViewerScreen::FormatSize(uint64_t bytes) {
    const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    int unitIndex = 0;
    double size = static_cast<double>(bytes);

    while (size >= 1024.0 && unitIndex < 4) {
        size /= 1024.0;
        unitIndex++;
    }

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2) << size << " " << units[unitIndex];
    return oss.str();
}

std::string ArchiveViewerScreen::FormatDate(uint32_t dosDateTime) {
    if (dosDateTime == 0) {
        return std::string();
    }

    const uint16_t date = static_cast<uint16_t>(dosDateTime >> 16);
    const uint16_t time = static_cast<uint16_t>(dosDateTime & 0xFFFF);

    struct tm stamp = {};
    stamp.tm_mday = date & 0x1F;
    stamp.tm_mon  = ((date >> 5) & 0x0F) - 1;
    stamp.tm_year = ((date >> 9) & 0x7F) + 80;
    stamp.tm_hour = (time >> 11) & 0x1F;
    stamp.tm_min  = (time >> 5) & 0x3F;

    if (stamp.tm_mday == 0 || stamp.tm_mon < 0) {
        return std::string();
    }

    return FormatCalendarTime(stamp);
}

static uint32_t HintButtonForLabel(const std::string &label) {
    if (label == "Open")                      return Input::BUTTON_A;
    if (label == "Extract")                   return Input::BUTTON_Y;
    if (label == "Close" || label == "Back")  return Input::BUTTON_B;
    return 0;
}

void ArchiveViewerScreen::Draw() {
    Gfx::Clear(Gfx::COLOR_BACKGROUND);

    DrawTopBar(Breadcrumb().c_str());

    if (!mError.empty()) {
        Gfx::DrawRectFilled(Gfx::SCREEN_WIDTH / 2 - 750, Gfx::SCREEN_HEIGHT / 2 - 60,
                            1500, 120, Gfx::COLOR_ALT_BACKGROUND);
        Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2, 28,
                   Gfx::COLOR_WHITE, Gfx::TruncateToWidth(mError, 28, 1420), Gfx::ALIGN_CENTER);
        DrawBottomBar(BottomBarLeftHint(), BottomBarCenterHint().c_str(),
                      BottomBarRightHint(), mPointerHint);
        if (mPointerValid) {
            Gfx::DrawPointerCursor(mPointerX, mPointerY);
        }
        return;
    }

    if (mItems.empty()) {
        Gfx::DrawRectFilled(Gfx::SCREEN_WIDTH / 2 - 300, Gfx::SCREEN_HEIGHT / 2 - 50,
                            600, 100, Gfx::COLOR_ALT_BACKGROUND);
        Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2, 28,
                   Gfx::COLOR_ALT_TEXT,
                   mEntries.empty() ? "Empty archive" : "This folder is empty",
                   Gfx::ALIGN_CENTER);
        DrawBottomBar(BottomBarLeftHint(), BottomBarCenterHint().c_str(),
                      BottomBarRightHint(), mPointerHint);
        if (mPointerValid) {
            Gfx::DrawPointerCursor(mPointerX, mPointerY);
        }
        return;
    }

    int y = ITEM_ROW_TOP + 5;
    int visibleItems = (static_cast<int>(Gfx::SCREEN_HEIGHT) - 160) / ITEM_HEIGHT;

    if (mSelectedIndex < mScrollOffset) {
        mScrollOffset = mSelectedIndex;
    } else if (mSelectedIndex >= mScrollOffset + visibleItems) {
        mScrollOffset = mSelectedIndex - visibleItems + 1;
    }

    for (size_t i = mScrollOffset; i < mItems.size() && i < mScrollOffset + visibleItems; i++) {
        bool isSelected = (i == mSelectedIndex);
        const auto& item = mItems[i];

        Gfx::DrawRectFilled(0, y - 5, Gfx::SCREEN_WIDTH, ITEM_HEIGHT,
                            isSelected ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_ALT_BACKGROUND);
        if (isSelected) {
            Gfx::DrawHighlightOutline(0, y - 5, Gfx::SCREEN_WIDTH, ITEM_HEIGHT, 0, 4,
                                      Gfx::COLOR_HIGHLIGHTED);
        }

        SDL_Color color = isSelected ? Gfx::COLOR_WHITE : Gfx::COLOR_TEXT;

        const Gfx::AlignFlags iconAlign = Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL;
        if (item.isDirectory) {
            Gfx::DrawFolderIcon(20, y + ITEM_HEIGHT / 2, 40, color, iconAlign);
        } else {
            Gfx::DrawFileIcon(20, y + ITEM_HEIGHT / 2, 40, color, iconAlign);
        }

        int textX = 73;
        int dateRightX = Gfx::SCREEN_WIDTH - 300;
        int sizeRightX = Gfx::SCREEN_WIDTH - 60;
        int nameMaxWidth = dateRightX - 250 - textX;

        Gfx::Print(textX, y + 20, ITEM_NAME_FONT_SIZE, color,
                   Gfx::TruncateToWidth(item.name, ITEM_NAME_FONT_SIZE, nameMaxWidth),
                   Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);

        std::string date = FormatDate(item.dosDateTime);
        if (!date.empty()) {
            Gfx::Print(dateRightX, y + 22, ITEM_DATE_FONT_SIZE, color, date,
                       Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);
        }

        if (!item.isDirectory) {
            Gfx::Print(sizeRightX, y + 20, ITEM_SIZE_FONT_SIZE, color,
                       FormatSize(item.size), Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);
        }

        y += ITEM_HEIGHT;
    }

    const std::string centerHint = BottomBarCenterHint();
    DrawBottomBar(BottomBarLeftHint(), centerHint.c_str(), BottomBarRightHint(), mPointerHint);

    if (mExtracting) {
        DrawExtractProgress();
    } else if (mShowMessageModal) {
        DrawMessageModal();
    }

    if (mPointerValid) {
        Gfx::DrawPointerCursor(mPointerX, mPointerY);
    }
}

void ArchiveViewerScreen::DrawExtractProgress() {
    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});

    int modalWidth  = 900;
    int modalHeight = 280;
    int modalX = (Gfx::SCREEN_WIDTH - modalWidth) / 2;
    int modalY = (Gfx::SCREEN_HEIGHT - modalHeight) / 2;

    Gfx::DrawPanel(modalX, modalY, modalWidth, modalHeight);

    Gfx::Print(modalX + modalWidth / 2, modalY + 40, 30,
               Gfx::COLOR_WHITE, "Extracting", Gfx::ALIGN_CENTER);

    Gfx::Print(modalX + modalWidth / 2, modalY + 95, 34,
               Gfx::COLOR_ALT_TEXT,
               Gfx::TruncateToWidth(mExtractName, 34, modalWidth - 80), Gfx::ALIGN_CENTER);

    int barMargin = 50;
    int barY      = modalY + 150;
    int barHeight = 36;
    int barWidth  = modalWidth - barMargin * 2;
    int barX      = modalX + barMargin;

    Gfx::DrawRectFilled(barX, barY, barWidth, barHeight, Gfx::COLOR_BARS);

    float progress = (mExtractTotal > 0)
        ? static_cast<float>(mExtractBytes) / static_cast<float>(mExtractTotal)
        : 0.0f;
    if (progress > 1.0f) {
        progress = 1.0f;
    }

    int filledWidth = static_cast<int>(barWidth * progress);
    if (filledWidth > 0) {
        Gfx::DrawRectFilled(barX, barY, filledWidth, barHeight, Gfx::COLOR_HIGHLIGHTED);
    }

    Gfx::DrawRectFilled(barX,                 barY,                  barWidth, 2,        Gfx::COLOR_WHITE);
    Gfx::DrawRectFilled(barX,                 barY + barHeight - 2,  barWidth, 2,        Gfx::COLOR_WHITE);
    Gfx::DrawRectFilled(barX,                 barY,                  2,        barHeight, Gfx::COLOR_WHITE);
    Gfx::DrawRectFilled(barX + barWidth - 2,  barY,                  2,        barHeight, Gfx::COLOR_WHITE);

    std::string percentStr = std::to_string(static_cast<int>(progress * 100.0f)) + "%";
    Gfx::Print(modalX + modalWidth / 2, barY + barHeight + 28, 26,
               Gfx::COLOR_ALT_TEXT, percentStr, Gfx::ALIGN_CENTER);
}

void ArchiveViewerScreen::DrawMessageModal() {
    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});

    int modalWidth  = 900;
    int modalHeight = 260;
    int modalX = (Gfx::SCREEN_WIDTH - modalWidth) / 2;
    int modalY = (Gfx::SCREEN_HEIGHT - modalHeight) / 2;

    Gfx::DrawPanel(modalX, modalY, modalWidth, modalHeight);

    Gfx::Print(modalX + modalWidth / 2, modalY + 55, 30,
               Gfx::COLOR_WHITE, mMessageTitle, Gfx::ALIGN_CENTER);

    Gfx::Print(modalX + modalWidth / 2, modalY + 125, 26,
               Gfx::COLOR_TEXT,
               Gfx::TruncateToWidth(mMessageText, 26, modalWidth - 80),
               Gfx::ALIGN_CENTER);

    DrawCenteredHints("A: OK  B: Back", modalX + modalWidth / 2,
                      modalY + modalHeight - 30, 30, 22);
}

void ArchiveViewerScreen::ExtractSelected() {
    if (mExtracting || mSelectedIndex >= mItems.size()) {
        return;
    }

    const Item item = mItems[mSelectedIndex];
    const std::string destination = ExtractDestination();

    mExtracting = true;
    mExtractName = item.name;
    mExtractBytes = 0;
    mExtractTotal = 0;
    Draw();
    Gfx::Render();

    std::string error;
    bool extracted = ArchiveExtractor::ExtractEntry(mArchivePath, item.path, destination,
        [this](const std::string& currentFile, uint64_t bytesDone, uint64_t bytesTotal) {
            mExtractName = currentFile;
            mExtractBytes = bytesDone;
            mExtractTotal = bytesTotal;
            Draw();
            Gfx::Render();
        }, error);

    mExtracting = false;

    if (extracted) {
        std::string folder = destination;
        while (folder.size() > 1 && folder.back() == '/') {
            folder.pop_back();
        }
        std::string folderName = BaseName(folder);
        if (folderName.empty()) {
            folderName = folder;
        }
        mMessageTitle = "Extracted";
        mMessageText = item.name + " was extracted into " + folderName + ".";
    } else {
        if (error.empty()) {
            error = "The archive item could not be extracted.";
        }
        mMessageTitle = "Extract Failed";
        mMessageText = error;
        WHBLogPrintf("Archive: extracting %s failed: %s", item.path.c_str(), error.c_str());
    }

    mShowMessageModal = true;
}

bool ArchiveViewerScreen::Update(Input &input) {
    ApplyTouch(input);
    ApplyPointer(input);
    ApplyHintPress(input, mPointerHintButton);

    if (mShowMessageModal) {
        if (input.data.buttons_d & (Input::BUTTON_A | Input::BUTTON_B)) {
            mShowMessageModal = false;
        }
        return true;
    }

    if (input.data.buttons_d & Input::BUTTON_B) {
        if (mCurrentDir.empty()) {
            mShouldClose = true;
        } else {
            GoUp();
        }
        return true;
    }

    if (mItems.empty()) {
        return true;
    }

    uint32_t now = SDL_GetTicks();
    float dt = (mLastUpdateTick > 0) ? (now - mLastUpdateTick) / 1000.0f : 0.016f;
    mLastUpdateTick = now;

    bool holdingDown = (input.data.buttons_h & Input::BUTTON_DOWN) != 0;
    bool holdingUp   = (input.data.buttons_h & Input::BUTTON_UP)   != 0;
    bool holding     = holdingDown || holdingUp;

    int navDelta = 0;

    if (input.data.buttons_d & Input::BUTTON_DOWN) {
        navDelta     = 1;
        mHoldTimer   = 0.0f;
        mRepeatAccum = 0.0f;
    } else if (input.data.buttons_d & Input::BUTTON_UP) {
        navDelta     = -1;
        mHoldTimer   = 0.0f;
        mRepeatAccum = 0.0f;
    } else if (holding) {
        mHoldTimer += dt;
        if (mHoldTimer >= 0.3f) {
            float interval = (mHoldTimer < 1.5f) ? 0.12f : 0.04f;
            mRepeatAccum += dt;
            while (mRepeatAccum >= interval) {
                mRepeatAccum -= interval;
                navDelta += holdingDown ? 1 : -1;
            }
        }
    } else {
        mHoldTimer   = 0.0f;
        mRepeatAccum = 0.0f;
    }

    if (navDelta != 0) {
        int steps = std::min(std::abs(navDelta), static_cast<int>(mItems.size()));
        int dir = (navDelta > 0) ? 1 : -1;
        for (int s = 0; s < steps; s++) {
            if (dir > 0) {
                mSelectedIndex = (mSelectedIndex + 1) % mItems.size();
            } else {
                mSelectedIndex = (mSelectedIndex == 0) ? mItems.size() - 1 : mSelectedIndex - 1;
            }
        }
    }

    if (input.data.buttons_d & Input::BUTTON_A) {
        OpenSelected();
    } else if (input.data.buttons_d & Input::BUTTON_Y) {
        ExtractSelected();
    }

    return true;
}

void ArchiveViewerScreen::ScrollListBy(int rows) {
    if (mItems.empty() || rows == 0) {
        return;
    }

    const int visibleItems = (static_cast<int>(Gfx::SCREEN_HEIGHT) - 160) / ITEM_HEIGHT;
    const int maxOffset = (static_cast<int>(mItems.size()) > visibleItems)
                        ? static_cast<int>(mItems.size()) - visibleItems : 0;
    int offset = static_cast<int>(mScrollOffset) + rows;
    if (offset < 0) offset = 0;
    if (offset > maxOffset) offset = maxOffset;
    mScrollOffset = static_cast<size_t>(offset);

    if (mSelectedIndex < mScrollOffset) {
        mSelectedIndex = mScrollOffset;
    } else if (mSelectedIndex >= mScrollOffset + static_cast<size_t>(visibleItems)) {
        mSelectedIndex = mScrollOffset + static_cast<size_t>(visibleItems) - 1;
    }
    if (mSelectedIndex >= mItems.size()) {
        mSelectedIndex = mItems.size() - 1;
    }
}

const char* ArchiveViewerScreen::BottomBarLeftHint() const {
    if (!mError.empty() || mItems.empty()) {
        return "";
    }
    return "A: Open  Y: Extract  DPad U/D: Browse";
}

const char* ArchiveViewerScreen::BottomBarRightHint() const {
    if (!mError.empty() || mItems.empty() || mCurrentDir.empty()) {
        return "B: Close";
    }
    return "B: Back";
}

std::string ArchiveViewerScreen::BottomBarCenterHint() const {
    if (!mError.empty() || mItems.empty()) {
        return "";
    }
    return std::to_string(mSelectedIndex + 1) + " / " +
           std::to_string(mItems.size()) + " items";
}

void ArchiveViewerScreen::ApplyPointer(Input &input) {
    const int previousX = mPointerX;
    const int previousY = mPointerY;

    mPointerValid = input.data.pointerValid;
    mPointerX     = input.data.pointerX;
    mPointerY     = input.data.pointerY;
    if (!input.data.touched) {
        mPointerHint       = -1;
        mPointerHintButton = 0;
    }

    if (!mPointerValid || mExtracting || mShowMessageModal) {
        return;
    }
    if (input.data.touched || input.data.touchPressed) {
        return;
    }

    const std::string center = BottomBarCenterHint();
    const std::vector<HintBox> hints =
        BottomBarHints(BottomBarLeftHint(), center.c_str(), BottomBarRightHint());
    for (size_t i = 0; i < hints.size(); i++) {
        if (!hints[i].Contains(mPointerX, mPointerY)) {
            continue;
        }
        const uint32_t button = HintButtonForLabel(hints[i].label);
        if (button != 0) {
            mPointerHint       = static_cast<int>(i);
            mPointerHintButton = button;
        }
        break;
    }

    if (mPointerHint >= 0) {
        return;
    }

    const int dx = mPointerX - previousX;
    const int dy = mPointerY - previousY;
    if (dx > -2 && dx < 2 && dy > -2 && dy < 2) {
        return;
    }

    const int visibleItems = (static_cast<int>(Gfx::SCREEN_HEIGHT) - 160) / ITEM_HEIGHT;
    if (mPointerY < ITEM_ROW_TOP) {
        return;
    }
    const int row = (mPointerY - ITEM_ROW_TOP) / ITEM_HEIGHT;
    if (row >= visibleItems) {
        return;
    }
    const size_t index = mScrollOffset + static_cast<size_t>(row);
    if (index < mItems.size()) {
        mSelectedIndex = index;
    }
}

void ArchiveViewerScreen::ApplyTouch(Input &input) {
    if (mExtracting) {
        return;
    }

    if (mShowMessageModal) {
        if (input.data.touchPressed) {
            mShowMessageModal = false;
        }
        return;
    }

    if (ApplyHintTap(input, HintButtonForLabel, BottomBarLeftHint(),
                     BottomBarCenterHint().c_str(), BottomBarRightHint(),
                     mPointerHint, mPointerHintButton)) {
        return;
    }

    const int visibleItems = (static_cast<int>(Gfx::SCREEN_HEIGHT) - 160) / ITEM_HEIGHT;

    if (input.data.touchPressed) {
        const int ty = input.data.touchY;
        mTouchTracking  = ty >= ITEM_ROW_TOP;
        mTouchScrolling = false;
        mTouchStartY    = ty;
        mTouchLastY     = ty;
        mTouchAccum     = 0;
        mTouchTapIndex  = mItems.size();

        if (mTouchTracking) {
            const int row = (ty - ITEM_ROW_TOP) / ITEM_HEIGHT;
            const size_t index = mScrollOffset + static_cast<size_t>(row);
            if (row < visibleItems && index < mItems.size()) {
                mTouchTapIndex = index;
            }
        }
        return;
    }

    if (!mTouchTracking) {
        return;
    }

    if (!input.data.touched) {
        if (!mTouchScrolling && mTouchTapIndex < mItems.size()) {
            mSelectedIndex = mTouchTapIndex;
            input.data.buttons_d |= Input::BUTTON_A;
        }
        mTouchTracking  = false;
        mTouchScrolling = false;
        mTouchTapIndex  = 0;
        return;
    }

    const int ty = input.data.touchY;

    if (!mTouchScrolling) {
        const int travel = ty - mTouchStartY;
        if (travel > -ITEM_DRAG_DISTANCE && travel < ITEM_DRAG_DISTANCE) {
            return;
        }
        mTouchScrolling = true;
        mTouchLastY     = mTouchStartY;
        mTouchAccum     = 0;
    }

    mTouchAccum += ty - mTouchLastY;
    mTouchLastY = ty;
    while (mTouchAccum <= -ITEM_HEIGHT) {
        mTouchAccum += ITEM_HEIGHT;
        ScrollListBy(1);
    }
    while (mTouchAccum >= ITEM_HEIGHT) {
        mTouchAccum -= ITEM_HEIGHT;
        ScrollListBy(-1);
    }
}

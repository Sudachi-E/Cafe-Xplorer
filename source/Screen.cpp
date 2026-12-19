#include "Screen.hpp"
#include "Gfx.hpp"
#include "utils/DateTimeUtils.hpp"
#include <cstring>
#include <vector>
#include <string>

Input::eControllerType Screen::sActiveControllerType = Input::CONTROLLER_TYPE_GAMEPAD;
int Screen::sTopBarClockLeft = 0;
bool Screen::sTouchCursorVisible = true;

struct ButtonGlyph {
    const char* token;
    const char* gamepadGlyph;
    const char* wiimoteGlyph;
};

static const ButtonGlyph kButtonGlyphs[] = {
    { "A",    "\xee\x80\x80", "\xee\x80\x80" },
    { "B",    "\xee\x80\x81", "\xee\x80\x81" },
    { "X",    "\xee\x80\x82", "\xee\x81\x85" },
    { "Y",    "\xee\x80\x83", "\xee\x81\x86" },
    { "L",    "\xee\x80\x84", "\xee\x80\x84" },
    { "R",    "\xee\x80\x85", "\xee\x80\x85" },
    { "ZL",   "\xee\x82\x85", "\xee\x82\x85" },
    { "ZR",   "\xee\x82\x86", "\xee\x82\x86" },
    { "HOME", "\xee\x81\x84", "\xee\x81\x84" },
    { "+",    "\xee\x81\x85", "\xee\x81\x85" },
    { "-",    "\xee\x81\x86", "\xee\x81\x86" },
    { "PageL/PageR", "\xee\x82\x83\xee\x82\x84", "\xee\x82\x83\xee\x82\x84" },
    { "Zoom",  "\xee\x82\x82", "\xee\x82\x82" },
    { "Stick", "\xee\x82\x81", "\xee\x82\x81" },
    { "L/R",  "\xee\x82\x83\xee\x82\x84", "\xee\x82\x83\xee\x82\x84" },
    { "ZL/ZR","\xee\x82\x85\xee\x82\x86", "\xee\x81\x87\xee\x81\x88" },
    { "DPad U/D","\xee\x81\xbd", "\xee\x81\xbd" },
    { "DPad L/R","\xee\x81\xbe", "\xee\x81\xbe" },
    { "D-Pad U/D","\xee\x81\xbd", "\xee\x81\xbd" },
    { "D-Pad L/R","\xee\x81\xbe", "\xee\x81\xbe" },
    { "D-Pad Up/Down", "\xee\x81\xbd", "\xee\x81\xbd" },
    { "D-Pad Left/Right", "\xee\x81\xbe", "\xee\x81\xbe" },
    { "Up/Down", "\xee\x81\xbd", "\xee\x81\xbd" },
    { "Left/Right", "\xee\x81\xbe", "\xee\x81\xbe" },
    { "Up",     "\xee\x81\xb9", "\xee\x81\xb9" },
    { "Down",   "\xee\x81\xba", "\xee\x81\xba" },
    { "Left",   "\xee\x81\xbb", "\xee\x81\xbb" },
    { "Right",  "\xee\x81\xbc", "\xee\x81\xbc" },
    { "DPad",  "\xee\x82\x8c\xee\x82\x8d", "\xee\x82\x8c\xee\x82\x8d" },
};

static const char* FindGlyph(const std::string& token) {
    for (const auto& bg : kButtonGlyphs) {
        if (token == bg.token) {
            return Screen::GetActiveControllerType() == Input::CONTROLLER_TYPE_WIIMOTE
                       ? bg.wiimoteGlyph : bg.gamepadGlyph;
        }
    }
    return nullptr;
}

struct HintEntry {
    std::string glyph;
    std::string label;
};

static std::vector<HintEntry> ParseHints(const char* hint) {
    std::vector<HintEntry> entries;
    if (!hint || hint[0] == '\0') return entries;

    std::string s(hint);

    size_t pos = 0;
    while (pos < s.size()) {
        while (pos < s.size() && s[pos] == ' ') pos++;
        if (pos >= s.size()) break;

        size_t colon = s.find(':', pos);
        if (colon == std::string::npos) {
            std::string label = s.substr(pos);
            while (!label.empty() && label.back() == ' ') label.pop_back();
            if (!label.empty()) entries.push_back({"", label});
            break;
        }

        std::string token = s.substr(pos, colon - pos);
        while (!token.empty() && token.back() == ' ') token.pop_back();

        size_t labelStart = colon + 1;
        while (labelStart < s.size() && s[labelStart] == ' ') labelStart++;

        size_t labelEnd = labelStart;
        while (labelEnd < s.size()) {
            if (s[labelEnd] == '|') break;
            if (labelEnd + 1 < s.size() && s[labelEnd] == ' ' && s[labelEnd + 1] == ' ') break;
            labelEnd++;
        }

        std::string label = s.substr(labelStart, labelEnd - labelStart);
        while (!label.empty() && label.back() == ' ') label.pop_back();

        const char* g = FindGlyph(token);
        if (!g) {
            label = label.empty() ? token : token + ": " + label;
        }
        entries.push_back({ g ? g : "", label });

        pos = labelEnd;
        while (pos < s.size() && (s[pos] == ' ' || s[pos] == '|')) pos++;
    }

    return entries;
}

static int MeasureHints(const std::vector<HintEntry>& hints,
                        int iconSz, int txtSz, int gap, int spacing) {
    int total = 0;
    for (size_t i = 0; i < hints.size(); i++) {
        if (!hints[i].glyph.empty())
            total += Gfx::GetIconTextWidth(iconSz, hints[i].glyph) + gap;
        total += Gfx::GetTextWidth(txtSz, hints[i].label);
        if (i + 1 < hints.size()) total += spacing;
    }
    return total;
}

static int DrawHints(const std::vector<HintEntry>& hints,
                     int x, int y,
                     int iconSz, int txtSz, int gap, int spacing) {
    for (size_t i = 0; i < hints.size(); i++) {
        if (!hints[i].glyph.empty()) {
            int iw = Gfx::GetIconTextWidth(iconSz, hints[i].glyph);
            Gfx::PrintIcon(x, y, iconSz, Gfx::COLOR_ALT_TEXT,
                           hints[i].glyph, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
            x += iw + gap;
        }
        int tw = Gfx::GetTextWidth(txtSz, hints[i].label);
        Gfx::Print(x, y, txtSz, Gfx::COLOR_TEXT,
                   hints[i].label, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        x += tw;
        if (i + 1 < hints.size()) x += spacing;
    }
    return x;
}

void Screen::DrawCenteredHints(const char *hint, int centerX, int y,
                               int iconSize, int textSize) {
    if (!hint || hint[0] == '\0') return;

    constexpr int GAP     = 6;
    constexpr int SPACING = 28;

    std::vector<HintEntry> hints = ParseHints(hint);
    int width = MeasureHints(hints, iconSize, textSize, GAP, SPACING);
    DrawHints(hints, centerX - width / 2, y, iconSize, textSize, GAP, SPACING);
}

std::vector<Screen::HintBox> Screen::CenteredHints(const char *hint, int centerX, int y,
                                                   int iconSize, int textSize) {
    constexpr int GAP     = 6;
    constexpr int SPACING = 28;
    constexpr int HIT_H   = 40;

    std::vector<HintBox> boxes;
    if (!hint || hint[0] == '\0') return boxes;

    const std::vector<HintEntry> hints = ParseHints(hint);
    int x = centerX - MeasureHints(hints, iconSize, textSize, GAP, SPACING) / 2;
    for (const HintEntry &entry : hints) {
        int width = Gfx::GetTextWidth(textSize, entry.label);
        if (!entry.glyph.empty()) width += Gfx::GetIconTextWidth(iconSize, entry.glyph) + GAP;
        boxes.push_back(HintBox{x, y - HIT_H / 2, width, HIT_H, entry.label});
        x += width + SPACING;
    }

    return boxes;
}

void Screen::DrawTopBar(const char *title, const char *centerInfo, int rightReserve,
                        const char *leftOfInfo) {
    constexpr int TITLE_SIZE = 35;
    constexpr int CLOCK_SIZE = 30;
    constexpr int INFO_SIZE  = 30;
    constexpr int MARGIN     = 40;

    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, TOP_BAR_HEIGHT, Gfx::COLOR_BARS);
    Gfx::DrawRectFilled(0, TOP_BAR_HEIGHT - 3, Gfx::SCREEN_WIDTH, 3, Gfx::COLOR_ACCENT);

    static bool clockValid = false;
    static bool lastClockDayFirst = false;
    static struct tm lastShown = {};
    static std::string clockText;
    struct tm now = GetConsoleLocalTime();
    const bool dayFirst = (Settings::GetDateFormat() == DateFormat::DayMonthYear);
    if (!clockValid || dayFirst != lastClockDayFirst ||
        now.tm_min != lastShown.tm_min || now.tm_hour != lastShown.tm_hour ||
        now.tm_mday != lastShown.tm_mday || now.tm_mon != lastShown.tm_mon ||
        now.tm_year != lastShown.tm_year) {
        clockValid = true;
        lastClockDayFirst = dayFirst;
        lastShown = now;
        clockText = FormatCalendarTime(now, true);
    }

    sTopBarClockLeft = static_cast<int>(Gfx::SCREEN_WIDTH) - MARGIN -
                       Gfx::GetTextWidth(CLOCK_SIZE, clockText);
    Gfx::Print(sTopBarClockLeft, 40, CLOCK_SIZE, Gfx::COLOR_ALT_TEXT,
               clockText, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);

    int infoLeft = 0;
    const bool hasInfo = centerInfo && centerInfo[0] != '\0';
    if (rightReserve > 0) {
        
        const int contentRight = sTopBarClockLeft - 30 - (rightReserve + 16);
        if (hasInfo) {
            int maxInfoWidth = contentRight - MARGIN - 268;
            if (maxInfoWidth < 160) {
                maxInfoWidth = contentRight - MARGIN - 60;
            }
            if (maxInfoWidth < 80) {
                maxInfoWidth = 80;
            }
            std::string infoText = centerInfo;
            if (Gfx::GetTextWidth(INFO_SIZE, infoText) > maxInfoWidth) {
                infoText = Gfx::TruncateToWidth(infoText, INFO_SIZE, maxInfoWidth);
            }
            const int infoWidth = Gfx::GetTextWidth(INFO_SIZE, infoText);
            Gfx::Print(contentRight, 40, INFO_SIZE, Gfx::COLOR_ALT_TEXT, infoText,
                       Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);
            infoLeft = contentRight - infoWidth;
        }
        int titleRight = contentRight;
        if (hasInfo && infoLeft - 20 < titleRight) {
            titleRight = infoLeft - 20;
        }
        if (leftOfInfo && leftOfInfo[0] != '\0') {
            const int sortRight = hasInfo ? infoLeft - 24 : contentRight;
            const int sortWidth = Gfx::GetTextWidth(INFO_SIZE, leftOfInfo);
            Gfx::Print(sortRight, 40, INFO_SIZE, Gfx::COLOR_ALT_TEXT, leftOfInfo,
                       Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);
            if (sortRight - sortWidth - 20 < titleRight) {
                titleRight = sortRight - sortWidth - 20;
            }
        }

        if (title) {
            const int titleWidth = titleRight - MARGIN;
            if (titleWidth >= 60) {
                Gfx::Print(MARGIN, 40, TITLE_SIZE, Gfx::COLOR_TEXT,
                           Gfx::TruncateToWidth(title, TITLE_SIZE, titleWidth),
                           Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
            }
        }
        return;
    }

    if (hasInfo) {
        const int centerX   = static_cast<int>(Gfx::SCREEN_WIDTH) / 2;
        const int infoWidth = Gfx::GetTextWidth(INFO_SIZE, centerInfo);
        Gfx::Print(centerX, 40, INFO_SIZE, Gfx::COLOR_ALT_TEXT, centerInfo,
                   Gfx::ALIGN_CENTER | Gfx::ALIGN_VERTICAL);
        infoLeft = centerX - infoWidth / 2;
    }

    int titleWidth = sTopBarClockLeft - MARGIN - 60;
    if (infoLeft > 0 && infoLeft - MARGIN - 40 < titleWidth) {
        titleWidth = infoLeft - MARGIN - 40;
    }
    
    if (hasInfo && leftOfInfo && leftOfInfo[0] != '\0') {
        const int sortRight = infoLeft - 24;
        const int sortWidth = Gfx::GetTextWidth(INFO_SIZE, leftOfInfo);
        Gfx::Print(sortRight, 40, INFO_SIZE, Gfx::COLOR_ALT_TEXT, leftOfInfo,
                   Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);
        if (sortRight - sortWidth - MARGIN - 40 < titleWidth) {
            titleWidth = sortRight - sortWidth - MARGIN - 40;
        }
    }

    if (title) {
        // keeps the whole text when the budget is tiny
        if (titleWidth >= 60) {
            Gfx::Print(MARGIN, 40, TITLE_SIZE, Gfx::COLOR_TEXT,
                       Gfx::TruncateToWidth(title, TITLE_SIZE, titleWidth),
                       Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        }
    }
}

std::vector<Screen::HintBox> Screen::BottomBarHints(const char *leftHint, const char *centerHint,
                                                    const char *rightHint) {
    constexpr int MID_Y   = Gfx::SCREEN_HEIGHT - 40;
    constexpr int ICON_SZ = 34;
    constexpr int TXT_SZ  = 26;
    constexpr int GAP     = 6;
    constexpr int SPACING = 28;
    constexpr int MARGIN  = 40;
    constexpr int HIT_H   = 44;

    std::vector<HintBox> boxes;

    auto addGroup = [&boxes](const char *hint, int startX) {
        if (!hint || hint[0] == '\0') return;
        const std::vector<HintEntry> hints = ParseHints(hint);
        int x = startX;
        for (const HintEntry &entry : hints) {
            int width = Gfx::GetTextWidth(TXT_SZ, entry.label);
            if (!entry.glyph.empty()) width += Gfx::GetIconTextWidth(ICON_SZ, entry.glyph) + GAP;
            boxes.push_back(HintBox{x, MID_Y - HIT_H / 2, width, HIT_H, entry.label});
            x += width + SPACING;
        }
    };

    addGroup(leftHint, MARGIN);

    if (centerHint && centerHint[0] != '\0') {
        const std::vector<HintEntry> hints = ParseHints(centerHint);
        const int w = MeasureHints(hints, ICON_SZ, TXT_SZ, GAP, SPACING);
        addGroup(centerHint, static_cast<int>(Gfx::SCREEN_WIDTH) / 2 - w / 2);
    }

    if (rightHint && rightHint[0] != '\0') {
        const std::vector<HintEntry> hints = ParseHints(rightHint);
        const int w = MeasureHints(hints, ICON_SZ, TXT_SZ, GAP, SPACING);
        addGroup(rightHint, static_cast<int>(Gfx::SCREEN_WIDTH) - MARGIN - w);
    }

    return boxes;
}

bool Screen::ApplyHintTap(Input &input, Screen::HintButtonResolver resolve,
                          const char *leftHint, const char *centerHint, const char *rightHint,
                          int &highlightedHint, uint32_t &hintButton) {
    if (!input.data.touchPressed || !resolve) return false;

    const std::vector<HintBox> hints = BottomBarHints(leftHint, centerHint, rightHint);
    for (size_t i = 0; i < hints.size(); i++) {
        if (!hints[i].Contains(input.data.touchX, input.data.touchY)) continue;

        const uint32_t button = resolve(hints[i].label);
        if (button == 0) return false;

        highlightedHint = static_cast<int>(i);
        hintButton      = button;
        input.data.buttons_d |= button;
        return true;
    }
    return false;
}

void Screen::DrawBottomBar(const char *leftHint, const char *centerHint, const char *rightHint,
                           int highlightedHint) {
    constexpr int BAR_Y    = Gfx::SCREEN_HEIGHT - BOTTOM_BAR_HEIGHT;
    constexpr int BAR_H    = BOTTOM_BAR_HEIGHT;
    constexpr int MID_Y    = Gfx::SCREEN_HEIGHT - 40;
    constexpr int ICON_SZ  = 34;
    constexpr int TXT_SZ   = 26;
    constexpr int GAP      = 6;
    constexpr int SPACING  = 28;
    constexpr int MARGIN   = 40;

    Gfx::DrawRectFilled(0, BAR_Y, Gfx::SCREEN_WIDTH, BAR_H, Gfx::COLOR_BARS);

    Gfx::DrawRectFilled(0, BAR_Y, Gfx::SCREEN_WIDTH, 3, Gfx::COLOR_ACCENT);

    if (highlightedHint >= 0) {
        const std::vector<HintBox> boxes = BottomBarHints(leftHint, centerHint, rightHint);
        if (highlightedHint < static_cast<int>(boxes.size())) {
            const HintBox &box = boxes[static_cast<size_t>(highlightedHint)];
            Gfx::DrawRectRounded(box.x - 10, box.y, box.w + 20, box.h, 8, Gfx::COLOR_HIGHLIGHTED);
        }
    }

    if (leftHint && leftHint[0] != '\0') {
        auto hints = ParseHints(leftHint);
        DrawHints(hints, MARGIN, MID_Y, ICON_SZ, TXT_SZ, GAP, SPACING);
    }

    if (centerHint && centerHint[0] != '\0') {
        auto hints = ParseHints(centerHint);
        int w = MeasureHints(hints, ICON_SZ, TXT_SZ, GAP, SPACING);
        DrawHints(hints, Gfx::SCREEN_WIDTH / 2 - w / 2, MID_Y,
                  ICON_SZ, TXT_SZ, GAP, SPACING);
    }

    if (rightHint && rightHint[0] != '\0') {
        auto hints = ParseHints(rightHint);
        int w = MeasureHints(hints, ICON_SZ, TXT_SZ, GAP, SPACING);
        DrawHints(hints, Gfx::SCREEN_WIDTH - MARGIN - w, MID_Y,
                  ICON_SZ, TXT_SZ, GAP, SPACING);
    }
}

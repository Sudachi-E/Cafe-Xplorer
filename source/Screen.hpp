#pragma once

#include "input/Input.h"
#include <string>
#include <vector>

class Screen {
public:
    Screen() = default;
    virtual ~Screen() = default;

    virtual void Draw() = 0;
    virtual bool Update(Input &input) = 0;

    static void SetActiveControllerType(Input::eControllerType type) { sActiveControllerType = type; }
    static Input::eControllerType GetActiveControllerType() { return sActiveControllerType; }

    static void SetTouchCursorVisible(bool visible) { sTouchCursorVisible = visible; }
    static bool TouchCursorVisible() { return sTouchCursorVisible; }

    static void SetGamepadBatteryLevel(uint8_t level) { sGamepadBatteryLevel = level; }

    static constexpr int TOP_BAR_HEIGHT    = 80;
    static constexpr int BOTTOM_BAR_HEIGHT = 80;

    struct HintBox {
        int         x;
        int         y;
        int         w;
        int         h;
        std::string label;

        bool Contains(int px, int py) const {
            return px >= x && px < x + w && py >= y && py < y + h;
        }
    };

protected:
    static void DrawTopBar(const char *title, const char *centerInfo = nullptr, int rightReserve = 0,
                           const char *leftOfInfo = nullptr);
    static void DrawBottomBar(const char *leftHint, const char *centerHint, const char *rightHint,
                              int highlightedHint = -1, const char *itemCounter = nullptr,
                              bool showDeviceStatus = false);
    static std::vector<HintBox> BottomBarHints(const char *leftHint, const char *centerHint,
                                               const char *rightHint);
    static std::vector<HintBox> CenteredHints(const char *hint, int centerX, int y,
                                              int iconSize, int textSize);

    static void ApplyHintPress(Input &input, uint32_t hintButton) {
        if ((input.data.buttons_d & Input::BUTTON_A) != 0 && hintButton != 0) {
            input.data.buttons_d =
                (input.data.buttons_d & ~static_cast<uint32_t>(Input::BUTTON_A)) | hintButton;
        }
    }

    typedef uint32_t (*HintButtonResolver)(const std::string &label);
    static bool ApplyHintTap(Input &input, HintButtonResolver resolve,
                             const char *leftHint, const char *centerHint, const char *rightHint,
                             int &highlightedHint, uint32_t &hintButton);

    static int SideArrowAt(int touchX, int touchY);
    static void DrawSideArrow(int direction, bool highlighted = false);

    static void DrawCenteredHints(const char *hint, int centerX, int y,
                                  int iconSize, int textSize);

    static int sTopBarClockLeft;

    static bool sTouchCursorVisible;

    static Input::eControllerType sActiveControllerType;
    static uint8_t sGamepadBatteryLevel;
};

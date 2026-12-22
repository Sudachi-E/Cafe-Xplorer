#pragma once

#include <SDL.h>
#include <string>
#include <cmath>

namespace Gfx {
    constexpr uint32_t SCREEN_WIDTH  = 1920;
    constexpr uint32_t SCREEN_HEIGHT = 1080;

    constexpr SDL_Color COLOR_BLACK          = {0x00, 0x00, 0x00, 0xff};
    constexpr SDL_Color COLOR_FIXED_WHITE    = {0xff, 0xff, 0xff, 0xff};

    enum class Theme {
        Cafe,
        Black,
        White,
    };

    inline SDL_Color COLOR_WHITE          = {0xff, 0xff, 0xff, 0xff};
    inline SDL_Color COLOR_BACKGROUND     = {0xd4, 0xa5, 0x74, 0xff};
    inline SDL_Color COLOR_ALT_BACKGROUND = {0xc9, 0x9a, 0x6a, 0xff};
    inline SDL_Color COLOR_HIGHLIGHTED    = {0x8b, 0x5a, 0x3c, 0xff};
    inline SDL_Color COLOR_TEXT           = {0xf8, 0xf8, 0xf8, 0xff};
    inline SDL_Color COLOR_ALT_TEXT       = {0xe0, 0xd0, 0xc0, 0xff};
    inline SDL_Color COLOR_BARS           = {0x5c, 0x3d, 0x2e, 0xff};
    inline SDL_Color COLOR_ACCENT         = {0xd4, 0xa5, 0x74, 0xff};
    inline SDL_Color COLOR_HIDDEN         = {0xbf, 0xbf, 0xbf, 0xff};
    inline SDL_Color COLOR_BAR_BOTTOM_TOP = {0x3a, 0x26, 0x1a, 0xff};
    inline SDL_Color COLOR_BAR_BOTTOM_BOT = {0x28, 0x18, 0x10, 0xff};

    void SetTheme(Theme theme);
    Theme GetTheme();

    enum AlignFlags {
        ALIGN_LEFT       = 1 << 0,
        ALIGN_RIGHT      = 1 << 1,
        ALIGN_HORIZONTAL = 1 << 2,
        ALIGN_TOP        = 1 << 3,
        ALIGN_BOTTOM     = 1 << 4,
        ALIGN_VERTICAL   = 1 << 5,
        ALIGN_CENTER     = ALIGN_HORIZONTAL | ALIGN_VERTICAL,
    };

    static constexpr inline AlignFlags operator|(AlignFlags lhs, AlignFlags rhs) {
        return static_cast<AlignFlags>(static_cast<uint32_t>(lhs) | static_cast<uint32_t>(rhs));
    }

    bool Init();
    void Shutdown();
    void Clear(SDL_Color color);
    void Render();
    void DrawRectFilled(int x, int y, int w, int h, SDL_Color color);
    void DrawRectGradient(int x, int y, int w, int h, SDL_Color topColor, SDL_Color bottomColor);
    void DrawRectRounded(int x, int y, int w, int h, int radius, SDL_Color color);

    void DrawPanel(int x, int y, int w, int h, int radius = 14, int borderWidth = 4);

    void DrawRoundedOutline(int x, int y, int w, int h, int radius, SDL_Color color,
                            int thickness, SDL_Color innerColor);
    void DrawHighlightOutline(int x, int y, int w, int h, int radius,
                              int thickness, SDL_Color innerColor);
    void Print(int x, int y, int size, SDL_Color color, const std::string& text, AlignFlags align = ALIGN_LEFT | ALIGN_TOP);
    void PrintIcon(int x, int y, int size, SDL_Color color, const std::string& text, AlignFlags align = ALIGN_LEFT | ALIGN_TOP);
    void DrawFolderIcon(int x, int y, int size, SDL_Color color, AlignFlags align = ALIGN_LEFT | ALIGN_VERTICAL);
    void DrawFileIcon(int x, int y, int size, SDL_Color color, AlignFlags align = ALIGN_LEFT | ALIGN_VERTICAL);
    void DrawDiscIcon(int x, int y, int size, SDL_Color color, AlignFlags align = ALIGN_LEFT | ALIGN_VERTICAL);
    void DrawGamepadIcon(int x, int y, int size, SDL_Color color, AlignFlags align = ALIGN_LEFT | ALIGN_VERTICAL);
    void DrawMusicIcon(int x, int y, int size, SDL_Color color, AlignFlags align = ALIGN_LEFT | ALIGN_VERTICAL);
    void DrawPlayIcon(int x, int y, int size, SDL_Color color, AlignFlags align = ALIGN_LEFT | ALIGN_VERTICAL);
    void DrawReelIcon(int x, int y, int size, SDL_Color color, AlignFlags align = ALIGN_LEFT | ALIGN_VERTICAL);
    void DrawCoffeeIcon(int x, int y, int size, SDL_Color color, AlignFlags align = ALIGN_LEFT | ALIGN_VERTICAL);
    void DrawPointerCursor(int x, int y);
    void DrawPointerCursor(int x, int y, float tiltDeg);

    void SetPointerTilt(float degrees);

    class PointerSmoother {
    public:
        void Reset();
        
        void Update(int rawX, int rawY, float rawTiltDeg, int& outX, int& outY,
                    float& outTiltDeg);

    private:
        float mX       = 0.0f;
        float mY       = 0.0f;
        float mTargetX = 0.0f;
        float mTargetY = 0.0f;
        float mTiltDeg = 0.0f;
        bool  mPrimed  = false;
    };

    int GetTextWidth(int size, const std::string& text);
    int GetIconTextWidth(int size, const std::string& text);
    int GetTextHeight(int size, const std::string& text);


    std::string TruncateToWidth(const std::string& text, int size, int maxWidth);
    SDL_Renderer* GetRenderer();
}

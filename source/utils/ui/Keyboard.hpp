#pragma once

#include <functional>
#include <string>
#include <SDL_system.h>

class Keyboard {
public:
    enum class State {
        Idle,
        Visible,
        Disappearing,
    };

    static bool Init();
    static void Shutdown();

    static bool RequestKeyboard(const std::string& initialText,
                                const std::string& hint,
                                std::function<void(bool, const std::string&)> callback,
                                SDL_WiiUSWKBDKeyboardMode mode = SDL_WIIU_SWKBD_KEYBOARD_MODE_RESTRICTED,
                                std::function<void(const std::string&)> onChange = nullptr,
                                std::function<void(int, int)> onOutsideTap = nullptr);

    static void Update();
    static void Accept();

    static void Draw();

    static int PanelTop();
    
    static std::size_t EditCursor();

    static State GetState();
    static bool  IsActive();

    static State       sState;
    static std::string sInputBuffer;
    static bool        sPendingConfirmed;
    static std::function<void(bool, const std::string&)> sCallback;
};

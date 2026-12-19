#pragma once

#include <cstdint>
#include <functional>
#include <string>

class CustomKeyboard {
public:

    struct TouchState {
        bool touched = false;
        bool pressed = false;
        int  x       = 0;
        int  y       = 0;
    };

    struct PointerState {
        bool valid = false;
        int  x     = 0;
        int  y     = 0;
    };

    static void Open(const std::string& initialText,
                     const std::string& hint,
                     bool restricted,
                     std::function<void(bool, const std::string&)> callback,
                     std::function<void(const std::string&)> onChange = nullptr);

    static void Close();
    static bool IsOpen();

    static void Accept();
    static void SetOnOutsideTap(std::function<void(int, int)> callback);

    static void Update(uint32_t buttonsHeld, uint32_t buttonsPressed,
                       const TouchState& touch, const PointerState& pointer);
    static void Draw();

    static int Top();

    static std::size_t CursorIndex();

    static const std::string& GetText();
};

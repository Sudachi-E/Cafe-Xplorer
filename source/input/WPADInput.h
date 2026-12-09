#pragma once
#include <cmath>
#include "Input.h"
#include "../Gfx.hpp"
#include <padscore/wpad.h>
#include <padscore/kpad.h>

class WPADInput : public Input {
public:
    explicit WPADInput(WPADChan chan) : mChan(chan) {}

    bool update(int32_t width, int32_t height) {
        KPADStatus kpad{};
        KPADError error;

        if (KPADReadEx((KPADChan)mChan, &kpad, 1, &error) != 1 || error != KPAD_ERROR_OK) {
            mConnected = false;
            return false;
        }

        mConnected = true;
        mExtensionType = kpad.extensionType;

        if (kpad.extensionType == WPAD_EXT_PRO_CONTROLLER) {
            data.buttons_h = MapProButtons(kpad.pro.hold);
            data.buttons_d = MapProButtons(kpad.pro.trigger);
            data.buttons_r = MapProButtons(kpad.pro.release);
            data.leftStickX  = kpad.pro.leftStick.x;
            data.leftStickY  = kpad.pro.leftStick.y;
            data.rightStickX = kpad.pro.rightStick.x;
            data.rightStickY = kpad.pro.rightStick.y;
        } else if (kpad.extensionType == WPAD_EXT_CLASSIC || kpad.extensionType == WPAD_EXT_MPLUS_CLASSIC) {
            data.buttons_h = MapWiiButtons(kpad.hold) | MapClassicButtons(kpad.classic.hold);
            data.buttons_d = MapWiiButtons(kpad.trigger) | MapClassicButtons(kpad.classic.trigger);
            data.buttons_r = MapWiiButtons(kpad.release) | MapClassicButtons(kpad.classic.release);
            data.leftStickX  = kpad.classic.leftStick.x;
            data.leftStickY  = kpad.classic.leftStick.y;
            data.rightStickX = kpad.classic.rightStick.x;
            data.rightStickY = kpad.classic.rightStick.y;
        } else if (kpad.extensionType == WPAD_EXT_NUNCHUK || kpad.extensionType == WPAD_EXT_MPLUS_NUNCHUK) {
            data.buttons_h = MapWiiButtons(kpad.hold) | MapNunchukButtons(kpad.nunchuk.hold)
                           | NunchukStickToInputButtons(kpad.nunchuk.stick);
            data.buttons_d = MapWiiButtons(kpad.trigger) | MapNunchukButtons(kpad.nunchuk.trigger);
            data.buttons_r = MapWiiButtons(kpad.release) | MapNunchukButtons(kpad.nunchuk.release);
            data.leftStickX  = kpad.nunchuk.stick.x;
            data.leftStickY  = kpad.nunchuk.stick.y;
            data.rightStickX = 0.0f;
            data.rightStickY = 0.0f;
        } else if (kpad.extensionType == WPAD_EXT_CORE || kpad.extensionType == WPAD_EXT_MPLUS) {
            data.buttons_h = MapWiiButtons(kpad.hold);
            data.buttons_d = MapWiiButtons(kpad.trigger);
            data.buttons_r = MapWiiButtons(kpad.release);
            data.leftStickX  = 0.0f;
            data.leftStickY  = 0.0f;
            data.rightStickX = 0.0f;
            data.rightStickY = 0.0f;
        } else {
            data.buttons_h = kpad.hold;
            data.buttons_d = kpad.trigger;
            data.buttons_r = kpad.release;
            data.leftStickX  = 0.0f;
            data.leftStickY  = 0.0f;
            data.rightStickX = 0.0f;
            data.rightStickY = 0.0f;
        }

        data.pointerValid = false;
        data.pointerTilt  = 0.0f;
        const float rawTilt = RemoteTiltDeg(kpad.acc, kpad.posValid != 0);
        if (kpad.posValid) {
            int px = static_cast<int>((kpad.pos.x + 1.0f) * 0.5f *
                                      static_cast<float>(Gfx::SCREEN_WIDTH));
            int py = static_cast<int>((kpad.pos.y + 1.0f) * 0.5f *
                                      static_cast<float>(Gfx::SCREEN_HEIGHT));
            if (px < 0) px = 0;
            if (px >= static_cast<int>(Gfx::SCREEN_WIDTH)) {
                px = static_cast<int>(Gfx::SCREEN_WIDTH) - 1;
            }
            if (py < 0) py = 0;
            if (py >= static_cast<int>(Gfx::SCREEN_HEIGHT)) {
                py = static_cast<int>(Gfx::SCREEN_HEIGHT) - 1;
            }
            mPointerSmoother.Update(px, py, rawTilt, data.pointerX, data.pointerY,
                                    data.pointerTilt);
            data.pointerValid = true;
        }

        return true;
    }

    bool isConnected() const { return mConnected; }

    eControllerType getControllerType() const {
        if (!mConnected) return CONTROLLER_TYPE_GAMEPAD;
        if (mExtensionType == WPAD_EXT_CORE ||
            mExtensionType == WPAD_EXT_MPLUS ||
            mExtensionType == WPAD_EXT_NUNCHUK ||
            mExtensionType == WPAD_EXT_MPLUS_NUNCHUK)
            return CONTROLLER_TYPE_WIIMOTE;
        return CONTROLLER_TYPE_GAMEPAD;
    }

private:
    WPADChan mChan;
    bool mConnected = false;
    uint32_t mExtensionType = 0;
    Gfx::PointerSmoother mPointerSmoother;
    float mTiltZero   = 0.0f;
    float mTiltCosRef = 0.0f;
    float mTiltDeg    = 0.0f;
    int   mPlaneA     = 0;
    int   mPlaneB     = 2;
    bool  mTiltPrimed = false;

    float RemoteTiltDeg(const KPADVec3D& acc, bool aiming) {
        const float comp[3] = {acc.x, acc.y, acc.z};
        const float mag = std::sqrt(comp[0] * comp[0] + comp[1] * comp[1] +
                                    comp[2] * comp[2]);
        if (mag < 0.01f) return mTiltDeg;

        if (!mTiltPrimed) {
            if (!aiming) return mTiltDeg;
            int lengthAxis = 0;
            for (int i = 1; i < 3; i++) {
                if (std::fabs(comp[i]) < std::fabs(comp[lengthAxis])) lengthAxis = i;
            }
            mPlaneA = (lengthAxis + 1) % 3;
            mPlaneB = (lengthAxis + 2) % 3;
            if (mPlaneA > mPlaneB) {
                const int swap = mPlaneA;
                mPlaneA = mPlaneB;
                mPlaneB = swap;
            }
            mTiltZero   = std::atan2(comp[mPlaneA], comp[mPlaneB]) * 57.29577951f;
            mTiltCosRef = comp[mPlaneB];
            mTiltPrimed = true;
        }

        const float planar = std::sqrt(comp[mPlaneA] * comp[mPlaneA] +
                                       comp[mPlaneB] * comp[mPlaneB]);
        if (planar < 0.25f * mag) return mTiltDeg;

        float raw = std::atan2(comp[mPlaneA], comp[mPlaneB]) * 57.29577951f - mTiltZero;
        if (mTiltCosRef > 0.0f) raw = -raw;
        while (raw > 180.0f) raw -= 360.0f;
        while (raw < -180.0f) raw += 360.0f;
        mTiltDeg = raw;
        return raw;
    }

    static uint32_t MapWiiButtons(uint32_t p) {
        uint32_t m = 0;
        if (p & WPAD_BUTTON_LEFT)    m |= Input::BUTTON_LEFT;
        if (p & WPAD_BUTTON_RIGHT)   m |= Input::BUTTON_RIGHT;
        if (p & WPAD_BUTTON_DOWN)    m |= Input::BUTTON_DOWN;
        if (p & WPAD_BUTTON_UP)      m |= Input::BUTTON_UP;
        if (p & WPAD_BUTTON_PLUS)    m |= Input::BUTTON_PLUS;
        if (p & WPAD_BUTTON_B)       m |= Input::BUTTON_B;
        if (p & WPAD_BUTTON_A)       m |= Input::BUTTON_A;
        if (p & WPAD_BUTTON_MINUS)   m |= Input::BUTTON_MINUS;
        if (p & WPAD_BUTTON_HOME)    m |= Input::BUTTON_HOME;
        if (p & WPAD_BUTTON_1)       m |= Input::BUTTON_ZL;
        if (p & WPAD_BUTTON_2)       m |= Input::BUTTON_ZR;
        return m;
    }

    static uint32_t MapProButtons(uint32_t p) {
        uint32_t m = 0;
        if (p & WPAD_PRO_BUTTON_A)     m |= Input::BUTTON_A;
        if (p & WPAD_PRO_BUTTON_B)     m |= Input::BUTTON_B;
        if (p & WPAD_PRO_BUTTON_X)     m |= Input::BUTTON_X;
        if (p & WPAD_PRO_BUTTON_Y)     m |= Input::BUTTON_Y;
        if (p & WPAD_PRO_BUTTON_LEFT)  m |= Input::BUTTON_LEFT;
        if (p & WPAD_PRO_BUTTON_RIGHT) m |= Input::BUTTON_RIGHT;
        if (p & WPAD_PRO_BUTTON_UP)    m |= Input::BUTTON_UP;
        if (p & WPAD_PRO_BUTTON_DOWN)  m |= Input::BUTTON_DOWN;
        if (p & WPAD_PRO_BUTTON_L)     m |= Input::BUTTON_L;
        if (p & WPAD_PRO_BUTTON_R)     m |= Input::BUTTON_R;
        if (p & WPAD_PRO_BUTTON_PLUS)  m |= Input::BUTTON_PLUS;
        if (p & WPAD_PRO_TRIGGER_ZL)   m |= Input::BUTTON_ZL;
        if (p & WPAD_PRO_TRIGGER_ZR)   m |= Input::BUTTON_ZR;
        if (p & WPAD_PRO_STICK_L_EMULATION_UP)    m |= Input::BUTTON_UP;
        if (p & WPAD_PRO_STICK_L_EMULATION_DOWN)  m |= Input::BUTTON_DOWN;
        if (p & WPAD_PRO_STICK_L_EMULATION_LEFT)  m |= Input::BUTTON_LEFT;
        if (p & WPAD_PRO_STICK_L_EMULATION_RIGHT) m |= Input::BUTTON_RIGHT;
        return m;
    }

    static uint32_t MapClassicButtons(uint32_t p) {
        uint32_t m = 0;
        if (p & WPAD_CLASSIC_BUTTON_A)      m |= Input::BUTTON_A;
        if (p & WPAD_CLASSIC_BUTTON_B)      m |= Input::BUTTON_B;
        if (p & WPAD_CLASSIC_BUTTON_X)      m |= Input::BUTTON_X;
        if (p & WPAD_CLASSIC_BUTTON_Y)      m |= Input::BUTTON_Y;
        if (p & WPAD_CLASSIC_BUTTON_LEFT)   m |= Input::BUTTON_LEFT;
        if (p & WPAD_CLASSIC_BUTTON_RIGHT)  m |= Input::BUTTON_RIGHT;
        if (p & WPAD_CLASSIC_BUTTON_UP)     m |= Input::BUTTON_UP;
        if (p & WPAD_CLASSIC_BUTTON_DOWN)   m |= Input::BUTTON_DOWN;
        if (p & WPAD_CLASSIC_BUTTON_PLUS)   m |= Input::BUTTON_PLUS;
        if (p & WPAD_CLASSIC_BUTTON_MINUS)  m |= Input::BUTTON_MINUS;
        if (p & WPAD_CLASSIC_BUTTON_HOME)   m |= Input::BUTTON_HOME;
        if (p & WPAD_CLASSIC_BUTTON_L)      m |= Input::BUTTON_L;
        if (p & WPAD_CLASSIC_BUTTON_R)      m |= Input::BUTTON_R;
        if (p & WPAD_CLASSIC_BUTTON_ZL)     m |= Input::BUTTON_ZL;
        if (p & WPAD_CLASSIC_BUTTON_ZR)     m |= Input::BUTTON_ZR;
        return m;
    }

    static uint32_t MapNunchukButtons(uint32_t p) {
        uint32_t m = 0;
        if (p & WPAD_NUNCHUK_BUTTON_C)      m |= Input::BUTTON_ZR;
        if (p & WPAD_NUNCHUK_BUTTON_Z)      m |= Input::BUTTON_ZL;
        return m;
    }

    static uint32_t NunchukStickToInputButtons(const KPADVec2D &stick) {
        uint32_t m = 0;
        if (stick.x > 0.25f)  m |= Input::BUTTON_RIGHT;
        if (stick.x < -0.25f) m |= Input::BUTTON_LEFT;
        if (stick.y > 0.25f)  m |= Input::BUTTON_UP;
        if (stick.y < -0.25f) m |= Input::BUTTON_DOWN;
        return m;
    }
};

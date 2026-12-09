#include "Keyboard.hpp"
#include "CustomKeyboard.hpp"
#include "Settings.hpp"
#include "../Gfx.hpp"
#include <SDL.h>
#include <SDL_system.h>
#include <SDL_syswm.h>
#include <nn/swkbd.h>
#include <vpad/input.h>
#include <cmath>
#include <padscore/kpad.h>
#include <whb/log.h>

Keyboard::State Keyboard::sState            = Keyboard::State::Idle;
std::string     Keyboard::sInputBuffer;
bool            Keyboard::sPendingConfirmed = false;
std::function<void(bool, const std::string&)> Keyboard::sCallback;

static bool     sUsingCustom = false;
static bool     sCustomPrimed = false;
static uint32_t sPrevButtons = 0;
static bool     sPrevTouched = false;
static bool     sPointerValid = false;
static int      sPointerX     = 0;
static int      sPointerY     = 0;
static Gfx::PointerSmoother sPointerSmoother;
static float    sPointerTilt  = 0.0f;
static float    sTiltZero     = 0.0f;
static float    sTiltCosRef   = 0.0f;
static float    sTiltDeg      = 0.0f;
static int      sTiltPlaneA   = 0;
static int      sTiltPlaneB   = 2;
static bool     sTiltPrimed   = false;

static float RemoteTiltDeg(const KPADVec3D& acc, bool aiming) {
    const float comp[3] = {acc.x, acc.y, acc.z};
    const float mag = std::sqrt(comp[0] * comp[0] + comp[1] * comp[1] +
                                comp[2] * comp[2]);
    if (mag < 0.01f) return sTiltDeg;

    if (!sTiltPrimed) {

        if (!aiming) return sTiltDeg;
        int lengthAxis = 0;
        for (int i = 1; i < 3; i++) {
            if (std::fabs(comp[i]) < std::fabs(comp[lengthAxis])) lengthAxis = i;
        }
        sTiltPlaneA = (lengthAxis + 1) % 3;
        sTiltPlaneB = (lengthAxis + 2) % 3;
        if (sTiltPlaneA > sTiltPlaneB) {
            const int swap = sTiltPlaneA;
            sTiltPlaneA = sTiltPlaneB;
            sTiltPlaneB = swap;
        }
        sTiltZero   = std::atan2(comp[sTiltPlaneA], comp[sTiltPlaneB]) * 57.29577951f;
        sTiltCosRef = comp[sTiltPlaneB];
        sTiltPrimed = true;
    }

    const float planar = std::sqrt(comp[sTiltPlaneA] * comp[sTiltPlaneA] +
                                   comp[sTiltPlaneB] * comp[sTiltPlaneB]);
    if (planar < 0.25f * mag) return sTiltDeg;

    float raw = std::atan2(comp[sTiltPlaneA], comp[sTiltPlaneB]) * 57.29577951f - sTiltZero;
    if (sTiltCosRef > 0.0f) raw = -raw;
    while (raw > 180.0f) raw -= 360.0f;
    while (raw < -180.0f) raw += 360.0f;
    sTiltDeg = raw;
    return raw;
}

static uint32_t MapWiimoteToVPADButtons(uint32_t wiimoteButtons) {
    uint32_t vpadButtons = 0;
    if (wiimoteButtons & WPAD_BUTTON_LEFT)   vpadButtons |= VPAD_BUTTON_LEFT;
    if (wiimoteButtons & WPAD_BUTTON_RIGHT)  vpadButtons |= VPAD_BUTTON_RIGHT;
    if (wiimoteButtons & WPAD_BUTTON_DOWN)   vpadButtons |= VPAD_BUTTON_DOWN;
    if (wiimoteButtons & WPAD_BUTTON_UP)     vpadButtons |= VPAD_BUTTON_UP;
    if (wiimoteButtons & WPAD_BUTTON_A)      vpadButtons |= VPAD_BUTTON_A;
    if (wiimoteButtons & WPAD_BUTTON_B)      vpadButtons |= VPAD_BUTTON_B;
    if (wiimoteButtons & WPAD_BUTTON_1)      vpadButtons |= VPAD_BUTTON_X;
    if (wiimoteButtons & WPAD_BUTTON_2)      vpadButtons |= VPAD_BUTTON_Y;
    if (wiimoteButtons & WPAD_BUTTON_PLUS)   vpadButtons |= VPAD_BUTTON_PLUS;
    if (wiimoteButtons & WPAD_BUTTON_MINUS)  vpadButtons |= VPAD_BUTTON_MINUS;
    if (wiimoteButtons & WPAD_BUTTON_HOME)   vpadButtons |= VPAD_BUTTON_HOME;
    return vpadButtons;
}

static uint32_t MapClassicToVPADButtons(uint32_t classicButtons) {
    uint32_t vpadButtons = 0;
    if (classicButtons & WPAD_CLASSIC_BUTTON_A)      vpadButtons |= VPAD_BUTTON_A;
    if (classicButtons & WPAD_CLASSIC_BUTTON_B)      vpadButtons |= VPAD_BUTTON_B;
    if (classicButtons & WPAD_CLASSIC_BUTTON_X)      vpadButtons |= VPAD_BUTTON_X;
    if (classicButtons & WPAD_CLASSIC_BUTTON_Y)      vpadButtons |= VPAD_BUTTON_Y;
    if (classicButtons & WPAD_CLASSIC_BUTTON_LEFT)   vpadButtons |= VPAD_BUTTON_LEFT;
    if (classicButtons & WPAD_CLASSIC_BUTTON_RIGHT)  vpadButtons |= VPAD_BUTTON_RIGHT;
    if (classicButtons & WPAD_CLASSIC_BUTTON_UP)     vpadButtons |= VPAD_BUTTON_UP;
    if (classicButtons & WPAD_CLASSIC_BUTTON_DOWN)   vpadButtons |= VPAD_BUTTON_DOWN;
    if (classicButtons & WPAD_CLASSIC_BUTTON_PLUS)   vpadButtons |= VPAD_BUTTON_PLUS;
    if (classicButtons & WPAD_CLASSIC_BUTTON_MINUS)  vpadButtons |= VPAD_BUTTON_MINUS;
    if (classicButtons & WPAD_CLASSIC_BUTTON_HOME)   vpadButtons |= VPAD_BUTTON_HOME;
    if (classicButtons & WPAD_CLASSIC_BUTTON_L)      vpadButtons |= VPAD_BUTTON_L;
    if (classicButtons & WPAD_CLASSIC_BUTTON_R)      vpadButtons |= VPAD_BUTTON_R;
    if (classicButtons & WPAD_CLASSIC_BUTTON_ZL)     vpadButtons |= VPAD_BUTTON_ZL;
    if (classicButtons & WPAD_CLASSIC_BUTTON_ZR)     vpadButtons |= VPAD_BUTTON_ZR;
    return vpadButtons;
}

static uint32_t MapNunchukToVPADButtons(uint32_t nunchukButtons) {
    uint32_t vpadButtons = 0;
    if (nunchukButtons & WPAD_NUNCHUK_BUTTON_C) vpadButtons |= VPAD_BUTTON_ZR;
    if (nunchukButtons & WPAD_NUNCHUK_BUTTON_Z) vpadButtons |= VPAD_BUTTON_ZL;
    return vpadButtons;
}

static uint32_t NunchukStickToVPADButtons(const KPADVec2D &stick) {
    uint32_t vpadButtons = 0;
    if (stick.x > 0.25f)  vpadButtons |= VPAD_BUTTON_RIGHT;
    if (stick.x < -0.25f) vpadButtons |= VPAD_BUTTON_LEFT;
    if (stick.y > 0.25f)  vpadButtons |= VPAD_BUTTON_UP;
    if (stick.y < -0.25f) vpadButtons |= VPAD_BUTTON_DOWN;
    return vpadButtons;
}

static uint32_t MapProToVPADButtons(uint32_t proButtons) {
    uint32_t vpadButtons = 0;
    if (proButtons & WPAD_PRO_BUTTON_A)      vpadButtons |= VPAD_BUTTON_A;
    if (proButtons & WPAD_PRO_BUTTON_B)      vpadButtons |= VPAD_BUTTON_B;
    if (proButtons & WPAD_PRO_BUTTON_X)      vpadButtons |= VPAD_BUTTON_X;
    if (proButtons & WPAD_PRO_BUTTON_Y)      vpadButtons |= VPAD_BUTTON_Y;
    if (proButtons & WPAD_PRO_BUTTON_LEFT)   vpadButtons |= VPAD_BUTTON_LEFT;
    if (proButtons & WPAD_PRO_BUTTON_RIGHT)  vpadButtons |= VPAD_BUTTON_RIGHT;
    if (proButtons & WPAD_PRO_BUTTON_UP)     vpadButtons |= VPAD_BUTTON_UP;
    if (proButtons & WPAD_PRO_BUTTON_DOWN)   vpadButtons |= VPAD_BUTTON_DOWN;
    if (proButtons & WPAD_PRO_BUTTON_PLUS)   vpadButtons |= VPAD_BUTTON_PLUS;
    if (proButtons & WPAD_PRO_BUTTON_MINUS)  vpadButtons |= VPAD_BUTTON_MINUS;
    if (proButtons & WPAD_PRO_BUTTON_HOME)   vpadButtons |= VPAD_BUTTON_HOME;
    if (proButtons & WPAD_PRO_BUTTON_L)      vpadButtons |= VPAD_BUTTON_L;
    if (proButtons & WPAD_PRO_BUTTON_R)      vpadButtons |= VPAD_BUTTON_R;
    if (proButtons & WPAD_PRO_TRIGGER_ZL)    vpadButtons |= VPAD_BUTTON_ZL;
    if (proButtons & WPAD_PRO_TRIGGER_ZR)    vpadButtons |= VPAD_BUTTON_ZR;
    if (proButtons & WPAD_PRO_STICK_L_EMULATION_LEFT)  vpadButtons |= VPAD_BUTTON_LEFT;
    if (proButtons & WPAD_PRO_STICK_L_EMULATION_RIGHT) vpadButtons |= VPAD_BUTTON_RIGHT;
    if (proButtons & WPAD_PRO_STICK_L_EMULATION_UP)    vpadButtons |= VPAD_BUTTON_UP;
    if (proButtons & WPAD_PRO_STICK_L_EMULATION_DOWN)  vpadButtons |= VPAD_BUTTON_DOWN;
    return vpadButtons;
}

static int SDLCALL KeyboardEventWatch(void* /*userdata*/, SDL_Event* event) {
    if (Keyboard::sState == Keyboard::State::Idle) {
        return 1;
    }

    if (event->type == SDL_TEXTINPUT) {
        if (Keyboard::sState == Keyboard::State::Visible) {
            Keyboard::sInputBuffer += event->text.text;
        }
        return 0;
    }

#if defined(SDL_VIDEO_DRIVER_WIIU)
    if (event->type == SDL_SYSWMEVENT) {
        unsigned wiiuEvent = event->syswm.msg->msg.wiiu.event;

        if (wiiuEvent == SDL_WIIU_SYSWM_SWKBD_OK_START_EVENT) {
            Keyboard::sInputBuffer.clear();
            return 0;
        }

        if (wiiuEvent == SDL_WIIU_SYSWM_SWKBD_OK_FINISH_EVENT) {
            Keyboard::sPendingConfirmed = true;
            Keyboard::sState = Keyboard::State::Disappearing;
            SDL_StopTextInput();
            return 0;
        }

        if (wiiuEvent == SDL_WIIU_SYSWM_SWKBD_CANCEL_EVENT) {
            Keyboard::sPendingConfirmed = false;
            Keyboard::sState = Keyboard::State::Disappearing;
            SDL_StopTextInput();
            return 0;
        }
    }
#endif

    return 1;
}

bool Keyboard::Init() {
    SDL_SetHint(SDL_HINT_ENABLE_SCREEN_KEYBOARD, "1");
    SDL_EventState(SDL_SYSWMEVENT, SDL_ENABLE);
    SDL_AddEventWatch(KeyboardEventWatch, nullptr);
    sState       = State::Idle;
    sUsingCustom  = false;
    sCustomPrimed = false;
    sPrevButtons  = 0;
    sPrevTouched  = false;
    sPointerValid = false;
    sPointerSmoother.Reset();
    WHBLogPrintf("Keyboard::Init: complete");
    return true;
}

void Keyboard::Shutdown() {
    SDL_DelEventWatch(KeyboardEventWatch, nullptr);
    if (sUsingCustom) {
        CustomKeyboard::Close();
    } else if (sState != State::Idle) {
        SDL_StopTextInput();
    }
    sCallback     = nullptr;
    sState        = State::Idle;
    sUsingCustom  = false;
    sCustomPrimed = false;
    sPrevButtons  = 0;
    sPrevTouched  = false;
    sPointerValid = false;
    sPointerSmoother.Reset();
}

bool Keyboard::RequestKeyboard(const std::string& initialText,
                               const std::string& hint,
                               std::function<void(bool, const std::string&)> callback,
                               SDL_WiiUSWKBDKeyboardMode mode,
                               std::function<void(const std::string&)> onChange) {
    if (sState != State::Idle) {
        return false;
    }

    sInputBuffer      = "";
    sPendingConfirmed = false;

    if (Settings::GetKeyboardType() == KeyboardType::Custom) {
        sUsingCustom  = true;
        sCallback     = nullptr;
        sPrevButtons  = 0;
        sPrevTouched  = false;
        sPointerValid = false;
        sPointerSmoother.Reset();
        sCustomPrimed = false;
        CustomKeyboard::Open(initialText, hint,
                             mode == SDL_WIIU_SWKBD_KEYBOARD_MODE_RESTRICTED,
                             std::move(callback), std::move(onChange));
        sState = State::Visible;
        WHBLogPrintf("Keyboard::RequestKeyboard: custom keyboard");
        return true;
    }

    sUsingCustom = false;
    sCallback    = callback;

    SDL_WiiUSetSWKBDInitialText(initialText.empty() ? nullptr : initialText.c_str());
    SDL_WiiUSetSWKBDHintText(hint.empty() ? nullptr : hint.c_str());
    SDL_WiiUSetSWKBDHighlightInitialText(!initialText.empty() ? SDL_TRUE : SDL_FALSE);
    SDL_WiiUSetSWKBDShowCopyPasteButtons(SDL_TRUE);
    SDL_WiiUSetSWKBDKeyboardMode(mode);

    SDL_StartTextInput();
    sState = State::Visible;
    return true;
}

void Keyboard::Update() {
    if (sState == State::Idle) return;

    VPADStatus    vpadStatus{};
    VPADReadError vpadError;
    VPADTouchData touchData{};
    bool vpadValid = false;

    if (VPADRead(VPAD_CHAN_0, &vpadStatus, 1, &vpadError) > 0 &&
        vpadError == VPAD_READ_SUCCESS) {
        VPADTouchData calibrated{};
        VPADGetTPCalibratedPoint(VPAD_CHAN_0, &calibrated, &vpadStatus.tpFiltered1);
        touchData = calibrated;
        vpadStatus.tpNormal    = calibrated;
        vpadStatus.tpFiltered1 = calibrated;
        vpadStatus.tpFiltered2 = calibrated;
        vpadValid = true;
    }

    sPointerValid = false;

    KPADStatus kpadStatus[4]{};
    for (int i = 0; i < 4; ++i) {
        KPADError kpadError;
        if (KPADReadEx(static_cast<KPADChan>(i), &kpadStatus[i], 1, &kpadError) > 0 &&
            kpadError == KPAD_ERROR_OK) {
            switch (kpadStatus[i].extensionType) {
            case WPAD_EXT_PRO_CONTROLLER:
                vpadStatus.hold    |= MapProToVPADButtons(kpadStatus[i].pro.hold);
                vpadStatus.trigger |= MapProToVPADButtons(kpadStatus[i].pro.trigger);
                vpadStatus.release |= MapProToVPADButtons(kpadStatus[i].pro.release);
                vpadValid = true;
                break;
            case WPAD_EXT_CLASSIC:
            case WPAD_EXT_MPLUS_CLASSIC:
                vpadStatus.hold    |= MapWiimoteToVPADButtons(kpadStatus[i].hold)
                                    | MapClassicToVPADButtons(kpadStatus[i].classic.hold);
                vpadStatus.trigger |= MapWiimoteToVPADButtons(kpadStatus[i].trigger)
                                    | MapClassicToVPADButtons(kpadStatus[i].classic.trigger);
                vpadStatus.release |= MapWiimoteToVPADButtons(kpadStatus[i].release)
                                    | MapClassicToVPADButtons(kpadStatus[i].classic.release);
                vpadValid = true;
                break;
            case WPAD_EXT_NUNCHUK:
            case WPAD_EXT_MPLUS_NUNCHUK:
                vpadStatus.hold    |= MapWiimoteToVPADButtons(kpadStatus[i].hold)
                                    | MapNunchukToVPADButtons(kpadStatus[i].nunchuk.hold)
                                    | NunchukStickToVPADButtons(kpadStatus[i].nunchuk.stick);
                vpadStatus.trigger |= MapWiimoteToVPADButtons(kpadStatus[i].trigger)
                                    | MapNunchukToVPADButtons(kpadStatus[i].nunchuk.trigger);
                vpadStatus.release |= MapWiimoteToVPADButtons(kpadStatus[i].release)
                                    | MapNunchukToVPADButtons(kpadStatus[i].nunchuk.release);
                vpadValid = true;
                break;
            case WPAD_EXT_CORE:
            case WPAD_EXT_MPLUS:
                vpadStatus.hold    |= MapWiimoteToVPADButtons(kpadStatus[i].hold);
                vpadStatus.trigger |= MapWiimoteToVPADButtons(kpadStatus[i].trigger);
                vpadStatus.release |= MapWiimoteToVPADButtons(kpadStatus[i].release);
                vpadValid = true;
                break;
            }

            const float rawTilt = RemoteTiltDeg(kpadStatus[i].acc,
                                               kpadStatus[i].posValid != 0);
            if (kpadStatus[i].posValid) {
                int rawX = static_cast<int>((kpadStatus[i].pos.x + 1.0f) * 0.5f *
                                            static_cast<float>(Gfx::SCREEN_WIDTH));
                int rawY = static_cast<int>((kpadStatus[i].pos.y + 1.0f) * 0.5f *
                                            static_cast<float>(Gfx::SCREEN_HEIGHT));
                if (rawX < 0) rawX = 0;
                if (rawX >= static_cast<int>(Gfx::SCREEN_WIDTH)) {
                    rawX = static_cast<int>(Gfx::SCREEN_WIDTH) - 1;
                }
                if (rawY < 0) rawY = 0;
                if (rawY >= static_cast<int>(Gfx::SCREEN_HEIGHT)) {
                    rawY = static_cast<int>(Gfx::SCREEN_HEIGHT) - 1;
                }
                sPointerSmoother.Update(rawX, rawY, rawTilt, sPointerX, sPointerY,
                                        sPointerTilt);
                Gfx::SetPointerTilt(sPointerTilt);
                sPointerValid = true;
            }
        }
    }

    if (!sUsingCustom && vpadValid) {
        SDL_WiiUSetSWKBDVPAD(&vpadStatus);
    }

    SDL_PumpEvents();

    if (sUsingCustom) {
        const uint32_t held = vpadValid ? vpadStatus.hold : 0;

        if (!sCustomPrimed) {
            sCustomPrimed = true;
            sPrevButtons  = held;
            sPrevTouched  = vpadValid && touchData.touched != 0;
            return;
        }

        const uint32_t pressed = held & ~sPrevButtons;
        sPrevButtons = held;

        CustomKeyboard::TouchState touch;
        touch.touched = vpadValid && touchData.touched != 0;
        if (touch.touched) {
            touch.x = static_cast<int>(touchData.x);
            touch.y = static_cast<int>(touchData.y);
        }
        touch.pressed = touch.touched && !sPrevTouched;
        sPrevTouched  = touch.touched;

        CustomKeyboard::PointerState pointer;
        pointer.valid = sPointerValid;
        pointer.x     = sPointerX;
        pointer.y     = sPointerY;

        CustomKeyboard::Update(held, pressed, touch, pointer);
        if (!CustomKeyboard::IsOpen()) {
            sState = State::Idle;
        }
        return;
    }

    if (sState == State::Disappearing) {
        if (nn::swkbd::GetStateInputForm() == nn::swkbd::State::Hidden) {
            sState = State::Idle;
            if (sCallback) {
                sCallback(sPendingConfirmed, sInputBuffer);
                sCallback = nullptr;
            }
        }
    }
}

void Keyboard::Draw() {
    if (sUsingCustom) {
        CustomKeyboard::Draw();
    }
}

int Keyboard::PanelTop() {
    return CustomKeyboard::Top();
}

std::size_t Keyboard::EditCursor() {
    return CustomKeyboard::CursorIndex();
}

Keyboard::State Keyboard::GetState() { return sState; }
bool            Keyboard::IsActive() { return sState != State::Idle; }

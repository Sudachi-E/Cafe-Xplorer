#include "TextEditorScreen.hpp"
#include "../Gfx.hpp"
#include "../utils/ui/Keyboard.hpp"
#include "../filemanager/PathConverter.hpp"
#include <fstream>
#include <sstream>

namespace {

constexpr int LINE_TOP      = 95;
constexpr int LINE_HEIGHT   = 40;
constexpr int DRAG_DISTANCE = 20;

constexpr int MODAL_WIDTH    = 800;
constexpr int MODAL_HEIGHT   = 400;
constexpr int MODAL_OPTION_Y = 140;
constexpr int MODAL_OPTION_H = 60;
constexpr int MODAL_STEP     = 70;

static uint32_t HintButtonForLabel(const std::string &label) {
    if (label == "Edit Mode")                 return Input::BUTTON_Y;
    if (label == "Edit")                      return Input::BUTTON_A;
    if (label == "Delete")                    return Input::BUTTON_X;
    if (label == "Insert")                    return Input::BUTTON_Y;
    if (label == "Save")                      return Input::BUTTON_L;
    if (label == "Cancel")                    return Input::BUTTON_R;
    if (label == "Close" || label == "View")  return Input::BUTTON_B;
    return 0;
}

}

TextEditorScreen::TextEditorScreen(const std::string& filePath, bool readOnly)
    : mFilePath(filePath), mCursorLine(0), mCursorCol(0), mScrollOffset(0),
      mModified(false), mShouldClose(false), mReadOnly(readOnly), mMode(MODE_VIEW),
      mWaitingForKeyboard(false), mShowSaveModal(false), mSaveModalSelection(0),
      mWaitingForSaveAsPath(false), mLastUpdateTick(0), mHoldTimer(0.0f), mRepeatAccum(0.0f),
      mTouchTracking(false), mTouchScrolling(false), mTouchStartY(0), mTouchLastY(0),
      mTouchAccum(0), mTouchTapLine(-1),
      mPointerValid(false), mPointerX(0), mPointerY(0), mPointerLine(-1),
      mPointerHint(-1), mPointerHintButton(0) {
    
    if (!LoadFile()) {
        mLines.push_back("");
    }
}

TextEditorScreen::~TextEditorScreen() {
}

bool TextEditorScreen::LoadFile() {
    std::string realPath = PathConverter::ToRealPath(mFilePath);
    std::ifstream file(realPath);
    if (!file.is_open()) {
        return false;
    }
    
    mLines.clear();
    std::string line;
    while (std::getline(file, line)) {
        mLines.push_back(line);
    }
    
    file.close();
    
    if (mLines.empty()) {
        mLines.push_back("");
    }
    
    return true;
}

bool TextEditorScreen::SaveFile() {
    if (mReadOnly) {
        return false;
    }
    std::string realPath = PathConverter::ToRealPath(mFilePath);
    std::ofstream file(realPath);
    if (!file.is_open()) {
        return false;
    }
    
    for (size_t i = 0; i < mLines.size(); i++) {
        file << mLines[i];
        if (i < mLines.size() - 1) {
            file << "\n";
        }
    }
    
    file.close();
    mModified = false;
    return true;
}

void TextEditorScreen::Draw() {
    Gfx::Clear(Gfx::COLOR_BACKGROUND);
    
    std::string filename = mFilePath;
    size_t lastSlash = mFilePath.find_last_of('/');
    if (lastSlash != std::string::npos) {
        filename = mFilePath.substr(lastSlash + 1);
    }
    
    std::string title = filename;
    if (mModified) {
        title += " *";
    }
    if (mReadOnly) {
        title += " (Read Only)";
    }
    
    DrawTopBar(title.c_str());
    
    int y = LINE_TOP + 5;
    const int lineHeight = LINE_HEIGHT;
    int listBottom = static_cast<int>(Gfx::SCREEN_HEIGHT) - 105;
    if (mWaitingForKeyboard) {
        listBottom = Keyboard::PanelTop() - 10;
    }
    int visibleLines = (listBottom - LINE_TOP) / LINE_HEIGHT;
    if (visibleLines < 1) {
        visibleLines = 1;
    }
    
    if (mCursorLine < mScrollOffset) {
        mScrollOffset = mCursorLine;
    } else if (mCursorLine >= mScrollOffset + visibleLines) {
        mScrollOffset = mCursorLine - visibleLines + 1;
    }
    
    for (size_t i = mScrollOffset; i < mLines.size() && i < mScrollOffset + visibleLines; i++) {
        const bool isHovered =
            (mMode == MODE_VIEW && i == static_cast<size_t>(mPointerLine));
        const bool isCursorLine = isHovered || (i == mCursorLine && mMode == MODE_EDIT);
        
        Gfx::DrawRectFilled(20, y - 5, 80, lineHeight, Gfx::COLOR_ALT_BACKGROUND);
        
        std::string lineNum = std::to_string(i + 1);
        Gfx::Print(60, y + 15, 28, Gfx::COLOR_ALT_TEXT, lineNum, Gfx::ALIGN_HORIZONTAL | Gfx::ALIGN_VERTICAL);
        
        if (isCursorLine) {
            Gfx::DrawRectFilled(110, y - 5, Gfx::SCREEN_WIDTH - 130, lineHeight, Gfx::COLOR_HIGHLIGHTED);
            Gfx::DrawHighlightOutline(110, y - 5, Gfx::SCREEN_WIDTH - 130, lineHeight, 0, 3,
                                      Gfx::COLOR_HIGHLIGHTED);
        }
        
        std::string displayLine = mLines[i];
        if (displayLine.length() > 100) {
            displayLine = displayLine.substr(0, 100) + "...";
        }
        
        Gfx::Print(120, y + 15, 28, isCursorLine ? Gfx::COLOR_WHITE : Gfx::COLOR_TEXT, 
                   displayLine, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);

        // Blinking caret where the keyboard is inserting at the line.
        if (mMode == MODE_EDIT && mWaitingForKeyboard && i == static_cast<size_t>(mCursorLine)) {
            size_t caretIndex = Keyboard::EditCursor();
            if (caretIndex > 100) {
                caretIndex = 100;
            }
            if ((SDL_GetTicks() / 500) % 2 == 0) {
                const int caretX = 120 + Gfx::GetTextWidth(28, mLines[i].substr(0, caretIndex));
                Gfx::DrawRectFilled(caretX + 1, y + 2, 3, lineHeight - 14, Gfx::COLOR_WHITE);
            }
        }
        
        y += lineHeight;
    }
    
    const std::string centerHint = BottomBarCenterHint();
    DrawBottomBar(BottomBarLeftHint(), centerHint.c_str(), BottomBarRightHint(), mPointerHint);
    
    if (mShowSaveModal) {
        DrawSaveModal();
    }

    if (mPointerValid && !Keyboard::IsActive()) {
        Gfx::DrawPointerCursor(mPointerX, mPointerY);
    }
}

void TextEditorScreen::OnKeyboardResult(bool confirmed, const std::string& text) {
    mWaitingForKeyboard = false;
    
    if (confirmed) {
        mLines[mCursorLine] = text;
        mModified = true;
    }
}

void TextEditorScreen::BeginLineEdit() {
    if (mWaitingForKeyboard || mWaitingForSaveAsPath || mLines.empty()) {
        return;
    }
    mWaitingForKeyboard = true;
    const std::string original = mLines[mCursorLine];
    const bool wasModified = mModified;
    Keyboard::RequestKeyboard(
        original,
        "Edit line",
        [this, original, wasModified](bool confirmed, const std::string& text) {
            if (!confirmed) {
                mLines[mCursorLine] = original;
                mModified = wasModified;
            }
            this->OnKeyboardResult(confirmed, text);
        },
        SDL_WIIU_SWKBD_KEYBOARD_MODE_RESTRICTED,
        [this](const std::string& text) {
            mLines[mCursorLine] = text;
            mModified = true;
        }
    );
}

bool TextEditorScreen::Update(Input &input) {
    if (mWaitingForKeyboard || mWaitingForSaveAsPath) {
        return true;
    }

    ApplyTouch(input);
    ApplyPointer(input);

    if ((input.data.buttons_d & Input::BUTTON_A) != 0 && mPointerHintButton != 0) {
        input.data.buttons_d = (input.data.buttons_d & ~static_cast<uint32_t>(Input::BUTTON_A)) |
                               mPointerHintButton;
    }
    
    if (mShowSaveModal) {
        if (input.data.buttons_d & Input::BUTTON_DOWN) {
            mSaveModalSelection = (mSaveModalSelection + 1) % 3;
        }
        
        if (input.data.buttons_d & Input::BUTTON_UP) {
            mSaveModalSelection = (mSaveModalSelection + 2) % 3;
        }
        
        if (input.data.buttons_d & Input::BUTTON_A) {
            mShowSaveModal = false;
            
            switch (mSaveModalSelection) {
                case 0:
                    if (SaveFile()) {
                        mShouldClose = true;
                    }
                    break;
                    
                case 1:
                    mWaitingForSaveAsPath = true;
                    Keyboard::RequestKeyboard(
                        mFilePath,
                        "Save as...",
                        [this](bool confirmed, const std::string& text) {
                            this->OnSaveAsKeyboardResult(confirmed, text);
                        }
                    );
                    break;
                    
                case 2:
                    mShouldClose = true;
                    break;
            }
        }
        
        if (input.data.buttons_d & Input::BUTTON_B) {
            mShowSaveModal = false;
        }
        
        return true;
    }
    
    if (mMode == MODE_VIEW) {
        HandleVerticalNav(input);
        
                if (!mReadOnly && (input.data.buttons_d & Input::BUTTON_Y)) {
            mMode = MODE_EDIT;
        }
        
        if (!mReadOnly && (input.data.buttons_d & Input::BUTTON_A) && mPointerLine >= 0) {
            mMode = MODE_EDIT;
        }
        
        if (input.data.buttons_d & Input::BUTTON_B) {
            if (mModified) {
                mShowSaveModal = true;
                mSaveModalSelection = 0;
            } else {
                mShouldClose = true;
            }
        }
    } else {
        HandleVerticalNav(input);
        
        if (input.data.buttons_d & Input::BUTTON_A) {
            BeginLineEdit();
        }
        
        if (input.data.buttons_d & Input::BUTTON_X) {
            if (mLines.size() > 1) {
                mLines.erase(mLines.begin() + mCursorLine);
                if (mCursorLine >= mLines.size()) {
                    mCursorLine = mLines.size() - 1;
                }
                mModified = true;
            }
        }
        
        if (input.data.buttons_d & Input::BUTTON_Y) {
            mLines.insert(mLines.begin() + mCursorLine + 1, "");
            mCursorLine++;
            mModified = true;
        }
        
        if (input.data.buttons_d & Input::BUTTON_L) {
            if (SaveFile()) {
                mMode = MODE_VIEW;
            }
        }
        
        if (input.data.buttons_d & Input::BUTTON_R) {
            LoadFile();
            mModified = false;
            mMode = MODE_VIEW;
        }
        
        if (input.data.buttons_d & Input::BUTTON_B) {
            mMode = MODE_VIEW;
        }
    }
    
    if (input.data.buttons_d & Input::BUTTON_HOME) {
        if (mModified) {
            mShowSaveModal = true;
            mSaveModalSelection = 0;
        } else {
            mShouldClose = true;
        }
    }
    
    return !mShouldClose;
}

void TextEditorScreen::ApplyTouch(Input &input) {
    const int tx = input.data.touchX;
    const int ty = input.data.touchY;

    if (mShowSaveModal) {
        if (!input.data.touchPressed) {
            return;
        }

        for (int i = 0; i < 3; i++) {
            if (SaveModalRowRect(i).Contains(tx, ty)) {
                mSaveModalSelection = i;
                input.data.buttons_d |= Input::BUTTON_A;
                return;
            }
        }
        input.data.buttons_d |= Input::BUTTON_B;
        return;
    }

    if (ApplyHintTap(input, HintButtonForLabel, BottomBarLeftHint(),
                     BottomBarCenterHint().c_str(), BottomBarRightHint(),
                     mPointerHint, mPointerHintButton)) {
        return;
    }

    const int visibleRows = (static_cast<int>(Gfx::SCREEN_HEIGHT) - 200) / LINE_HEIGHT;

    if (input.data.touchPressed) {
        mTouchTracking  = ty >= LINE_TOP;
        mTouchScrolling = false;
        mTouchStartY    = ty;
        mTouchLastY     = ty;
        mTouchAccum     = 0;
        mTouchTapLine   = -1;

        if (mTouchTracking) {
            const int row = (ty - LINE_TOP) / LINE_HEIGHT;
            const size_t index = mScrollOffset + static_cast<size_t>(row);
            if (row < visibleRows && index < mLines.size()) {
                mTouchTapLine = static_cast<int>(index);
            }
        }
        return;
    }

    if (!mTouchTracking) {
        return;
    }

    if (!input.data.touched) {
        if (!mTouchScrolling && mTouchTapLine >= 0 &&
            static_cast<size_t>(mTouchTapLine) < mLines.size()) {
            mCursorLine = static_cast<size_t>(mTouchTapLine);
            if (!mReadOnly) {
                if (mMode == MODE_VIEW) {
                    mMode = MODE_EDIT;
                } else {
                    BeginLineEdit();
                }
            }
        }
        mTouchTracking  = false;
        mTouchScrolling = false;
        mTouchTapLine   = -1;
        return;
    }

    if (!mTouchScrolling) {
        const int travel = ty - mTouchStartY;
        if (travel > -DRAG_DISTANCE && travel < DRAG_DISTANCE) {
            return;
        }
        mTouchScrolling = true;
        mTouchLastY     = mTouchStartY;
        mTouchAccum     = 0;
    }

    mTouchAccum += ty - mTouchLastY;
    mTouchLastY = ty;
    while (mTouchAccum <= -LINE_HEIGHT) {
        mTouchAccum += LINE_HEIGHT;
        ScrollCursorBy(1);
    }
    while (mTouchAccum >= LINE_HEIGHT) {
        mTouchAccum -= LINE_HEIGHT;
        ScrollCursorBy(-1);
    }
}

const char* TextEditorScreen::BottomBarLeftHint() const {
    if (mWaitingForKeyboard || mWaitingForSaveAsPath || mReadOnly) {
        return "";
    }
    return (mMode == MODE_VIEW) ? "Y: Edit Mode" : "A: Edit  X: Delete  Y: Insert";
}

const char* TextEditorScreen::BottomBarRightHint() const {
    if (mWaitingForKeyboard || mWaitingForSaveAsPath) {
        return "";
    }
    return (mMode == MODE_VIEW) ? "B: Close" : "B: View";
}

std::string TextEditorScreen::BottomBarCenterHint() const {
    if (mWaitingForKeyboard || mWaitingForSaveAsPath) {
        return "Keyboard active...";
    }
    if (mMode == MODE_VIEW) {
        return "Line " + std::to_string(mCursorLine + 1) + "/" + std::to_string(mLines.size());
    }
    return "L: Save  R: Cancel";
}

void TextEditorScreen::ApplyPointer(Input &input) {
    const int previousX = mPointerX;
    const int previousY = mPointerY;

    mPointerValid = input.data.pointerValid;
    mPointerX     = input.data.pointerX;
    mPointerY     = input.data.pointerY;
    mPointerLine  = -1;

    if (!input.data.touched) {
        mPointerHint  = -1;
        mPointerHintButton = 0;
    }

    if (!mPointerValid) {
        return;
    }

    if (input.data.touched || input.data.touchPressed) {
        return;
    }

    const int dx = mPointerX - previousX;
    const int dy = mPointerY - previousY;
    const bool aimed = (dx <= -2 || dx >= 2 || dy <= -2 || dy >= 2);

    if (mShowSaveModal) {
        if (!aimed) {
            return;
        }
        for (int i = 0; i < 3; i++) {
            if (SaveModalRowRect(i).Contains(mPointerX, mPointerY)) {
                mSaveModalSelection = i;
                return;
            }
        }
        return;
    }

    const std::string center = BottomBarCenterHint();
    const std::vector<Screen::HintBox> hints =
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

    const int visibleRows = (static_cast<int>(Gfx::SCREEN_HEIGHT) - 200) / LINE_HEIGHT;
    for (int row = 0; row < visibleRows; row++) {
        if (!LineRect(row).Contains(mPointerX, mPointerY)) {
            continue;
        }
        const size_t index = mScrollOffset + static_cast<size_t>(row);
        if (index < mLines.size()) {
            mPointerLine = static_cast<int>(index);
            if (aimed) {
                mCursorLine = index;
            }
        }
        return;
    }
}

TextEditorScreen::EditorRect TextEditorScreen::LineRect(int visibleRow) const {
    EditorRect rect;
    rect.x = 20;
    rect.y = LINE_TOP + visibleRow * LINE_HEIGHT;
    rect.w = static_cast<int>(Gfx::SCREEN_WIDTH) - 40;
    rect.h = LINE_HEIGHT;
    return rect;
}

TextEditorScreen::EditorRect TextEditorScreen::SaveModalRect() const {
    EditorRect rect;
    rect.x = (static_cast<int>(Gfx::SCREEN_WIDTH) - MODAL_WIDTH) / 2;
    rect.y = (static_cast<int>(Gfx::SCREEN_HEIGHT) - MODAL_HEIGHT) / 2;
    rect.w = MODAL_WIDTH;
    rect.h = MODAL_HEIGHT;
    return rect;
}

TextEditorScreen::EditorRect TextEditorScreen::SaveModalRowRect(int index) const {
    const EditorRect modal = SaveModalRect();

    EditorRect rect;
    rect.x = modal.x + 50;
    rect.y = modal.y + MODAL_OPTION_Y + index * MODAL_STEP - 5;
    rect.w = modal.w - 100;
    rect.h = MODAL_OPTION_H;
    return rect;
}

void TextEditorScreen::ScrollCursorBy(int lines) {
    if (mLines.empty() || lines == 0) {
        return;
    }

    int line = static_cast<int>(mCursorLine) + lines;
    if (line < 0) {
        line = 0;
    }
    if (line >= static_cast<int>(mLines.size())) {
        line = static_cast<int>(mLines.size()) - 1;
    }
    mCursorLine = static_cast<size_t>(line);
}

bool TextEditorScreen::SaveFileAs(const std::string& newPath) {
    std::string realPath = PathConverter::ToRealPath(newPath);
    std::ofstream file(realPath);
    if (!file.is_open()) {
        return false;
    }
    
    for (size_t i = 0; i < mLines.size(); i++) {
        file << mLines[i];
        if (i < mLines.size() - 1) {
            file << "\n";
        }
    }
    
    file.close();
    mFilePath = newPath;
    mModified = false;
    return true;
}

void TextEditorScreen::OnSaveAsKeyboardResult(bool confirmed, const std::string& text) {
    mWaitingForSaveAsPath = false;
    
    if (confirmed && !text.empty()) {
        if (SaveFileAs(text)) {
            mShouldClose = true;
        }
    }
}

void TextEditorScreen::HandleVerticalNav(Input& input) {
    uint32_t now = SDL_GetTicks();
    float dt = (mLastUpdateTick > 0) ? (now - mLastUpdateTick) / 1000.0f : 0.016f;
    mLastUpdateTick = now;

    bool holdingDown = (input.data.buttons_h & Input::BUTTON_DOWN) != 0;
    bool holdingUp   = (input.data.buttons_h & Input::BUTTON_UP)   != 0;
    bool holding     = holdingDown || holdingUp;

    int navDelta = 0;

    if (input.data.buttons_d & Input::BUTTON_DOWN) {
        navDelta = 1;
        mHoldTimer = 0.0f;
        mRepeatAccum = 0.0f;
    } else if (input.data.buttons_d & Input::BUTTON_UP) {
        navDelta = -1;
        mHoldTimer = 0.0f;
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
        mHoldTimer = 0.0f;
        mRepeatAccum = 0.0f;
    }

    if (navDelta != 0) {
        int steps = (navDelta > 0) ? navDelta : -navDelta;
        for (int s = 0; s < steps; s++) {
            if (navDelta > 0) {
                if (mCursorLine < mLines.size() - 1) {
                    mCursorLine++;
                }
            } else {
                if (mCursorLine > 0) {
                    mCursorLine--;
                }
            }
        }
    }
}

void TextEditorScreen::DrawSaveModal() {
    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT,
                        SDL_Color{0, 0, 0, 180});

    const EditorRect modal = SaveModalRect();

    Gfx::DrawPanel(modal.x, modal.y, modal.w, modal.h);

    Gfx::Print(modal.x + modal.w / 2, modal.y + 50, 36, Gfx::COLOR_TEXT,
               "Save changes?", Gfx::ALIGN_CENTER);

    const char* options[] = {
        "Save and close",
        "Save as and close",
        "Close without saving"
    };

    for (int i = 0; i < 3; i++) {
        const EditorRect option = SaveModalRowRect(i);
        const bool isSelected = (i == mSaveModalSelection);

        if (isSelected) {
            Gfx::DrawRectFilled(option.x, option.y, option.w, option.h,
                                Gfx::COLOR_HIGHLIGHTED);
            Gfx::DrawHighlightOutline(option.x, option.y, option.w, option.h, 0, 3,
                                      Gfx::COLOR_HIGHLIGHTED);
        }

        Gfx::Print(option.x + option.w / 2, option.y + option.h / 2 + 5, 32,
                   isSelected ? Gfx::COLOR_WHITE : Gfx::COLOR_TEXT,
                   options[i], Gfx::ALIGN_CENTER);
    }

    Gfx::Print(modal.x + modal.w / 2, modal.y + modal.h - 40, 28,
               Gfx::COLOR_ALT_TEXT, "A: Select  B: Cancel",
               Gfx::ALIGN_CENTER);
}

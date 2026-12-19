#pragma once

#include "../Screen.hpp"
#include <string>
#include <vector>

class TextEditorScreen : public Screen {
public:
    explicit TextEditorScreen(const std::string& filePath, bool readOnly = false);
    ~TextEditorScreen() override;
    
    void Draw() override;
    bool Update(Input &input) override;
    
    bool ShouldClose() const { return mShouldClose; }

private:
    enum Mode {
        MODE_VIEW,
        MODE_EDIT
    };

    struct EditorRect {
        int x;
        int y;
        int w;
        int h;

        bool Contains(int px, int py) const {
            return px >= x && px < x + w && py >= y && py < y + h;
        }
    };
    
    bool LoadFile();
    bool SaveFile();
    bool SaveFileAs(const std::string& newPath);
    void OnKeyboardResult(bool confirmed, const std::string& text);
    void OnSaveAsKeyboardResult(bool confirmed, const std::string& text);
    void BeginLineEdit();
    void DrawSaveModal();
    void HandleVerticalNav(Input& input);
    void ApplyTouch(Input& input);
    void ApplyPointer(Input& input);
    void ScrollCursorBy(int lines);
    EditorRect LineRect(int visibleRow) const;
    EditorRect SaveModalRect() const;
    EditorRect SaveModalRowRect(int index) const;
    const char* BottomBarLeftHint() const;
    const char* BottomBarRightHint() const;
    std::string BottomBarCenterHint() const;
    
    std::string mFilePath;
    std::vector<std::string> mLines;
    size_t mCursorLine;
    size_t mCursorCol;
    size_t mScrollOffset;
    bool mModified;
    bool mShouldClose;
    bool mReadOnly;
    Mode mMode;
    bool mWaitingForKeyboard;
    bool mShowSaveModal;
    int mSaveModalSelection;
    bool mWaitingForSaveAsPath;
    uint64_t mLastUpdateTick;
    float mHoldTimer;
    float mRepeatAccum;

    bool mTouchTracking;
    bool mTouchScrolling;
    int  mTouchStartY;
    int  mTouchLastY;
    int  mTouchAccum;
    int  mTouchTapLine;

    bool mPointerValid;
    int  mPointerX;
    int  mPointerY;
    int  mPointerLine;

    int      mPointerHint;
    uint32_t mPointerHintButton;
};

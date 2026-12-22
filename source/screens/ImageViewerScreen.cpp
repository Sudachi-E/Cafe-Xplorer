#include "ImageViewerScreen.hpp"
#include "../Gfx.hpp"
#include "../filemanager/PathConverter.hpp"
#include <SDL_image.h>
#include <whb/log.h>
#include <algorithm>

ImageViewerScreen::ImageViewerScreen(const std::string& imagePath,
                                     const std::vector<std::string>& siblingPaths)
    : mImagePath(imagePath), mTexture(nullptr), mImageWidth(0), mImageHeight(0),
      mZoom(1.0f), mOffsetX(0), mOffsetY(0), mShouldClose(false), mLoadError(false),
      mBarsHidden(false), mPathIndex(0) {

    mPaths = siblingPaths;
    auto it = std::find(mPaths.begin(), mPaths.end(), imagePath);
    if (it == mPaths.end()) {
        mPaths.clear();
        mPaths.push_back(imagePath);
    } else {
        mPathIndex = static_cast<size_t>(it - mPaths.begin());
    }

    int imgFlags = IMG_INIT_PNG | IMG_INIT_JPG;
    if (!(IMG_Init(imgFlags) & imgFlags)) {
        WHBLogPrintf("SDL_image init failed: %s", IMG_GetError());
        mLoadError = true;
        return;
    }

    LoadImage();
}

void ImageViewerScreen::LoadImage() {
    if (mTexture) {
        SDL_DestroyTexture(mTexture);
        mTexture = nullptr;
    }
    mImageWidth   = 0;
    mImageHeight  = 0;
    mZoom         = 1.0f;
    mOffsetX      = 0.f;
    mOffsetY      = 0.f;
    mFitScale     = 1.0f;
    mLoadError    = false;
    mAnnotateMode = false;
    mAnnotations.ClearStrokes();
    Screen::SetTouchCursorVisible(true);

    WHBLogPrintf("Loading image: %s", mImagePath.c_str());

    std::string realPath = PathConverter::ToRealPath(mImagePath);
    SDL_Surface* surface = IMG_Load(realPath.c_str());
    if (!surface) {
        WHBLogPrintf("Failed to load image: %s", IMG_GetError());
        mLoadError = true;
        return;
    }

    mImageWidth = surface->w;
    mImageHeight = surface->h;

    mTexture = SDL_CreateTextureFromSurface(Gfx::GetRenderer(), surface);
    SDL_FreeSurface(surface);

    if (!mTexture) {
        WHBLogPrintf("Failed to create texture: %s", SDL_GetError());
        mLoadError = true;
        return;
    }

    WHBLogPrintf("Image loaded successfully: %dx%d", mImageWidth, mImageHeight);

    int topBar = TOP_BAR_HEIGHT;
    int bottomBar = BOTTOM_BAR_HEIGHT;
    int viewportW = Gfx::SCREEN_WIDTH;
    int viewportH = Gfx::SCREEN_HEIGHT - topBar - bottomBar;
    float scaleX = (float)viewportW / mImageWidth;
    float scaleY = (float)viewportH / mImageHeight;
    mFitScale = (scaleX < scaleY) ? scaleX : scaleY;

    mAnnotations.SetDocumentSize(mImageWidth, mImageHeight);
    mAnnotations.SetSourceDisplayPath(mImagePath);
}

void ImageViewerScreen::StepImage(int direction) {
    if (mPaths.size() < 2) {
        return;
    }
    const size_t step = (direction < 0) ? mPaths.size() - 1 : 1;
    mPathIndex = (mPathIndex + step) % mPaths.size();
    mImagePath = mPaths[mPathIndex];
    LoadImage();
}

ImageViewerScreen::~ImageViewerScreen() {
    if (mTexture) {
        SDL_DestroyTexture(mTexture);
    }
    Screen::SetTouchCursorVisible(true);
    IMG_Quit();
}

static constexpr const char *IMG_HINT_LEFT           = "B: Back/Reset";
static constexpr const char *IMG_HINT_CENTER         = "Stick: Pan  Zoom: Right Stick";
static constexpr const char *IMG_HINT_CENTER_WIIMOTE = "DPad: Pan  Zoom: Right Stick";
static constexpr const char *IMG_HINT_RIGHT          = "X: Reset  Y: Annotate  +: Toggle UI";

static constexpr const char *IMG_ANNOTATE_HINT_LEFT   = "B: Done";
static constexpr const char *IMG_ANNOTATE_HINT_RIGHT  = "Y: Eraser  L/R: Size  +: Hide UI";
static constexpr const char *IMG_ANNOTATE_HINT_RIGHT_WIIMOTE = "A: Draw  Y: Eraser  L/R: Size  +: Hide UI";

static uint32_t HintButtonForLabel(const std::string &label) {
    if (label == "Back/Reset")                return Input::BUTTON_B;
    if (label == "Done")                      return Input::BUTTON_B;
    if (label == "Reset")                     return Input::BUTTON_X;
    if (label == "Toggle UI" || label == "Hide UI") return Input::BUTTON_PLUS;
    if (label == "Annotate" || label == "Eraser")   return Input::BUTTON_Y;
    if (label == "Size")                      return Input::BUTTON_R;
    return 0;
}

const char* ImageViewerScreen::HintLeft() const {
    return mAnnotateMode ? IMG_ANNOTATE_HINT_LEFT : IMG_HINT_LEFT;
}

const char* ImageViewerScreen::HintCenter() const {
    if (mAnnotateMode) return "";
    return Screen::GetActiveControllerType() == Input::CONTROLLER_TYPE_WIIMOTE
               ? IMG_HINT_CENTER_WIIMOTE : IMG_HINT_CENTER;
}

const char* ImageViewerScreen::HintRight() const {
    if (!mAnnotateMode) return IMG_HINT_RIGHT;
    return Screen::GetActiveControllerType() == Input::CONTROLLER_TYPE_WIIMOTE
               ? IMG_ANNOTATE_HINT_RIGHT_WIIMOTE : IMG_ANNOTATE_HINT_RIGHT;
}

void ImageViewerScreen::Draw() {
    Gfx::Clear(Gfx::COLOR_BLACK);

    if (!mBarsHidden) {
        size_t slash = mImagePath.find_last_of('/');
        std::string filename = (slash != std::string::npos) ? mImagePath.substr(slash + 1) : mImagePath;
        DrawTopBar(filename.c_str());
        DrawBottomBar(HintLeft(), HintCenter(), HintRight(), mPointerHint);
    }

    if (mLoadError) {
        Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2, 30,
                   Gfx::COLOR_FIXED_WHITE, "Failed to load image", Gfx::ALIGN_CENTER);
        if (!mAnnotateMode && mPaths.size() > 1) {
            DrawSideArrow(-1);
            DrawSideArrow(1);
        }
        if (mPointerValid) {
            Gfx::DrawPointerCursor(mPointerX, mPointerY);
        }
        return;
    }

    if (!mTexture) {
        if (!mAnnotateMode && mPaths.size() > 1) {
            DrawSideArrow(-1);
            DrawSideArrow(1);
        }
        if (mPointerValid) {
            Gfx::DrawPointerCursor(mPointerX, mPointerY);
        }
        return;
    }

    SDL_Rect dstRect;
    CalculateDisplayRect(dstRect);

    int topBar = mBarsHidden ? 0 : Screen::TOP_BAR_HEIGHT;
    int bottomBar = mBarsHidden ? 0 : Screen::BOTTOM_BAR_HEIGHT;
    SDL_Rect clip = {0, topBar, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT - topBar - bottomBar};
    SDL_RenderSetClipRect(Gfx::GetRenderer(), &clip);

    SDL_RenderCopy(Gfx::GetRenderer(), mTexture, nullptr, &dstRect);
    mAnnotations.DrawOverlay(dstRect);

    SDL_RenderSetClipRect(Gfx::GetRenderer(), nullptr);

    if (!mAnnotateMode && mPaths.size() > 1) {
        DrawSideArrow(-1);
        DrawSideArrow(1);
    }

    if (mAnnotateMode && !mBarsHidden) {
        mAnnotations.DrawToolbar();
    }

    if (mAnnotateMode) {
        if (mPointerValid) {
            mAnnotations.DrawPointerRing(mPointerX, mPointerY, dstRect);
        }
    } else if (mPointerValid) {
        Gfx::DrawPointerCursor(mPointerX, mPointerY);
    }
}

bool ImageViewerScreen::Update(Input &input) {
    ApplyTouch(input);
    ApplyPointer(input);
    ApplyPointerAnnotation(input);
    ApplyHintPress(input, mPointerHintButton);

    if (input.data.buttons_d & Input::BUTTON_PLUS) {
        mBarsHidden = !mBarsHidden;
    }

    if (input.data.buttons_d & (Input::BUTTON_Y | Input::BUTTON_MINUS)) {
        if (mAnnotateMode) {
            mAnnotations.SetEraser(!mAnnotations.IsEraser());
        } else if (mTexture && !mLoadError) {
            mAnnotateMode = true;
            Screen::SetTouchCursorVisible(false);
        }
    }

    if (input.data.buttons_d & Input::BUTTON_B) {
        if (mAnnotateMode) {
            mAnnotations.EndStroke();
            mAnnotateMode = false;
            Screen::SetTouchCursorVisible(true);
        } else if (mZoom > ZOOM_MIN + 0.01f) {
            mZoom = ZOOM_MIN;
            mOffsetX = 0.f;
            mOffsetY = 0.f;
        } else {
            mShouldClose = true;
            return false;
        }
    }

    // Button zoom (brush size while annotating)
    if (mAnnotateMode) {
        if (input.data.buttons_d & Input::BUTTON_L) {
            mAnnotations.CycleBrushSize(-1);
        }
        if (input.data.buttons_d & Input::BUTTON_R) {
            mAnnotations.CycleBrushSize(1);
        }
    } else {
        if (input.data.buttons_d & Input::BUTTON_R) {
            mZoom += ZOOM_STEP;
            if (mZoom > ZOOM_MAX) mZoom = ZOOM_MAX;
        }

        if (input.data.buttons_d & Input::BUTTON_L) {
            mZoom -= ZOOM_STEP;
            if (mZoom < ZOOM_MIN) mZoom = ZOOM_MIN;
        }
    }

    // Right stick zoom (vertical axis)
    const float deadzone = 0.2f;
    if (std::abs(input.data.rightStickY) > deadzone) {
        mZoom += input.data.rightStickY * ZOOM_STEP;
        if (mZoom > ZOOM_MAX) mZoom = ZOOM_MAX;
        if (mZoom < ZOOM_MIN) mZoom = ZOOM_MIN;
    }

    // Left stick panning (only when zoomed in)
    if (mZoom > ZOOM_MIN + 0.01f) {
        if (std::abs(input.data.leftStickX) > deadzone || std::abs(input.data.leftStickY) > deadzone) {
            mOffsetX -= input.data.leftStickX * PAN_SPEED * mZoom;
            mOffsetY += input.data.leftStickY * PAN_SPEED * mZoom;
        }

        int dpadPan = 20;
        if (input.data.buttons_h & Input::BUTTON_LEFT) {
            mOffsetX += dpadPan;
        }
        if (input.data.buttons_h & Input::BUTTON_RIGHT) {
            mOffsetX -= dpadPan;
        }
        if (input.data.buttons_h & Input::BUTTON_UP) {
            mOffsetY += dpadPan;
        }
        if (input.data.buttons_h & Input::BUTTON_DOWN) {
            mOffsetY -= dpadPan;
        }
    }

    // Clamp pan to image bounds
    int topBar = mBarsHidden ? 0 : Screen::TOP_BAR_HEIGHT;
    int bottomBar = mBarsHidden ? 0 : Screen::BOTTOM_BAR_HEIGHT;
    int viewportH = Gfx::SCREEN_HEIGHT - topBar - bottomBar;
    int drawW = (int)(mImageWidth * mFitScale * mZoom);
    int drawH = (int)(mImageHeight * mFitScale * mZoom);
    float maxPanX = (drawW > (int)Gfx::SCREEN_WIDTH) ? (drawW - Gfx::SCREEN_WIDTH) * 0.5f : 0.f;
    float maxPanY = (drawH > viewportH) ? (drawH - viewportH) * 0.5f : 0.f;
    if (mOffsetX >  maxPanX) mOffsetX =  maxPanX;
    if (mOffsetX < -maxPanX) mOffsetX = -maxPanX;
    if (mOffsetY >  maxPanY) mOffsetY =  maxPanY;
    if (mOffsetY < -maxPanY) mOffsetY = -maxPanY;

    // Reset view
    if (input.data.buttons_d & Input::BUTTON_X) {
        mZoom = ZOOM_MIN;
        mOffsetX = 0.f;
        mOffsetY = 0.f;
    }

    return true;
}

void ImageViewerScreen::ApplyPointer(Input &input) {
    mPointerValid = input.data.pointerValid;
    mPointerX     = input.data.pointerX;
    mPointerY     = input.data.pointerY;

    if (!input.data.touched) {
        mPointerHint       = -1;
        mPointerHintButton = 0;
    }

    if (!mPointerValid || mBarsHidden) {
        return;
    }
    if (input.data.touched || input.data.touchPressed) {
        return;
    }

    const std::vector<HintBox> hints = BottomBarHints(HintLeft(), HintCenter(), HintRight());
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
}

void ImageViewerScreen::ApplyPointerAnnotation(Input &input) {
    if (!mAnnotateMode || !mTexture || mLoadError) {
        return;
    }

    if (input.data.touched) {
        return;
    }

    const bool pressed = (input.data.buttons_d & Input::BUTTON_A) != 0;
    const bool held    = (input.data.buttons_h & Input::BUTTON_A) != 0;

    if (!input.data.pointerValid) {
        if (mAnnotations.IsToolbarDragging() && !held) {
            mAnnotations.EndToolbarDrag();
        }
        if (mAnnotations.IsDrawing() && !held) {
            mAnnotations.EndStroke();
        }
        return;
    }

    SDL_Rect docRect;
    CalculateDisplayRect(docRect);

    if (mAnnotations.IsToolbarDragging()) {
        if (held) {
            mAnnotations.DragToolbar(input.data.pointerX, input.data.pointerY);
        } else {
            mAnnotations.EndToolbarDrag();
        }
        return;
    }

    if (pressed) {
        if (!mBarsHidden &&
            mAnnotations.HandleToolbarTap(input.data.pointerX, input.data.pointerY)) {
            return;
        }
        if (mAnnotations.IsFill()) {
            mAnnotations.FillAt(input.data.pointerX, input.data.pointerY, docRect);
        } else {
            mAnnotations.BeginStroke(input.data.pointerX, input.data.pointerY, docRect);
        }
        return;
    }

    if (mAnnotations.IsDrawing()) {
        if (held) {
            mAnnotations.ExtendStroke(input.data.pointerX, input.data.pointerY, docRect);
        } else {
            mAnnotations.EndStroke();
        }
    }
}

void ImageViewerScreen::ApplyTouch(Input &input) {
    if (mAnnotateMode && mTexture && !mLoadError) {
        SDL_Rect docRect;
        CalculateDisplayRect(docRect);

        if (!input.data.touched && !input.data.pointerValid) {
            mAnnotations.EndToolbarDrag();
            if (mAnnotations.IsDrawing()) {
                mAnnotations.EndStroke();
            }
            return;
        }
        if (!input.data.touched) {
            return;
        }

        if (mAnnotations.IsToolbarDragging()) {
            mAnnotations.DragToolbar(input.data.touchX, input.data.touchY);
            return;
        }

        if (input.data.touchPressed && !mBarsHidden &&
            ApplyHintTap(input, HintButtonForLabel, HintLeft(), HintCenter(), HintRight(),
                         mPointerHint, mPointerHintButton)) {
            return;
        }

        if (input.data.touchPressed && !mBarsHidden &&
            mAnnotations.HandleToolbarTap(input.data.touchX, input.data.touchY)) {
            return;
        }

        if (mAnnotations.IsDrawing()) {
            mAnnotations.ExtendStroke(input.data.touchX, input.data.touchY, docRect);
            return;
        }

        if (input.data.touchPressed) {
            if (mAnnotations.IsFill()) {
                mAnnotations.FillAt(input.data.touchX, input.data.touchY, docRect);
            } else {
                mAnnotations.BeginStroke(input.data.touchX, input.data.touchY, docRect);
            }
        }
        return;
    }

    if (input.data.touchPressed && mPaths.size() > 1) {
        const int arrow = SideArrowAt(input.data.touchX, input.data.touchY);
        if (arrow != 0) {
            StepImage(arrow);
            return;
        }
    }

    if (!input.data.touchPressed || mLoadError || !mTexture) {
        return;
    }

    if (!mBarsHidden && ApplyHintTap(input, HintButtonForLabel, HintLeft(), HintCenter(),
                                     HintRight(), mPointerHint, mPointerHintButton)) {
        return;
    }

    input.data.buttons_d |= Input::BUTTON_PLUS;
}

void ImageViewerScreen::CalculateDisplayRect(SDL_Rect& rect) {
    float scale = mFitScale * mZoom;
    int drawW = (int)(mImageWidth * scale);
    int drawH = (int)(mImageHeight * scale);

    int topBar = mBarsHidden ? 0 : Screen::TOP_BAR_HEIGHT;
    int bottomBar = mBarsHidden ? 0 : Screen::BOTTOM_BAR_HEIGHT;
    int viewportH = Gfx::SCREEN_HEIGHT - topBar - bottomBar;
    rect.x = ((int)Gfx::SCREEN_WIDTH - drawW) / 2 + (int)mOffsetX;
    rect.y = topBar + (viewportH - drawH) / 2 + (int)mOffsetY;
    rect.w = drawW;
    rect.h = drawH;
}

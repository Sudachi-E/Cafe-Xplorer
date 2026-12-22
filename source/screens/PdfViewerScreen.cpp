#include "PdfViewerScreen.hpp"
#include "Gfx.hpp"
#include "../filemanager/PathConverter.hpp"
#include <whb/log.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>

extern "C" {
#include <mupdf/pdf.h>
}

static constexpr int VIEWPORT_W = Gfx::SCREEN_WIDTH;

int PdfViewerScreen::RenderThreadEntry(int /*argc*/, const char** argv)
{
    PdfViewerScreen* self = reinterpret_cast<PdfViewerScreen*>(argv);
    self->RenderWorker();
    return 0;
}

PdfViewerScreen::PdfViewerScreen(const std::string& pdfPath)
    : mPdfPath(pdfPath),
      mCtx(nullptr), mDoc(nullptr),
      mPageCount(0), mCurrentPage(0),
      mTexture(nullptr), mTexWidth(0), mTexHeight(0), mTexPage(-1),
      mPendingPage(0), mPendingW(0), mPendingH(0), mPendingStride(0), mResultReady(false),
      mRequestPage(0), mRequestZoom(1.0f), mRequestRotation(0),
      mRenderThreadRunning(false), mStopThread(false),
      mThreadStack(nullptr),
      mZoom(1.0f), mOffsetX(0.f), mOffsetY(0.f), mRotation(0),
      mLastRequestedZoom(-1.0f), mLastRequestedPage(-1), mLastRequestedRotation(0),
      mZoomSettleFrames(0), mRendering(false),
      mShouldClose(false), mLoadError(false), mBarsHidden(false)
{
    OSInitMutex(&mResultMutex);
    OSInitMutex(&mRequestMutex);
    OSInitSemaphore(&mRequestSem, 0);

    mAnnotations.SetSaveHandler([this](std::string& saved) {
        return SaveAnnotatedCopy(saved);
    });

    std::string realPath = PathConverter::ToRealPath(pdfPath);
    WHBLogPrintf("PdfViewerScreen: Opening %s", realPath.c_str());

    mCtx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    if (!mCtx) {
        mLoadError    = true;
        mErrorMessage = "Failed to create MuPDF context";
        return;
    }

    fz_register_document_handlers(mCtx);

    fz_try(mCtx) {
        mDoc = fz_open_document(mCtx, realPath.c_str());
    }
    fz_catch(mCtx) {
        mLoadError    = true;
        mErrorMessage = std::string("Failed to open: ") + fz_caught_message(mCtx);
        WHBLogPrintf("PdfViewerScreen: open failed: %s", fz_caught_message(mCtx));
        return;
    }

    fz_try(mCtx) {
        mIsPdf = pdf_specifics(mCtx, mDoc) != nullptr;
    }
    fz_catch(mCtx) {
        mIsPdf = false;
    }

    if (!mIsPdf) {
        // Reflow ePUB/HTML documents into readable pages before pagination.
        fz_try(mCtx) {
            fz_layout_document(mCtx, mDoc, 480, 700, 12);
        }
        fz_catch(mCtx) {
            WHBLogPrintf("PdfViewerScreen: layout failed: %s", fz_caught_message(mCtx));
        }
    }

    fz_try(mCtx) {
        mPageCount = fz_count_pages(mCtx, mDoc);
    }
    fz_catch(mCtx) {
        mPageCount = 0;
    }

    WHBLogPrintf("PdfViewerScreen: %d pages", mPageCount);
    if (mPageCount <= 0) {
        mLoadError    = true;
        mErrorMessage = "Document has no pages";
        return;
    }

    // Start the render thread
    mThreadStack = static_cast<uint8_t*>(std::malloc(THREAD_STACK_SIZE));
    if (!mThreadStack) {
        mLoadError    = true;
        mErrorMessage = "Out of memory for render thread";
        return;
    }

    OSCreateThread(&mThread,
                   RenderThreadEntry,
                   0, reinterpret_cast<char*>(this),
                   mThreadStack + THREAD_STACK_SIZE,
                   THREAD_STACK_SIZE,
                   16,
                   OS_THREAD_ATTRIB_AFFINITY_ANY);
    OSResumeThread(&mThread);
    mRenderThreadRunning = true;

    RequestRender(0, 1.0f, 0);
}

PdfViewerScreen::~PdfViewerScreen()
{
    Screen::SetTouchCursorVisible(true);

    // Tells the render thread to stop and wake it
    if (mRenderThreadRunning) {
        OSLockMutex(&mRequestMutex);
        mStopThread = true;
        OSUnlockMutex(&mRequestMutex);
        OSSignalSemaphore(&mRequestSem);
        OSJoinThread(&mThread, nullptr);
        mRenderThreadRunning = false;
    }

    if (mThreadStack) {
        std::free(mThreadStack);
        mThreadStack = nullptr;
    }

    if (mTexture) {
        SDL_DestroyTexture(mTexture);
        mTexture = nullptr;
    }

    if (mDoc && mCtx) {
        fz_drop_document(mCtx, mDoc);
        mDoc = nullptr;
    }
    if (mCtx) {
        fz_drop_context(mCtx);
        mCtx = nullptr;
    }
}

void PdfViewerScreen::RequestRender(int page, float zoom, int rotation)
{
    OSLockMutex(&mRequestMutex);
    mRequestPage     = page;
    mRequestZoom     = zoom;
    mRequestRotation = rotation;
    OSUnlockMutex(&mRequestMutex);

    while (OSTryWaitSemaphore(&mRequestSem) > 0) { /* drain */ }
    OSSignalSemaphore(&mRequestSem);

    mRendering = true;
}

void PdfViewerScreen::RenderWorker()
{
    while (true) {
        OSWaitSemaphore(&mRequestSem);

        OSLockMutex(&mRequestMutex);
        bool stop  = mStopThread;
        int  page  = mRequestPage;
        float zoom = mRequestZoom;
        int   rot  = mRequestRotation;
        OSUnlockMutex(&mRequestMutex);

        if (stop) break;

        if (!mCtx || !mDoc || page < 0 || page >= mPageCount) continue;

        fz_page*   fzpage  = nullptr;
        fz_pixmap* pixmap  = nullptr;

        fz_try(mCtx) {
            fzpage = fz_load_page(mCtx, mDoc, page);

            fz_rect bounds = fz_bound_page(mCtx, fzpage);
            float pageW = bounds.x1 - bounds.x0;
            float pageH = bounds.y1 - bounds.y0;

            float scaleX   = (float)Gfx::SCREEN_WIDTH / pageW;
            float scaleY   = (float)Gfx::SCREEN_HEIGHT / pageH;
            float fitScale = std::min(scaleX, scaleY) * zoom;

            fz_matrix matrix = fz_scale(fitScale, fitScale);
            matrix = fz_pre_rotate(matrix, (float)rot);

            fz_colorspace* cs = fz_device_rgb(mCtx);
            pixmap = fz_new_pixmap_from_page(mCtx, fzpage, matrix, cs, 0);

            int w      = fz_pixmap_width(mCtx, pixmap);
            int h      = fz_pixmap_height(mCtx, pixmap);
            int stride = fz_pixmap_stride(mCtx, pixmap);
            unsigned char* samples = fz_pixmap_samples(mCtx, pixmap);

            WHBLogPrintf("PdfViewerScreen: rendered page %d at %.2fx -> %dx%d",
                         page + 1, zoom, w, h);

            std::vector<uint8_t> pixels(samples, samples + (size_t)stride * h);

            // Hand the result to the main thread
            OSLockMutex(&mResultMutex);
            mPendingPixels = std::move(pixels);
            mPendingPage   = page;
            mPendingW      = w;
            mPendingH      = h;
            mPendingStride = stride;
            mResultReady   = true;
            OSUnlockMutex(&mResultMutex);
        }
        fz_always(mCtx) {
            if (pixmap) fz_drop_pixmap(mCtx, pixmap);
            if (fzpage) fz_drop_page(mCtx, fzpage);
        }
        fz_catch(mCtx) {
            WHBLogPrintf("PdfViewerScreen: render error: %s", fz_caught_message(mCtx));
        }
    }
}

void PdfViewerScreen::UploadPendingTexture()
{
    OSLockMutex(&mResultMutex);
    if (!mResultReady) {
        OSUnlockMutex(&mResultMutex);
        return;
    }

    std::vector<uint8_t> pixels = std::move(mPendingPixels);
    int page   = mPendingPage;
    int w      = mPendingW;
    int h      = mPendingH;
    int stride = mPendingStride;
    mResultReady = false;
    OSUnlockMutex(&mResultMutex);

    if (mTexture) {
        SDL_DestroyTexture(mTexture);
        mTexture = nullptr;
    }

    SDL_Surface* surface = SDL_CreateRGBSurfaceFrom(
        pixels.data(), w, h,
        24, stride,
        0x00FF0000, 0x0000FF00, 0x000000FF, 0);

    if (surface) {
        mTexture   = SDL_CreateTextureFromSurface(Gfx::GetRenderer(), surface);
        mTexWidth  = w;
        mTexHeight = h;
        mTexPage   = page;
        SDL_FreeSurface(surface);

        if (page == mCurrentPage) {
            mAnnotations.SetPageSize(w, h);
        }
    } else {
        WHBLogPrintf("PdfViewerScreen: SDL_CreateRGBSurfaceFrom failed: %s", SDL_GetError());
    }

    mRendering = false;
}

static constexpr const char *PDF_HINT_LEFT   = "B: Back/Reset";
static constexpr const char *PDF_HINT_CENTER = "DPad U/D: Zoom  DPad L/R: Page";
static constexpr const char *PDF_HINT_RIGHT  = "Stick: Pan  ZL/ZR: Rotate  Y: Annotate  X: Reset  +: Toggle UI";

static constexpr const char *PDF_ANNOTATE_HINT_LEFT  = "B: Done";
static constexpr const char *PDF_ANNOTATE_HINT_RIGHT = "Y: Eraser  L/R: Size  +: Hide UI";
static constexpr const char *PDF_ANNOTATE_HINT_RIGHT_WIIMOTE = "A: Draw  Y: Eraser  L/R: Size  +: Hide UI";

static uint32_t HintButtonForLabel(const std::string &label) {
    if (label == "Back/Reset" || label == "Done") return Input::BUTTON_B;
    if (label == "Reset")                     return Input::BUTTON_X;
    if (label == "Toggle UI" || label == "Hide UI") return Input::BUTTON_PLUS;
    if (label == "Annotate" || label == "Eraser")   return Input::BUTTON_Y;
    if (label == "Size")                      return Input::BUTTON_R;
    return 0;
}

const char* PdfViewerScreen::HintLeft() const {
    return mAnnotateMode ? PDF_ANNOTATE_HINT_LEFT : PDF_HINT_LEFT;
}

const char* PdfViewerScreen::HintCenter() const {
    return mAnnotateMode ? "" : PDF_HINT_CENTER;
}

const char* PdfViewerScreen::HintRight() const {
    if (!mAnnotateMode) return PDF_HINT_RIGHT;
    return Screen::GetActiveControllerType() == Input::CONTROLLER_TYPE_WIIMOTE
               ? PDF_ANNOTATE_HINT_RIGHT_WIIMOTE : PDF_ANNOTATE_HINT_RIGHT;
}

void PdfViewerScreen::Draw()
{
    // Upload any finished render before drawing
    UploadPendingTexture();

    Gfx::Clear(Gfx::COLOR_BLACK);

    // Title bar
    char title[256];
    size_t slash = mPdfPath.find_last_of('/');
    std::string filename = (slash != std::string::npos)
                           ? mPdfPath.substr(slash + 1) : mPdfPath;
    snprintf(title, sizeof(title), "%s", filename.c_str());

    auto drawBars = [this, title]() {
        if (mBarsHidden) return;
        DrawTopBar(title);
        DrawBottomBar(HintLeft(), HintCenter(), HintRight(), mPointerHint);
    };

    if (mLoadError) {
        drawBars();
        Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2 - 40, 30,
                   Gfx::COLOR_FIXED_WHITE, "Failed to load PDF", Gfx::ALIGN_CENTER);
        if (!mErrorMessage.empty())
            Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2 + 20, 24,
                       Gfx::COLOR_ALT_TEXT, mErrorMessage.c_str(), Gfx::ALIGN_CENTER);
        if (mPointerValid) {
            Gfx::DrawPointerCursor(mPointerX, mPointerY);
        }
        return;
    }

    if (!mTexture) {
        drawBars();
        Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2, 28,
                   Gfx::COLOR_ALT_TEXT, "Rendering...", Gfx::ALIGN_CENTER);
        if (!mAnnotateMode && mPageCount > 1) {
            DrawSideArrow(-1);
            DrawSideArrow(1);
        }
        if (mPointerValid) {
            Gfx::DrawPointerCursor(mPointerX, mPointerY);
        }
        return;
    }

    SDL_Rect dst;
    CalculateDisplayRect(dst);

    SDL_RenderCopy(Gfx::GetRenderer(), mTexture, nullptr, &dst);

    if (mTexPage == mCurrentPage) {
        mAnnotations.DrawOverlay(dst);
    }

    drawBars();

    if (mAnnotateMode && !mBarsHidden && mTexPage == mCurrentPage) {
        mAnnotations.DrawToolbar();
    }

    // Top-right bar page indicator/zoom
    char info[64];
    if (mPageCount > 0) {
        if (mRendering)
            snprintf(info, sizeof(info), "%d / %d  |  %.0f%% ...",
                     mCurrentPage + 1, mPageCount, mZoom * 100.0f);
        else
            snprintf(info, sizeof(info), "%d / %d  |  %.0f%%",
                     mCurrentPage + 1, mPageCount, mZoom * 100.0f);
    } else {
        snprintf(info, sizeof(info), "%.0f%%", mZoom * 100.0f);
    }
    Gfx::Print(sTopBarClockLeft - 30, 40, 26,
               Gfx::COLOR_TEXT, info, Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);

    if (!mAnnotateMode && mPageCount > 1) {
        DrawSideArrow(-1);
        DrawSideArrow(1);
    }

    if (mAnnotateMode) {
        if (mPointerValid) {
            mAnnotations.DrawPointerRing(mPointerX, mPointerY, dst);
        }
    } else if (mPointerValid) {
        Gfx::DrawPointerCursor(mPointerX, mPointerY);
    }
}

void PdfViewerScreen::ApplyPointer(Input& input) {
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

bool PdfViewerScreen::Update(Input& input)
{
    ApplyAnnotationTouch(input);

    if (!mBarsHidden) {
        ApplyHintTap(input, HintButtonForLabel, HintLeft(), HintCenter(),
                     HintRight(), mPointerHint, mPointerHintButton);
    }
    ApplyPointer(input);
    ApplyPointerAnnotation(input);
    ApplyHintPress(input, mPointerHintButton);

    auto pageTurnTap = [&](int tx, int ty) -> bool {
        if (mAnnotateMode || !mTexture || mLoadError) {
            return false;
        }
        const int screenW = static_cast<int>(Gfx::SCREEN_WIDTH);
        const int screenH = static_cast<int>(Gfx::SCREEN_HEIGHT);
        const bool onBars = !mBarsHidden &&
                            (ty < Screen::TOP_BAR_HEIGHT ||
                             ty >= screenH - Screen::BOTTOM_BAR_HEIGHT);
        if (onBars) {
            return false;
        }
        if (tx < screenW / 3) {
            if (mCurrentPage > 0) {
                mCurrentPage--;
                mOffsetX = 0.f;
                mOffsetY = 0.f;
            }
            return true;
        }
        if (tx >= (screenW * 2) / 3) {
            if (mCurrentPage < mPageCount - 1) {
                mCurrentPage++;
                mOffsetX = 0.f;
                mOffsetY = 0.f;
            }
            return true;
        }
        return false;
    };

    const int pageBeforeTap = mCurrentPage;
    bool pageTapConsumed = false;
    if (input.data.touchPressed) {
        pageTapConsumed = pageTurnTap(input.data.touchX, input.data.touchY);
    }
    if (!pageTapConsumed && mPointerValid &&
        (input.data.buttons_d & Input::BUTTON_A) != 0) {
        pageTapConsumed = pageTurnTap(mPointerX, mPointerY);
    }

    bool pageChanged = pageTapConsumed && mCurrentPage != pageBeforeTap;
    bool zoomChanged = false;

    if (input.data.buttons_d & Input::BUTTON_PLUS) {
        mBarsHidden = !mBarsHidden;
    }

    if (input.data.buttons_d & Input::BUTTON_B) {
        if (mAnnotateMode) {
            mAnnotations.EndStroke();
            mAnnotateMode = false;
            Screen::SetTouchCursorVisible(true);
            return true;
        }
        if (mZoom > ZOOM_MIN + 0.01f) {
            mZoom = ZOOM_MIN;
            mOffsetX = 0.f;
            mOffsetY = 0.f;
            zoomChanged = true;
        } else {
            mShouldClose = true;
            return false;
        }
    }

    if (input.data.buttons_d & (Input::BUTTON_Y | Input::BUTTON_MINUS)) {
        if (mAnnotateMode) {
            mAnnotations.SetEraser(!mAnnotations.IsEraser());
        } else if (mTexture && !mLoadError) {

            if (mRotation != 0) {
                mRotation = 0;
                mOffsetX = 0.f;
                mOffsetY = 0.f;
                mLastRequestedRotation = 0;
                RequestRender(mCurrentPage, mZoom, mRotation);
            }
            mAnnotations.SetPage(mCurrentPage);
            if (mTexPage == mCurrentPage) {
                mAnnotations.SetPageSize(mTexWidth, mTexHeight);
            }
            mAnnotateMode = true;
            Screen::SetTouchCursorVisible(false);
        }
    }

    const float deadzone = 0.2f;

    if (mAnnotateMode) {
        if (input.data.buttons_d & Input::BUTTON_L) {
            mAnnotations.CycleBrushSize(-1);
        }
        if (input.data.buttons_d & Input::BUTTON_R) {
            mAnnotations.CycleBrushSize(1);
        }
    } else {
        if (input.data.buttons_d & (Input::BUTTON_R | Input::BUTTON_RIGHT)) {
            if (mCurrentPage < mPageCount - 1) {
                mCurrentPage++;
                mOffsetX = 0.f;
                mOffsetY = 0.f;
                pageChanged = true;
            }
        }
        if (input.data.buttons_d & (Input::BUTTON_L | Input::BUTTON_LEFT)) {
            if (mCurrentPage > 0) {
                mCurrentPage--;
                mOffsetX = 0.f;
                mOffsetY = 0.f;
                pageChanged = true;
            }
        }
    }

    float zoomStep = 0.f;

    if ((input.data.buttons_d & Input::BUTTON_A) && !pageTapConsumed && !mAnnotateMode) {
        zoomStep = ZOOM_STEP;
    }
    if (input.data.buttons_d & Input::BUTTON_UP)   zoomStep =  ZOOM_DPAD_STEP;
    if (input.data.buttons_d & Input::BUTTON_DOWN) zoomStep = -ZOOM_DPAD_STEP;
    if (zoomStep != 0.f) {
        mZoom = std::max(ZOOM_MIN, std::min(ZOOM_MAX, mZoom + zoomStep));
        zoomChanged = true;
    }

    // Right stick zoom
    if (std::abs(input.data.rightStickY) > deadzone) {
        mZoom += input.data.rightStickY * ZOOM_STEP;
        mZoom  = std::max(ZOOM_MIN, std::min(ZOOM_MAX, mZoom));
        zoomChanged = true;
    }

    // Reset
    if (input.data.buttons_d & Input::BUTTON_X) {
        mZoom = ZOOM_MIN;
        mOffsetX = 0.f;
        mOffsetY = 0.f;
        zoomChanged = true;
    }

    // Pan (only when zoomed in)
    if (mZoom > ZOOM_MIN + 0.01f) {
        if (std::abs(input.data.leftStickX) > deadzone ||
            std::abs(input.data.leftStickY) > deadzone) {
            mOffsetX -= input.data.leftStickX * PAN_SPEED * mZoom;
            mOffsetY += input.data.leftStickY * PAN_SPEED * mZoom;
        }
    } else {
        mOffsetX = 0.f;
        mOffsetY = 0.f;
    }

    bool rotChanged = false;
    if (!mAnnotateMode && !mAnnotations.HasAnyStrokes()) {
        if (input.data.buttons_d & Input::BUTTON_ZR) {
            mRotation = (mRotation + 90) % 360;
            mOffsetX = 0.f;
            mOffsetY = 0.f;
            rotChanged = true;
        }
        if (input.data.buttons_d & Input::BUTTON_ZL) {
            mRotation = (mRotation + 270) % 360;
            mOffsetX = 0.f;
            mOffsetY = 0.f;
            rotChanged = true;
        }
    }

    if (pageChanged) {
        mAnnotations.EndStroke();
        mAnnotations.SetPage(mCurrentPage);
        mZoomSettleFrames = 0;
        mLastRequestedPage = mCurrentPage;
        mLastRequestedZoom = mZoom;
        mLastRequestedRotation = mRotation;
        RequestRender(mCurrentPage, mZoom, mRotation);
    } else if (rotChanged) {
        mZoomSettleFrames = 0;
        mLastRequestedPage = mCurrentPage;
        mLastRequestedZoom = mZoom;
        mLastRequestedRotation = mRotation;
        RequestRender(mCurrentPage, mZoom, mRotation);
    } else if (zoomChanged) {
        const bool discreteZoom = zoomStep != 0.f ||
                                  (input.data.buttons_d & Input::BUTTON_X) != 0;

        if (discreteZoom) {
            mZoomSettleFrames = 0;
            mLastRequestedZoom = mZoom;
            mLastRequestedPage = mCurrentPage;
            mLastRequestedRotation = mRotation;
            RequestRender(mCurrentPage, mZoom, mRotation);
        } else {
            mZoomSettleFrames = 0;
        }
    } else if (mZoomSettleFrames >= 0 &&
               mZoomSettleFrames < ZOOM_SETTLE_FRAMES) {
        mZoomSettleFrames++;
        if (mZoomSettleFrames >= ZOOM_SETTLE_FRAMES) {
            if (mZoom != mLastRequestedZoom ||
                mCurrentPage != mLastRequestedPage ||
                mRotation != mLastRequestedRotation) {
                mLastRequestedZoom     = mZoom;
                mLastRequestedPage     = mCurrentPage;
                mLastRequestedRotation = mRotation;
                RequestRender(mCurrentPage, mZoom, mRotation);
            }
        }
    }

    return true;
}

void PdfViewerScreen::CalculateDisplayRect(SDL_Rect& rect)
{
    rect.w = mTexWidth;
    rect.h = mTexHeight;

    int viewportH = Gfx::SCREEN_HEIGHT;
    int centreX = (VIEWPORT_W - mTexWidth)  / 2;
    int centreY = (viewportH - mTexHeight) / 2;

    float maxOffsetX = (mTexWidth  > VIEWPORT_W) ? (mTexWidth  - VIEWPORT_W) * 0.5f : 0.f;
    float maxOffsetY = (mTexHeight > viewportH) ? (mTexHeight - viewportH) * 0.5f : 0.f;
    if (mOffsetX >  maxOffsetX) mOffsetX =  maxOffsetX;
    if (mOffsetX < -maxOffsetX) mOffsetX = -maxOffsetX;
    if (mOffsetY >  maxOffsetY) mOffsetY =  maxOffsetY;
    if (mOffsetY < -maxOffsetY) mOffsetY = -maxOffsetY;

    rect.x = centreX + (int)mOffsetX;
    rect.y = centreY + (int)mOffsetY;
}

void PdfViewerScreen::ApplyPointerAnnotation(Input& input)
{
    if (!mAnnotateMode || !mTexture || mTexPage != mCurrentPage) return;

    if (input.data.touched) return;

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

void PdfViewerScreen::ApplyAnnotationTouch(Input& input)
{
    if (!mAnnotateMode || !mTexture || mTexPage != mCurrentPage) return;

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
}

namespace {

bool DisplayPathExists(const std::string& displayPath) {
    const std::string realPath = PathConverter::ToRealPath(displayPath);

    FILE* file = std::fopen(realPath.c_str(), "rb");
    if (file) {
        std::fclose(file);
        return true;
    }

    DIR* dir = opendir(realPath.c_str());
    if (dir) {
        closedir(dir);
        return true;
    }
    return false;
}

}

namespace {

void SplitDisplayPath(const std::string& path, std::string& dir, std::string& name) {
    const size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) {
        dir  = "/";
        name = path;
    } else {
        dir  = path.substr(0, slash + 1);
        name = path.substr(slash + 1);
    }
}

std::string StripExtension(const std::string& name) {
    const size_t dot = name.find_last_of('.');
    return (dot != std::string::npos && dot > 0) ? name.substr(0, dot) : name;
}

bool SameColor(const SDL_Color& a, const SDL_Color& b) {
    return a.r == b.r && a.g == b.g && a.b == b.b;
}

float PointSegmentDistance(float px, float py, const fz_point& a, const fz_point& b) {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float len2 = dx * dx + dy * dy;

    float t = 0.0f;
    if (len2 > 0.000001f) {
        t = ((px - a.x) * dx + (py - a.y) * dy) / len2;
        t = std::max(0.0f, std::min(1.0f, t));
    }

    const float ex = px - (a.x + t * dx);
    const float ey = py - (a.y + t * dy);
    return std::sqrt(ex * ex + ey * ey);
}

struct EraserShape {
    std::vector<fz_point> points;
    int   opIndex = 0;
    float radius  = 0.0f;
};

bool CoveredByEraser(float x, float y, int opIndex,
                     const std::vector<EraserShape>& erasers) {
    for (const EraserShape& eraser : erasers) {
        if (eraser.opIndex <= opIndex) continue; // only later erasers remove this ink

        if (eraser.points.size() == 1) {
            const float dx = x - eraser.points[0].x;
            const float dy = y - eraser.points[0].y;
            if (dx * dx + dy * dy <= eraser.radius * eraser.radius) return true;
            continue;
        }

        for (size_t i = 1; i < eraser.points.size(); i++) {
            if (PointSegmentDistance(x, y, eraser.points[i - 1], eraser.points[i])
                    <= eraser.radius) {
                return true;
            }
        }
    }
    return false;
}

struct InkGroup {
    SDL_Color color{};
    float width = 0.0f;
    std::vector<std::vector<fz_point>> strokes;
};

struct FillGroup {
    SDL_Color color{};
    float height = 0.0f;
    std::vector<std::vector<fz_point>> strokes;
};

InkGroup& FindInkGroup(std::vector<InkGroup>& groups, const SDL_Color& color, float width) {
    for (InkGroup& group : groups) {
        if (SameColor(group.color, color) && std::fabs(group.width - width) < 0.1f) {
            return group;
        }
    }
    groups.push_back(InkGroup{color, width, {}});
    return groups.back();
}

FillGroup& FindFillGroup(std::vector<FillGroup>& groups, const SDL_Color& color, float height) {
    for (FillGroup& group : groups) {
        if (SameColor(group.color, color) && std::fabs(group.height - height) < 0.5f) {
            return group;
        }
    }
    groups.push_back(FillGroup{color, height, {}});
    return groups.back();
}

}

bool PdfViewerScreen::SaveAnnotatedCopy(std::string& savedDisplayPath)
{
    if (!mIsPdf) return SaveAnnotatedBookPdf(savedDisplayPath);

    const std::vector<int> pages = mAnnotations.AnnotatedPages();
    if (pages.empty() || mPdfPath.empty()) return false;

    std::string dir, name;
    SplitDisplayPath(mPdfPath, dir, name);
    const std::string base = StripExtension(name);

    std::string candidate = base + "_annotated.pdf";
    for (int counter = 2; counter < 1000 && DisplayPathExists(dir + candidate); counter++) {
        candidate = base + "_annotated(" + std::to_string(counter) + ").pdf";
    }
    if (DisplayPathExists(dir + candidate)) return false;

    const std::string displayDest = dir + candidate;
    const std::string realSource  = PathConverter::ToRealPath(mPdfPath);
    const std::string realDest    = PathConverter::ToRealPath(displayDest);

    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    if (!ctx) return false;
    fz_register_document_handlers(ctx);

    fz_document* doc = nullptr;
    bool ok = false;
    fz_var(doc);

    auto addInkAnnotation = [ctx](pdf_page* page, const SDL_Color& color, float width,
                                  const std::vector<std::vector<fz_point>>& strokes) {
        std::vector<int> counts;
        std::vector<fz_point> vertices;
        counts.reserve(strokes.size());
        for (const std::vector<fz_point>& stroke : strokes) {
            if (stroke.empty()) continue;
            counts.push_back(static_cast<int>(stroke.size()));
            vertices.insert(vertices.end(), stroke.begin(), stroke.end());
        }
        if (counts.empty()) return;

        pdf_annot* annot = nullptr;
        fz_var(annot);
        fz_try(ctx) {
            annot = pdf_create_annot(ctx, page, PDF_ANNOT_INK);
            const float rgb[3] = {
                static_cast<float>(color.r) / 255.0f,
                static_cast<float>(color.g) / 255.0f,
                static_cast<float>(color.b) / 255.0f
            };
            pdf_set_annot_color(ctx, annot, 3, rgb);
            pdf_set_annot_border_width(ctx, annot, width);
            pdf_set_annot_ink_list(ctx, annot, static_cast<int>(counts.size()),
                                   counts.data(), vertices.data());
            pdf_update_annot(ctx, annot);
        }
        fz_always(ctx) {
            if (annot) pdf_drop_annot(ctx, annot);
        }
        fz_catch(ctx) {
            fz_rethrow(ctx);
        }
    };

    fz_try(ctx) {
        doc = fz_open_document(ctx, realSource.c_str());

        pdf_document* pdf = pdf_specifics(ctx, doc);
        if (!pdf) fz_throw(ctx, FZ_ERROR_GENERIC, "not a PDF document");

        for (int pageNo : pages) {
            if (pageNo < 0 || pageNo >= mPageCount) continue;

            pdf_page* page = nullptr;
            fz_rect bounds = fz_empty_rect;
            bool pageReady = false;
            fz_var(page);
            fz_var(bounds);

            fz_try(ctx) {
                page = pdf_load_page(ctx, pdf, pageNo);
                bounds = pdf_bound_page(ctx, page, FZ_CROP_BOX);
                pageReady = true;
            }
            fz_catch(ctx) {
                WHBLogPrintf("PdfViewerScreen: page %d load failed: %s",
                             pageNo + 1, fz_caught_message(ctx));
            }

            if (!pageReady) {
                if (page) pdf_drop_page(ctx, page);
                continue;
            }

            const float pageW = bounds.x1 - bounds.x0;
            const float pageH = bounds.y1 - bounds.y0;
            if (pageW <= 0.0f || pageH <= 0.0f) {
                pdf_drop_page(ctx, page);
                continue;
            }

            const std::vector<AnnotationLayer::ExportOp> ops =
                mAnnotations.ExportPage(pageNo);

            std::vector<EraserShape> erasers;
            for (size_t i = 0; i < ops.size(); i++) {
                if (!ops[i].eraser || ops[i].points.empty()) continue;

                EraserShape shape;
                shape.opIndex = static_cast<int>(i);
                shape.radius  = std::max(0.5f, ops[i].width * pageW * 0.5f);
                shape.points.reserve(ops[i].points.size());
                for (const AnnotationLayer::ExportPoint& point : ops[i].points) {
                    shape.points.push_back(fz_point{
                        bounds.x0 + point.u * pageW,
                        bounds.y0 + point.v * pageH
                    });
                }
                erasers.push_back(std::move(shape));
            }

            std::vector<FillGroup> fillGroups;
            std::vector<InkGroup>  inkGroups;

            for (size_t i = 0; i < ops.size(); i++) {
                const AnnotationLayer::ExportOp& op = ops[i];

                if (op.fill) {
                    for (const AnnotationLayer::ExportSpan& span : op.spans) {
                        const float height = std::max(0.6f, (span.v1 - span.v0) * pageH);
                        const float y = bounds.y0 + (span.v0 + span.v1) * 0.5f * pageH;
                        const float x0 = bounds.x0 + span.u0 * pageW;
                        const float x1 = bounds.x0 + span.u1 * pageW;
                        if (x1 <= x0) continue;

                        FindFillGroup(fillGroups, op.color, height)
                            .strokes.push_back({fz_point{x0, y}, fz_point{x1, y}});
                    }
                    continue;
                }

                if (op.eraser) continue;

                const float width = std::max(0.4f, op.width * pageW);
                std::vector<fz_point> run;

                for (const AnnotationLayer::ExportPoint& point : op.points) {
                    const float x = bounds.x0 + point.u * pageW;
                    const float y = bounds.y0 + point.v * pageH;

                    if (CoveredByEraser(x, y, static_cast<int>(i), erasers)) {
                        if (!run.empty()) {
                            if (run.size() == 1) run.push_back(run.front());
                            FindInkGroup(inkGroups, op.color, width).strokes.push_back(run);
                            run.clear();
                        }
                    } else {
                        run.push_back(fz_point{x, y});
                    }
                }

                if (!run.empty()) {
                    if (run.size() == 1) run.push_back(run.front());
                    FindInkGroup(inkGroups, op.color, width).strokes.push_back(run);
                }
            }

            fz_try(ctx) {
                // Fills sit underneath every ink annotation.
                for (const FillGroup& group : fillGroups) {
                    addInkAnnotation(page, group.color, group.height, group.strokes);
                }
                for (const InkGroup& group : inkGroups) {
                    addInkAnnotation(page, group.color, group.width, group.strokes);
                }
            }
            fz_catch(ctx) {
                WHBLogPrintf("PdfViewerScreen: page %d annotate failed: %s",
                             pageNo + 1, fz_caught_message(ctx));
            }

            pdf_drop_page(ctx, page);
        }

        pdf_save_document(ctx, pdf, realDest.c_str(), &pdf_default_write_options);
        ok = true;
    }
    fz_catch(ctx) {
        WHBLogPrintf("PdfViewerScreen: save failed: %s", fz_caught_message(ctx));
        ok = false;
    }

    if (doc) fz_drop_document(ctx, doc);
    fz_drop_context(ctx);

    if (ok) {
        savedDisplayPath = displayDest;
        mSavedCopy = true;
    }
    return ok;
}

bool PdfViewerScreen::SaveAnnotatedBookPdf(std::string& savedDisplayPath)
{
    const std::vector<int> pages = mAnnotations.AnnotatedPages();
    if (pages.empty() || mPdfPath.empty()) return false;

    std::string dir, name;
    SplitDisplayPath(mPdfPath, dir, name);
    const std::string base = StripExtension(name);

    std::string candidate = base + "_annotated.pdf";
    for (int counter = 2; counter < 1000 && DisplayPathExists(dir + candidate); counter++) {
        candidate = base + "_annotated(" + std::to_string(counter) + ").pdf";
    }
    if (DisplayPathExists(dir + candidate)) return false;

    const std::string displayDest = dir + candidate;
    const std::string realSource  = PathConverter::ToRealPath(mPdfPath);
    const std::string realDest    = PathConverter::ToRealPath(displayDest);

    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    if (!ctx) return false;
    fz_register_document_handlers(ctx);

    fz_document*  src = nullptr;
    pdf_document* out = nullptr;
    std::vector<fz_image*> images;
    fz_var(src);
    fz_var(out);
    bool ok = false;

    fz_try(ctx) {
        src = fz_open_document(ctx, realSource.c_str());
        fz_layout_document(ctx, src, 480, 700, 12);
        out = pdf_create_document(ctx);

        int added = 0;
        for (int pageNo : pages) {
            if (pageNo < 0 || pageNo >= mPageCount) continue;

            fz_page*   page      = nullptr;
            fz_pixmap* pixmap    = nullptr;
            fz_image*  image     = nullptr;
            pdf_obj*   ref       = nullptr;
            pdf_obj*   xobjects  = nullptr;
            pdf_obj*   resources = nullptr;
            fz_buffer* contents  = nullptr;

            fz_var(page);
            fz_var(pixmap);
            fz_var(image);
            fz_var(ref);
            fz_var(xobjects);
            fz_var(resources);
            fz_var(contents);

            fz_try(ctx) {
                page = fz_load_page(ctx, src, pageNo);
                const fz_rect bounds = fz_bound_page(ctx, page);
                const float pageW = bounds.x1 - bounds.x0;
                const float pageH = bounds.y1 - bounds.y0;
                if (pageW <= 0.0f || pageH <= 0.0f) {
                    fz_throw(ctx, FZ_ERROR_GENERIC, "empty page");
                }

                float scale = 1400.0f / std::max(pageW, pageH);
                if (scale > 3.0f) scale = 3.0f;

                pixmap = fz_new_pixmap_from_page(
                    ctx, page, fz_scale(scale, scale), fz_device_rgb(ctx), 0);

                const int w = fz_pixmap_width(ctx, pixmap);
                const int h = fz_pixmap_height(ctx, pixmap);
                const int stride = fz_pixmap_stride(ctx, pixmap);
                unsigned char* samples = fz_pixmap_samples(ctx, pixmap);

                std::vector<Uint8> overlay;
                if (mAnnotations.RenderPageRaster(pageNo, w, h, overlay)) {
                    for (int y = 0; y < h; y++) {
                        unsigned char* row = samples + static_cast<size_t>(y) * stride;
                        const Uint8* srcRow = overlay.data() + static_cast<size_t>(y) * w * 4;
                        for (int x = 0; x < w; x++) {
                            const Uint8 alpha = srcRow[x * 4 + 3];
                            if (alpha == 0) continue;

                            const float keep = 1.0f - alpha / 255.0f;
                            for (int c = 0; c < 3; c++) {
                                const float value = srcRow[x * 4 + c] + row[x * 3 + c] * keep;
                                row[x * 3 + c] = static_cast<unsigned char>(
                                    std::min(255.0f, value));
                            }
                        }
                    }
                }

                image = fz_new_image_from_pixmap(ctx, pixmap, nullptr);
                ref = pdf_add_image(ctx, out, image);

                xobjects = pdf_new_dict(ctx, out, 2);
                pdf_dict_puts(ctx, xobjects, "Im0", ref);

                resources = pdf_new_dict(ctx, out, 2);
                pdf_dict_put(ctx, resources, PDF_NAME(XObject), xobjects);

                char cmds[128];
                snprintf(cmds, sizeof(cmds),
                         "q %.4f 0 0 %.4f 0 0 cm /Im0 Do Q\n", pageW, pageH);
                contents = fz_new_buffer_from_copied_data(
                    ctx, reinterpret_cast<const unsigned char*>(cmds),
                    std::strlen(cmds));

                pdf_obj* pageObj = pdf_add_page(ctx, out,
                                                fz_make_rect(0, 0, pageW, pageH),
                                                0, resources, contents);
                pdf_insert_page(ctx, out, -1, pageObj);
                pdf_drop_obj(ctx, pageObj);

                images.push_back(image);
                image = nullptr;
                added++;
            }
            fz_always(ctx) {
                if (contents)  fz_drop_buffer(ctx, contents);
                if (resources) pdf_drop_obj(ctx, resources);
                if (xobjects)  pdf_drop_obj(ctx, xobjects);
                if (ref)       pdf_drop_obj(ctx, ref);
                if (image)     fz_drop_image(ctx, image);
                if (pixmap)    fz_drop_pixmap(ctx, pixmap);
                if (page)      fz_drop_page(ctx, page);
            }
            fz_catch(ctx) {
                WHBLogPrintf("PdfViewerScreen: export page %d failed: %s",
                             pageNo + 1, fz_caught_message(ctx));
            }
        }

        if (added == 0) {
            fz_throw(ctx, FZ_ERROR_GENERIC, "no pages exported");
        }

        pdf_write_options opts = pdf_default_write_options;
        opts.do_compress        = 1;
        opts.do_compress_images = 1;
        opts.do_compress_fonts  = 1;
        pdf_save_document(ctx, out, realDest.c_str(), &opts);
        ok = true;
    }
    fz_catch(ctx) {
        WHBLogPrintf("PdfViewerScreen: export failed: %s", fz_caught_message(ctx));
        ok = false;
    }

    for (fz_image* image : images) {
        if (image) fz_drop_image(ctx, image);
    }
    if (out) pdf_drop_document(ctx, out);
    if (src) fz_drop_document(ctx, src);
    fz_drop_context(ctx);

    if (ok) {
        savedDisplayPath = displayDest;
        mSavedCopy = true;
    }
    return ok;
}

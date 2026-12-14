#pragma once

#include "../Screen.hpp"
#include "../utils/ui/AnnotationLayer.hpp"
#include <SDL.h>
#include <string>
#include <vector>
#include <coreinit/thread.h>
#include <coreinit/mutex.h>
#include <coreinit/semaphore.h>

extern "C" {
#include <mupdf/fitz.h>
}

class PdfViewerScreen : public Screen {
public:
    explicit PdfViewerScreen(const std::string& pdfPath);
    ~PdfViewerScreen() override;

    void Draw() override;
    bool Update(Input& input) override;

    bool ShouldClose() const { return mShouldClose; }
    bool SavedCopy() const { return mSavedCopy; }

private:
    void RequestRender(int page, float zoom, int rotation);

    void RenderWorker();
    static int RenderThreadEntry(int argc, const char** argv);

    void CalculateDisplayRect(SDL_Rect& rect);
    void ApplyPointer(Input& input);
    void ApplyPointerAnnotation(Input& input);
    void ApplyAnnotationTouch(Input& input);
    void UploadPendingTexture();

    const char* HintLeft() const;
    const char* HintCenter() const;
    const char* HintRight() const;

    bool SaveAnnotatedCopy(std::string& savedDisplayPath);
    bool SaveAnnotatedBookPdf(std::string& savedDisplayPath);

    std::string mPdfPath;

    fz_context*  mCtx;
    fz_document* mDoc;

    int mPageCount;
    int mCurrentPage;

    SDL_Texture* mTexture;
    int          mTexWidth;
    int          mTexHeight;
    int          mTexPage;

    OSMutex              mResultMutex;
    std::vector<uint8_t> mPendingPixels; // RGB24
    int                  mPendingPage;
    int                  mPendingW;
    int                  mPendingH;
    int                  mPendingStride;
    bool                 mResultReady;

    OSMutex     mRequestMutex;
    OSSemaphore mRequestSem;
    int         mRequestPage;
    float       mRequestZoom;
    int         mRequestRotation;
    bool        mRenderThreadRunning;
    bool        mStopThread;

    OSThread    mThread;
    uint8_t*    mThreadStack;
    static constexpr uint32_t THREAD_STACK_SIZE = 256 * 1024;

    float mZoom;
    float mOffsetX;
    float mOffsetY;
    int   mRotation;

    float    mLastRequestedZoom;
    int      mLastRequestedPage;
    int      mLastRequestedRotation;
    int      mZoomSettleFrames;
    static constexpr int ZOOM_SETTLE_FRAMES = 6;

    static constexpr float ZOOM_MIN  = 1.0f;
    static constexpr float ZOOM_MAX  = 8.0f;
    static constexpr float ZOOM_STEP = 0.05f;
    static constexpr float ZOOM_DPAD_STEP = 0.25f;
    static constexpr float PAN_SPEED = 8.0f;

    bool mRendering;
    bool mShouldClose;
    bool mLoadError;
    bool mBarsHidden;

    bool mPointerValid = false;
    int  mPointerX = 0;
    int  mPointerY = 0;
    int      mPointerHint = -1;
    uint32_t mPointerHintButton = 0;
    std::string mErrorMessage;

    AnnotationLayer mAnnotations;
    bool mAnnotateMode = false;
    bool mSavedCopy = false;
    bool mIsPdf = true;
};

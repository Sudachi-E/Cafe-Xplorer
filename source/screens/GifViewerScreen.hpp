#pragma once

#include "../Screen.hpp"
#include <SDL.h>
#include <SDL_image.h>
#include <string>
#include <vector>

class GifViewerScreen : public Screen {
public:
    explicit GifViewerScreen(const std::string& gifPath,
                             const std::vector<std::string>& siblingPaths = {});
    ~GifViewerScreen() override;

    void Draw() override;
    bool Update(Input& input) override;

    bool ShouldClose() const { return mShouldClose; }

private:
    void LoadGif();
    void StepGif(int direction);
    void ApplyTouch(Input& input);
    void ApplyPointer(Input& input);
    void CalculateDisplayRect(SDL_Rect& rect);

    std::string mGifPath;

    std::vector<SDL_Texture*> mFrames;
    std::vector<int>          mDelays;

    int    mFrameCount;
    int    mCurrentFrame;
    Uint32 mLastFrameTime;

    int   mImageWidth;
    int   mImageHeight;
    float mZoom;
    float mOffsetX;
    float mOffsetY;
    float mFitScale;

    static constexpr float ZOOM_MIN  = 1.0f;
    static constexpr float ZOOM_MAX  = 8.0f;
    static constexpr float ZOOM_STEP = 0.05f;
    static constexpr float PAN_SPEED = 8.0f;

    bool mIsPlaying;
    bool mShouldClose;
    bool mLoadError;
    bool mBarsHidden;
    std::vector<std::string> mPaths;
    size_t mPathIndex;

    bool mPointerValid = false;
    int  mPointerX = 0;
    int  mPointerY = 0;
    int      mPointerHint = -1;
    uint32_t mPointerHintButton = 0;
};

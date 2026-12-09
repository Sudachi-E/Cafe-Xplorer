#pragma once
#include "../Screen.hpp"
#include "../video/VideoDecoder.hpp"
#include <SDL2/SDL.h>
#include <string>

class VideoPlayerScreen : public Screen {
public:
    VideoPlayerScreen(const std::string& videoPath);
    ~VideoPlayerScreen();
    
    void Draw() override;
    bool Update(Input &input) override;
    
    bool ShouldClose() const { return mShouldClose; }
    
private:
    void DrawOverlayUI();
    void ApplyTouch(Input &input);
    void ApplyPointer(Input &input);
    void DrawPlaybackControls();
    void CalculateDisplayRect(SDL_Rect& rect);
    void UpdatePlayback();
    void InitializeVideo();
    SDL_Texture* CreateVideoTexture();
    void SetDimmingAllowed(bool allowed);
    void SeekRelative(double deltaSeconds);
    
    std::string mVideoPath;
    VideoDecoder mDecoder;
    SDL_Texture* mVideoTexture;
    bool mTextureNv12;
    bool mMatrixFull709;
    bool mFrameShown;
    
    bool mShouldClose;
    bool mLoadError;
    bool mIsPlaying;
    bool mIsPaused;
    bool mInitialized;
    bool mShowUI;
    bool mShowTopBar;
    bool mShowSeekbar;
    bool mIsRawVideo;
    bool mShowRawVideoWarning;
    
    int mVideoWidth;
    int mVideoHeight;

    int mShownGeneration;

    Uint32 mUIHideTime;

    int mSeekHoldDir;
    double mSeekStep;
    Uint32 mSeekNextRepeat;

    bool mDimmingAllowed;
    bool mDimWasEnabled;

    bool mPointerValid = false;
    int  mPointerX = 0;
    int  mPointerY = 0;
    int      mPointerHint = -1;
    uint32_t mPointerHintButton = 0;
};

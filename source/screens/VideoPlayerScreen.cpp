#include "VideoPlayerScreen.hpp"
#include "../Gfx.hpp"
#include "../filemanager/PathConverter.hpp"
#include <whb/log.h>
#include <coreinit/energysaver.h>

VideoPlayerScreen::VideoPlayerScreen(const std::string& videoPath)
    : mVideoPath(PathConverter::ToRealPath(videoPath)), mVideoTexture(nullptr), mTextureNv12(false),
      mMatrixFull709(false), mFrameShown(false), mShouldClose(false),
      mLoadError(false), mIsPlaying(false), mIsPaused(false), mInitialized(false),
      mShowUI(true), mShowTopBar(true), mShowSeekbar(true), mIsRawVideo(false), mShowRawVideoWarning(false),
      mVideoWidth(1280), mVideoHeight(720), mShownGeneration(-1),
      mUIHideTime(0), mDimmingAllowed(true), mDimWasEnabled(true),
      mSeekHoldDir(0), mSeekStep(0.0), mSeekNextRepeat(0) {
    
}

VideoPlayerScreen::~VideoPlayerScreen() {
    WHBLogPrintf("VideoPlayerScreen::~VideoPlayerScreen - Starting");
    SetDimmingAllowed(true);
    
    if (mVideoTexture) {
        WHBLogPrintf("VideoPlayerScreen::~VideoPlayerScreen - Destroying texture");
        SDL_DestroyTexture(mVideoTexture);
        WHBLogPrintf("VideoPlayerScreen::~VideoPlayerScreen - Texture destroyed");
    }
    
    WHBLogPrintf("VideoPlayerScreen::~VideoPlayerScreen - Closing decoder");
    mDecoder.Close();
    WHBLogPrintf("VideoPlayerScreen::~VideoPlayerScreen - Complete");
}

void VideoPlayerScreen::SetDimmingAllowed(bool allowed) {
    if (mDimmingAllowed == allowed) {
        return;
    }
    mDimmingAllowed = allowed;

    if (!allowed) {
        uint32_t enabled = 0;
        mDimWasEnabled = (IMIsDimEnabled(&enabled) == 0) && (enabled != 0);
        if (IMDisableDim() == 0) {
            WHBLogPrintf("[PERF] Screen dimming off");
        }
    } else if (mDimWasEnabled) {
        if (IMEnableDim() == 0) {
            WHBLogPrintf("[PERF] Screen dimming restored");
        }
    }
}

void VideoPlayerScreen::Draw() {
    Gfx::Clear(Gfx::COLOR_BLACK);

    if (!mInitialized && !mLoadError) {
        InitializeVideo();
    }

    if (mShowRawVideoWarning) {
        Gfx::Clear(Gfx::COLOR_BLACK);
        
        int centerX = Gfx::SCREEN_WIDTH / 2;
        int centerY = Gfx::SCREEN_HEIGHT / 2;
        
        Gfx::Print(centerX, centerY - 30, 30, Gfx::COLOR_FIXED_WHITE,
                   "Raw Video Not Supported", Gfx::ALIGN_CENTER);
        
        Gfx::Print(centerX, centerY + 40, 24, Gfx::COLOR_ALT_TEXT,
                   "Press B to go back", Gfx::ALIGN_CENTER);
        
        DrawOverlayUI();
        return;
    }
    
    if (mLoadError) {
        char errorMsg[256];
        if (mVideoHeight == 1) {
            if (mVideoWidth == -999) {
                snprintf(errorMsg, sizeof(errorMsg), "File not found or can't be opened");
            } else {
                snprintf(errorMsg, sizeof(errorMsg), "FFmpeg error: %d (0x%X)", mVideoWidth, (unsigned int)mVideoWidth);
            }
        } else if (mVideoHeight == 2) {
            snprintf(errorMsg, sizeof(errorMsg), "Failed to read stream info");
        } else if (mVideoHeight == 3) {
            snprintf(errorMsg, sizeof(errorMsg), "No video stream found");
        } else if (mVideoHeight == 4) {
            snprintf(errorMsg, sizeof(errorMsg), "Unsupported codec: %s (ID: %d)",
                     mDecoder.GetFailedCodecName().empty()
                         ? "unknown"
                         : mDecoder.GetFailedCodecName().c_str(),
                     mVideoWidth);
        } else if (mVideoHeight == 5) {
            snprintf(errorMsg, sizeof(errorMsg), "Failed to allocate codec context");
        } else if (mVideoHeight == 6) {
            snprintf(errorMsg, sizeof(errorMsg), "Failed to copy codec params");
        } else if (mVideoHeight == 7) {
            snprintf(errorMsg, sizeof(errorMsg), "Failed to open codec");
        } else if (mVideoHeight == 8) {
            snprintf(errorMsg, sizeof(errorMsg), "Failed to allocate frames");
        } else if (mVideoHeight == 9) {
            snprintf(errorMsg, sizeof(errorMsg), "Failed to init scaler");
        } else {
            snprintf(errorMsg, sizeof(errorMsg), "Unknown error");
        }
        
        Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2, 30,
                   Gfx::COLOR_FIXED_WHITE, "Failed to load video", Gfx::ALIGN_CENTER);
        Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2 + 60, 28,
                   Gfx::COLOR_ALT_TEXT, errorMsg, Gfx::ALIGN_CENTER);
        DrawOverlayUI();
        return;
    }
    
    if (!mVideoTexture) {
        Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2, 30,
                   Gfx::COLOR_FIXED_WHITE, "Loading video...", Gfx::ALIGN_CENTER);
        DrawOverlayUI();
        return;
    }

    if (!mFrameShown) {
        DrawOverlayUI();
        return;
    }
    
    SDL_Rect dstRect;
    CalculateDisplayRect(dstRect);
    
    SDL_RenderCopy(Gfx::GetRenderer(), mVideoTexture, nullptr, &dstRect);

    DrawOverlayUI();
}

static constexpr const char *VIDEO_HINT_LEFT   = "B: Back";
static constexpr const char *VIDEO_HINT_CENTER = "A: Play/Pause";

static const char *VideoHintRight() {
    return Screen::GetActiveControllerType() == Input::CONTROLLER_TYPE_WIIMOTE
               ? "DPad L/R: Seek" : "L/R: Seek  DPad L/R: Seek";
}

static uint32_t HintButtonForLabel(const std::string &label) {
    if (label == "Back")                      return Input::BUTTON_B;
    if (label == "Play/Pause")                return Input::BUTTON_A;
    return 0;
}

bool VideoPlayerScreen::Update(Input &input) {
    ApplyTouch(input);
    ApplyPointer(input);
    ApplyHintPress(input, mPointerHintButton);
    if (mShowRawVideoWarning) {
        if (input.data.buttons_d & Input::BUTTON_B) {
            mShouldClose = true;
            return false;
        }
        return true;
    }
    
    if (input.data.buttons_d & Input::BUTTON_B) {
        if (mIsPlaying && !mIsPaused) {
            mIsPaused = true;
            mShowTopBar = true;
            mShowUI = true;
            mShowSeekbar = true;
            mDecoder.SetPaused(true);
            SetDimmingAllowed(true);
            WHBLogPrintf("[SYNC] PAUSE (B button) at %.2f s", mDecoder.GetCurrentTime());
        } else {
            mShouldClose = true;
            return false;
        }
    }

    if (input.data.buttons_d & Input::BUTTON_A) {
        mUIHideTime = SDL_GetTicks() + 5000;
        if (!mIsPlaying) {
            mIsPlaying = true;
            mIsPaused = false;
            mShowTopBar = false;
            mShowUI = false;
            mShowSeekbar = true;
            mDecoder.SetPlaybackArmed(true);
            mDecoder.SetPaused(false);
            mDecoder.StartAudio();
            SetDimmingAllowed(false);
            WHBLogPrintf("[SYNC] PLAY (%s) at %.2f s",
                         mDecoder.HasAudioOutput() ? "A-V" : "WALL-CLOCK", mDecoder.GetCurrentTime());
        } else if (mIsPaused) {
            mIsPaused = false;
            mShowTopBar = false;
            mShowUI = false;
            mShowSeekbar = true;
            mDecoder.SetPlaybackArmed(true);
            mDecoder.SetPaused(false);
            SetDimmingAllowed(false);
            WHBLogPrintf("[SYNC] RESUME at %.2f s", mDecoder.GetCurrentTime());
        } else {
            mIsPaused = true;
            mShowTopBar = true;
            mShowUI = true;
            mShowSeekbar = true;
            mDecoder.SetPaused(true);
            SetDimmingAllowed(true);
            WHBLogPrintf("[SYNC] PAUSE at %.2f s", mDecoder.GetCurrentTime());
        }
    }

    // Seeking jumps 10 s a press. Holding one keeps jumping and widens the step, so a
    // far-away spot costs a short hold instead of multiple taps. The Wii Remote uses
    // the d-pad left and right seek for seeking.
    const Uint32 now = SDL_GetTicks();
    const int holdDir = (input.data.buttons_h & (Input::BUTTON_L | Input::BUTTON_LEFT)) ? -1
                      : (input.data.buttons_h & (Input::BUTTON_R | Input::BUTTON_RIGHT)) ?  1 : 0;

    if (input.data.buttons_d & (Input::BUTTON_L | Input::BUTTON_LEFT)) {
        mUIHideTime = now + 5000;
        mSeekHoldDir = -1;
        mSeekStep = 10.0;
        mSeekNextRepeat = now + 400;
        SeekRelative(-mSeekStep);
    } else if (input.data.buttons_d & (Input::BUTTON_R | Input::BUTTON_RIGHT)) {
        mUIHideTime = now + 5000;
        mSeekHoldDir = 1;
        mSeekStep = 10.0;
        mSeekNextRepeat = now + 400;
        SeekRelative(mSeekStep);
    } else if (mSeekHoldDir != 0 && holdDir == mSeekHoldDir && now >= mSeekNextRepeat) {
        mSeekStep = (mSeekStep < 60.0) ? mSeekStep + 10.0 : 60.0;
        mSeekNextRepeat = now + 250;
        mUIHideTime = now + 5000;
        SeekRelative(mSeekHoldDir * mSeekStep);
    }

    if (mSeekHoldDir != 0 && holdDir != mSeekHoldDir) {
        WHBLogPrintf("[SYNC] Seek hold released at %.1f s", mDecoder.GetCurrentTime());
        mSeekHoldDir = 0;
        mSeekNextRepeat = 0;
    }
    
    if (mIsPlaying && !mIsPaused) {
        UpdatePlayback();
    }

    // Any button press resets the hide timer
    if (mIsPlaying && !mIsPaused && input.data.buttons_d != 0) {
        mUIHideTime = SDL_GetTicks() + 5000;
        mShowSeekbar = true;
    }

    // Auto-hide seekbar after 5 seconds of no input (but not while paused)
    if (!mIsPaused && mShowSeekbar && mUIHideTime > 0 && SDL_GetTicks() >= mUIHideTime) {
        mShowSeekbar = false;
        mUIHideTime = 0;
    }

    return true;
}

void VideoPlayerScreen::ApplyPointer(Input &input) {
    mPointerValid = input.data.pointerValid;
    mPointerX     = input.data.pointerX;
    mPointerY     = input.data.pointerY;

    if (!input.data.touched) {
        mPointerHint       = -1;
        mPointerHintButton = 0;
    }

    if (!mPointerValid || !mShowUI) {
        return;
    }
    if (input.data.touched || input.data.touchPressed) {
        return;
    }

    const std::vector<HintBox> hints = BottomBarHints(VIDEO_HINT_LEFT, VIDEO_HINT_CENTER, VideoHintRight());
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

void VideoPlayerScreen::ApplyTouch(Input &input) {
    if (!input.data.touchPressed || mShowRawVideoWarning || mLoadError) {
        return;
    }

    if (mShowUI && ApplyHintTap(input, HintButtonForLabel, VIDEO_HINT_LEFT, VIDEO_HINT_CENTER,
                                VideoHintRight(), mPointerHint, mPointerHintButton)) {
        return;
    }

    const int tx = input.data.touchX;
    const int ty = input.data.touchY;

    const double duration = mDecoder.GetDuration();
    if (mShowSeekbar && duration > 0.0) {
        const int barX     = 40;
        const int barWidth = Gfx::SCREEN_WIDTH - 80;
        const int barY     = static_cast<int>(Gfx::SCREEN_HEIGHT) -
                             (mShowUI ? Screen::BOTTOM_BAR_HEIGHT : 0) - 30;
        if (tx >= barX && tx < barX + barWidth && ty >= barY - 24 && ty < barY + 32) {
            double target = duration * static_cast<double>(tx - barX) / barWidth;
            if (target < 0.0) target = 0.0;
            if (target > duration) target = duration;
            mDecoder.Seek(target);
            mUIHideTime  = SDL_GetTicks() + 5000;
            mShowSeekbar = true;
            return;
        }
    }

    input.data.buttons_d |= Input::BUTTON_A;
}

void VideoPlayerScreen::SeekRelative(double deltaSeconds) {
    double newTime = mDecoder.GetCurrentTime() + deltaSeconds;
    const double duration = mDecoder.GetDuration();
    if (newTime < 0.0) newTime = 0.0;
    if (duration > 0.0 && newTime > duration) newTime = duration;

    Uint32 seekStart = SDL_GetTicks();
    mDecoder.Seek(newTime);
    WHBLogPrintf("[SYNC] Seek %s to %.1f s took %ums (step %.0f s)",
                 deltaSeconds < 0.0 ? "back" : "forward", newTime,
                 SDL_GetTicks() - seekStart, mSeekStep);
}

void VideoPlayerScreen::DrawOverlayUI() {
    if (mShowTopBar) {
        size_t slash = mVideoPath.find_last_of('/');
        std::string filename = (slash != std::string::npos)
                               ? mVideoPath.substr(slash + 1) : mVideoPath;
        DrawTopBar(filename.c_str());
    }
    if (mShowUI) {
        DrawBottomBar(VIDEO_HINT_LEFT, VIDEO_HINT_CENTER, VideoHintRight(), mPointerHint);
    }
    if (mShowSeekbar) {
        DrawPlaybackControls();
    }

    if (mPointerValid) {
        Gfx::DrawPointerCursor(mPointerX, mPointerY);
    }
}

void VideoPlayerScreen::DrawPlaybackControls() {
    
    double displayTime = mDecoder.GetCurrentTime();
    if (displayTime < 0.0) {
        displayTime = 0.0;
    }

    const int uiBottom = mShowUI ? Screen::BOTTOM_BAR_HEIGHT : 0;
    const int barY = static_cast<int>(Gfx::SCREEN_HEIGHT) - uiBottom - 30;
    const int timeY = barY - 26;

    char timeStr[64];
    snprintf(timeStr, sizeof(timeStr), "%.1f / %.1f s",
             displayTime, mDecoder.GetDuration());
    Gfx::Print(Gfx::SCREEN_WIDTH - 40, timeY, 26,
               Gfx::COLOR_FIXED_WHITE, timeStr, Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);

    int barWidth = Gfx::SCREEN_WIDTH - 80;
    int barHeight = 8;
    int barX = 40;

    SDL_Rect bgRect = {barX, barY, barWidth, barHeight};
    SDL_SetRenderDrawColor(Gfx::GetRenderer(), 60, 60, 60, 255);
    SDL_RenderFillRect(Gfx::GetRenderer(), &bgRect);

    if (mDecoder.GetDuration() > 0) {
        int progressWidth = (int)(barWidth * (displayTime / mDecoder.GetDuration()));
        SDL_Rect progressRect = {barX, barY, progressWidth, barHeight};
        SDL_SetRenderDrawColor(Gfx::GetRenderer(), 0, 150, 255, 255);
        SDL_RenderFillRect(Gfx::GetRenderer(), &progressRect);
    }
}

void VideoPlayerScreen::CalculateDisplayRect(SDL_Rect& rect) {
    float videoAspect = static_cast<float>(mVideoWidth) / static_cast<float>(mVideoHeight);

    const int viewportWidth = static_cast<int>(Gfx::SCREEN_WIDTH);
    const int viewportHeight = static_cast<int>(Gfx::SCREEN_HEIGHT);
    float viewportAspect = static_cast<float>(viewportWidth) / static_cast<float>(viewportHeight);

    if (videoAspect > viewportAspect) {
        rect.w = viewportWidth;
        rect.h = static_cast<int>(viewportWidth / videoAspect);
        rect.x = 0;
        rect.y = (viewportHeight - rect.h) / 2;
    } else {
        rect.h = viewportHeight;
        rect.w = static_cast<int>(viewportHeight * videoAspect);
        rect.x = (viewportWidth - rect.w) / 2;
        rect.y = 0;
    }
}

void VideoPlayerScreen::UpdatePlayback() {
    static Uint32 lastLogTime = 0;
    static int framesShown = 0;
    static int framesWaiting = 0;

    bool formatChanged = mTextureNv12 !=
                         (mDecoder.GetOutputFormat() == VideoDecoder::OutputFormat::Nv12);

    if (mDecoder.GetWidth() != mVideoWidth || mDecoder.GetHeight() != mVideoHeight || formatChanged) {
        int newWidth = mDecoder.GetWidth();
        int newHeight = mDecoder.GetHeight();
        if (newWidth > 0 && newHeight > 0) {
            WHBLogPrintf("[PERF] Video size changed to %dx%d, recreating the texture", newWidth, newHeight);
            mVideoWidth = newWidth;
            mVideoHeight = newHeight;
            if (mVideoTexture) {
                SDL_DestroyTexture(mVideoTexture);
                mVideoTexture = nullptr;
            }
            mVideoTexture = CreateVideoTexture();
            mMatrixFull709 = false;
            mFrameShown = false;
            if (!mVideoTexture) {
                WHBLogPrintf("[PERF] Failed to recreate the texture at %dx%d", mVideoWidth, mVideoHeight);
            }
        }
    }

    if (!mDecoder.IsPlaybackArmed()) {
        return;
    }

    int generation = mDecoder.GetGeneration();
    bool first = mShownGeneration != generation;
    double clock = mDecoder.MasterClock();

#ifdef SDL_WIIU_YUV_MATRIX
    if (mTextureNv12 && mVideoTexture && !mMatrixFull709 && mDecoder.IsFullRange709()) {
        static const float full709[16] = {
            0.0f, -128.0f / 255.0f, -128.0f / 255.0f, 0.0f,
            1.0f, 1.0f, 1.0f, 0.0f,
            0.0f, -0.187324273f, 1.8556f, 0.0f,
            1.5748f, -0.468124273f, 0.0f, 0.0f,
        };
        if (SDL_WiiUSetYUVTextureMatrix(mVideoTexture, full709) == 0) {
            mMatrixFull709 = true;
            WHBLogPrintf("[PERF] full-range BT.709 matrix on the video texture");
        }
    }
#endif

    VideoDecoder::Present result = mDecoder.PresentFrame(mVideoTexture, clock, first);

    if (result == VideoDecoder::Present::Showed) {
        mShownGeneration = generation;
        mFrameShown = true;
        framesShown++;
    } else if (result == VideoDecoder::Present::Waiting) {
        framesWaiting++;
    } else {
        mIsPlaying = false;
        mDecoder.StopAudio();
        mDecoder.SetPlaybackArmed(false);  // stop the workers at EOF
        SetDimmingAllowed(true);
        mShowTopBar = true;
        mShowUI = true;
        mShowSeekbar = true;
        mUIHideTime = 0;
        WHBLogPrintf("[SYNC] End of video at %.2f s", mDecoder.GetCurrentTime());
        return;
    }

    Uint32 now = SDL_GetTicks();
    if ((now - lastLogTime) > 2000) {
        double videoPts = mDecoder.GetCurrentTime();
        WHBLogPrintf("[SYNC] %s clock=%.2f vPTS=%.2f aPTS=%.2f drift=%.0fms shown=%d waiting=%d dropped=%d",
                     mDecoder.HasAudioOutput() ? "A-V" : "WALL-CLOCK", clock, videoPts,
                     mDecoder.GetAudioTime(), (videoPts - clock) * 1000.0, framesShown, framesWaiting,
                     mDecoder.TakeFramesDropped());
        lastLogTime = now;
        framesShown = 0;
        framesWaiting = 0;
    }
}

SDL_Texture* VideoPlayerScreen::CreateVideoTexture() {

    SDL_SetYUVConversionMode(mVideoHeight >= 700 ? SDL_YUV_CONVERSION_BT709
                                                 : SDL_YUV_CONVERSION_BT601);

    SDL_Texture* texture = SDL_CreateTexture(Gfx::GetRenderer(), SDL_PIXELFORMAT_NV12,
                                             SDL_TEXTUREACCESS_STREAMING,
                                             mVideoWidth, mVideoHeight);
    if (texture) {
        mDecoder.SetOutputFormat(VideoDecoder::OutputFormat::Nv12);
        mTextureNv12 = true;
        WHBLogPrintf("[PERF] NV12 texture, converting pictures on the GPU");
        return texture;
    }

    WHBLogPrintf("[PERF] No NV12 texture (%s), converting pictures on the CPU", SDL_GetError());
    mDecoder.SetOutputFormat(VideoDecoder::OutputFormat::Rgba32);
    mTextureNv12 = false;
    return SDL_CreateTexture(Gfx::GetRenderer(), SDL_PIXELFORMAT_RGBA32,
                             SDL_TEXTUREACCESS_STREAMING,
                             mVideoWidth, mVideoHeight);
}

void VideoPlayerScreen::InitializeVideo() {
    Uint32 initStart = SDL_GetTicks();
    WHBLogPrintf("[PERF] InitializeVideo: Starting initialization");
    
    mInitialized = true;
    
    Uint32 openStart = SDL_GetTicks();
    if (!mDecoder.Open(mVideoPath)) {
        mLoadError = true;
        mVideoWidth = mDecoder.GetWidth();
        mVideoHeight = mDecoder.GetHeight();
        WHBLogPrintf("[PERF] InitializeVideo: Failed to open video");
        return;
    }
    Uint32 openEnd = SDL_GetTicks();
    WHBLogPrintf("[PERF] InitializeVideo: Decoder.Open took %u ms", openEnd - openStart);
    
    mVideoWidth = mDecoder.GetWidth();
    mVideoHeight = mDecoder.GetHeight();
    
    if (mVideoWidth <= 0 || mVideoHeight <= 0) {
        mLoadError = true;
        mDecoder.Close();
        WHBLogPrintf("[PERF] InitializeVideo: Invalid dimensions %dx%d", mVideoWidth, mVideoHeight);
        return;
    }
    
    WHBLogPrintf("[PERF] InitializeVideo: Video dimensions %dx%d", mVideoWidth, mVideoHeight);
    
    if (mDecoder.IsRawVideo()) {
        WHBLogPrintf("[PERF] InitializeVideo: RAW VIDEO DETECTED - Not supported");
        mIsRawVideo = true;
        mShowRawVideoWarning = true;
        mDecoder.Close();
        Uint32 initEnd = SDL_GetTicks();
        WHBLogPrintf("[PERF] InitializeVideo: Raw video not supported (took %u ms)", initEnd - initStart);
        return;
    }
    
    Uint32 textureStart = SDL_GetTicks();
    mVideoTexture = CreateVideoTexture();
    Uint32 textureEnd = SDL_GetTicks();
    WHBLogPrintf("[PERF] InitializeVideo: Texture creation took %u ms", textureEnd - textureStart);
    
    if (!mVideoTexture) {
        mLoadError = true;
        mDecoder.Close();
        WHBLogPrintf("[PERF] InitializeVideo: Failed to create texture");
        return;
    }
    
    double fps = mDecoder.GetFrameRate();

    // Auto-play on open
    mIsPlaying = true;
    mIsPaused = false;
    mShowTopBar = false;
    mShowUI = false;
    mShowSeekbar = true;
    mUIHideTime = SDL_GetTicks() + 5000;
    mShownGeneration = -1;
    mDecoder.SetPlaybackArmed(true);
    mDecoder.SetPaused(false);
    mDecoder.StartAudio();
    SetDimmingAllowed(false);
    WHBLogPrintf("[SYNC] AUTO-PLAY (%s) at %.2f s (FPS=%.2f)",
                 mDecoder.HasAudioOutput() ? "A-V" : "WALL-CLOCK", mDecoder.GetCurrentTime(), fps);

    Uint32 initEnd = SDL_GetTicks();
    WHBLogPrintf("[PERF] InitializeVideo: Total initialization took %u ms", initEnd - initStart);
}

#pragma once

#include "../Screen.hpp"
#include "../audio/AudioDecoder.hpp"
#include <string>
#include <SDL2/SDL.h>
#include <SDL2/SDL_mixer.h>

class AudioPlayerScreen : public Screen {
public:
    AudioPlayerScreen(const std::string& audioPath);
    ~AudioPlayerScreen();

    void Draw() override;
    bool Update(Input &input) override;

    bool ShouldClose() const { return mShouldClose; }

private:
    void ApplyTouch(Input &input);
    void ApplyPointer(Input &input);
    void DrawPlaybackControls();
    void InitializeAudio();

    // Format helpers
    bool IsWavFile()  const;
    bool IsOggFile()  const;
    bool IsFlacFile() const;
    bool UseFFmpeg()  const;

    std::string mAudioPath;

    Mix_Music* mMusic;

    AudioDecoder* mAudioDecoder;

    bool mShouldClose;
    bool mLoadError;
    bool mIsPlaying;
    bool mIsPaused;
    bool mInitialized;
    bool mSeekSupported;

    double mDuration;

    std::string mErrorMessage;
    int         mErrorCode;

    bool mPointerValid = false;
    int  mPointerX = 0;
    int  mPointerY = 0;
    int      mPointerHint = -1;
    uint32_t mPointerHintButton = 0;
};

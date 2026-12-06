#pragma once

#include <SDL2/SDL.h>
#include <SDL2/SDL_system.h>

#include <cstdio>
#include <deque>
#include <string>
#include <vector>

#include "../audio/AudioMixer.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavformat/avio.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#include <libavutil/buffer.h>
#include <libavutil/dict.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
}

class VideoDecoder {
public:
    enum class DecodeMode {
        Hardware = 0,
        HardwareNoBFrames = 1,
        Software = 2
    };

    enum class OutputFormat {
        Nv12 = 0,
        Rgba32 = 1
    };

    VideoDecoder();
    ~VideoDecoder();

    bool Open(const std::string& path);
    void Close();

    static bool HardwareDecodeAvailable();
    static bool HardwareCanDecode(AVCodecParameters* params);
    static const char* DecodeModeName(DecodeMode mode);
    static DecodeMode GetDecodeMode();
    static void SetDecodeMode(DecodeMode mode);

    bool Seek(double seconds);

    void SetOutputFormat(OutputFormat format) { mOutputFormat = format; }
    OutputFormat GetOutputFormat() const { return mOutputFormat; }

    bool IsFullRange709() const { return mFullRange709; }

    enum class Present {
        Showed,
        Waiting,
        End
    };
    Present PresentFrame(SDL_Texture* texture, double clock, bool first);

    double MasterClock();
    void StartWallClock(double pts);
    void SetPaused(bool paused);
    bool IsPaused() const { return mPaused; }

    int GetGeneration() { return SDL_AtomicGet(&mEpoch); }
    int TakeFramesDropped() {
        int dropped = SDL_AtomicGet(&mFramesDropped);
        SDL_AtomicSet(&mFramesDropped, 0);
        return dropped;
    }
    void SetCurrentTime(double time) { mCurrentTime = time; }

    int GetWidth() const { return mWidth; }
    int GetHeight() const { return mHeight; }
    double GetDuration() const { return mDuration; }
    double GetCurrentTime() const { return mCurrentTime; }
    double GetAudioTime() const { return mAudioTime; }
    double GetFrameRate() const;
    bool HasAudio() const { return mAudioStreamIndex >= 0; }
    bool HasAudioOutput() { return SDL_AtomicGet(&mAudioOutput) != 0; }
    bool HasVideo() const { return mVideoStreamIndex >= 0; }
    bool IsRawVideo() const { return mVideoCodecCtx && mVideoCodecCtx->codec_id == AV_CODEC_ID_RAWVIDEO; }
    bool IsHardwareDecoding() const { return mDecodeMode != DecodeMode::Software; }
    DecodeMode GetActiveDecodeMode() const { return mDecodeMode; }
    AVCodecID GetVideoCodecID() const { return mVideoCodecCtx ? mVideoCodecCtx->codec_id : AV_CODEC_ID_NONE; }
    const std::string& GetFailedCodecName() const { return mFailedCodecName; }

    void StartAudio();
    void StopAudio();
    void SetPlaybackArmed(bool armed);
    bool IsPlaybackArmed() { return SDL_AtomicGet(&mArmed) != 0; }

private:
    struct QueuedPacket {
        AVPacket* packet = nullptr;
        int epoch = 0;
        int cut = 0;
    };

    struct ReadyFrame {
        AVFrame* frame = nullptr;
        uint8_t* pixels = nullptr;
        size_t size = 0;
        int pitch = 0;
        double pts = 0.0;
        int epoch = 0;
    };

    struct FrameBuffer {
        uint8_t* data = nullptr;
        size_t size = 0;
    };

    int MaxReadyFrames() const {
        if (mWidth * mHeight <= 1280 * 720) {
            return 5;
        }
        return (IsHardwareDecoding() && GetFrameRate() > 31.0) ? 12 : 3;
    }

    static constexpr int kVideoQueuePackets = 240;
    static constexpr size_t kVideoQueueBytes = 8u << 20;
    static constexpr size_t kVideoQueueHardBytes = 24u << 20;
    static constexpr int kAudioQueuePackets = 512;
    static constexpr int kAudioLowWaterPackets = 48;
    static constexpr size_t kMaxBufferBytes = 40u << 20;
    static constexpr int kLateMs = 100;
    static constexpr int kLateTailMs = 200;
    static constexpr int kHardwareWatchdogPackets = 120;
    static constexpr Uint32 kQueueWaitMs = 40;
    static constexpr Uint32 kIdleDelayMs = 5;

    bool OpenVideoDecoder(DecodeMode mode);
    bool ReopenVideoDecoder();
    bool SyncSwsContext(int width, int height);
    static DecodeMode DemoteDecodeMode(DecodeMode mode);
    static void DemoteToNextMode();

    void DemuxLoop();
    void VideoLoop();
    void AudioLoop();
    static int DemuxThreadFunc(void* data);
    static int VideoThreadFunc(void* data);
    static int AudioThreadFunc(void* data);

    void PerformSeek();
    bool PopPacket(std::deque<QueuedPacket>& queue, QueuedPacket& out, bool isVideo);
    void FreeQueuedPackets();
    void ClearVideoPacketsLocked();
    void ClearReadyLocked();
    void ReleaseBoundFrames();
    bool HasReadyRoomLocked() const;
    bool HasVideoRoomLocked() const;
    bool WaitForReadyRoom(int epoch);
    AVFrame* AcquireFrame();
    void ReleaseFrame(AVFrame* frame);
    bool QueuePicture(AVFrame* frame, double pts, int epoch);
    bool TooLate(double pts);
    bool NextKeyframe(int epoch, int64_t& pts, bool& idr);
    double DueIn(int64_t pts) const;
    uint8_t* AcquireBuffer(size_t size);
    void ReleaseBuffer(uint8_t* data, size_t size);
    void FreeBuffersLocked();
    double FrameTime(const AVFrame* frame) const;
    void ReportFrameWorkerStats(bool finalReport);

    static int ReadPacket(void* opaque, uint8_t* buf, int buf_size);
    static int64_t SeekIO(void* opaque, int64_t offset, int whence);

    AVFormatContext* mFormatCtx;
    AVCodecContext* mVideoCodecCtx;
    AVCodecContext* mAudioCodecCtx;
    struct SwsContext* mSwsCtx;
    struct SwrContext* mSwrCtx;
    AVIOContext* mAvioCtx;

    DecodeMode mDecodeMode;
    AVDiscard mBaseSkipFrame;
    int mVideoPacketsDecoded;
    int mVideoPicturesDecoded;
    OutputFormat mOutputFormat;
    bool mFullRange709;

    int mVideoStreamIndex;
    int mAudioStreamIndex;
    int mWidth;
    int mHeight;
    double mDuration;
    double mCurrentTime;
    double mAudioTime;

    uint8_t* mBuffer;
    uint8_t* mAvioBuffer;
    int mSwsWidth;
    int mSwsHeight;

    SDL_mutex* mQueueMutex;
    SDL_cond* mQueueCond;
    std::deque<QueuedPacket> mVideoPackets;
    std::deque<QueuedPacket> mAudioPackets;
    std::deque<ReadyFrame> mReady;
    std::vector<AVFrame*> mSpareFrames;
    AVFrame* mBound[3];
    std::vector<FrameBuffer> mFreeBuffers;
    size_t mVideoQueuedBytes;
    size_t mReadyBytes;
    size_t mBufferBytes;
    bool mSeekRequest;
    double mSeekTarget;
    bool mSeekSync;

    SDL_Thread* mDemuxThread;
    SDL_Thread* mVideoThread;
    SDL_Thread* mAudioThread;
    SDL_atomic_t mRunning;
    SDL_atomic_t mArmed;
    SDL_atomic_t mEpoch;
    SDL_atomic_t mDemuxEof;
    SDL_atomic_t mVideoEof;
    SDL_atomic_t mAudioEof;
    SDL_atomic_t mAudioOutput;
    SDL_atomic_t mVideoCut;

    bool mPaused;
    SDL_atomic_t mFramesDropped;
    double mLastClock;
    double mWallBasePts;
    double mWallBaseTime;
    bool mWallRunning;
    double mClockNow;
    bool mClockRunning;
    int mDroppedInRow;
    double mCatchUpUntil;
    double mCost;
    double mCostSlow;
    int mCostCount;
    double mCredit;
    double mUnrefShare;
    double mUnrefSlow;
    int mUnrefCount;
    int mThinPackets;
    double mFps;
    int mLengthSize;
    bool mThin;
    bool mTailsOn;
    double mLead;
    bool mKeyframeSeen;

    Uint64 mStatWindowStart;
    Uint64 mStatDecodeUs;
    Uint64 mStatScaleUs;
    int mStatFrames;
    int mStatErrors;
    int mStatDropped;

    std::string mFailedCodecName;
    FILE* mFile;
};

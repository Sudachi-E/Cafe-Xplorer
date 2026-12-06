#include "VideoDecoder.hpp"

#include <whb/log.h>

#include <coreinit/cache.h>
#include <coreinit/thread.h>

#include <h264/decode.h>

#include <malloc.h>

#include <algorithm>
#include <cstdarg>
#include <cstring>
#include <utility>

static const char* const kHardwareDecoderName = "h264_wiiu";

static VideoDecoder::DecodeMode s_decodeMode = VideoDecoder::DecodeMode::Hardware;

static constexpr size_t kHardwareFrameAlignment = 1024;

static double NowSeconds() {
    return (double) SDL_GetPerformanceCounter() / (double) SDL_GetPerformanceFrequency();
}

static void SetThreadPriority(int priority) {
    OSSetThreadPriority(OSGetCurrentThread(), priority);
}

namespace {

char s_frameTag;

struct HardwareFrames {
    AVBufferPool* pool = nullptr;
    int size = 0;
};

HardwareFrames* GetHardwareFrames(AVCodecContext* ctx) {
    return static_cast<HardwareFrames*>(ctx->opaque);
}

SDL_mutex* s_refusedMutex = nullptr;
std::vector<void*> s_refused;
int s_refusedAllocated = 0;
int s_refusedCount = 0;
int s_attachedDecoders = 0;
constexpr size_t kMaxRefusedBytes = 24u << 20;
constexpr int kMaxRefusedTries = 12;

void FreeHardwareFrame(void* opaque, uint8_t* data) {
    free(data);
}

AVBufferRef* AllocHardwareFrame(int size) {
    void* p = nullptr;
    int refused = 0;

    for (int i = 0; i < kMaxRefusedTries; i++) {
        p = memalign(kHardwareFrameAlignment, size);
        if (!p) {
            std::vector<void*> letGo;
            SDL_LockMutex(s_refusedMutex);
            letGo.swap(s_refused);
            SDL_UnlockMutex(s_refusedMutex);
            for (void* q : letGo) {
                free(q);
            }
            if (letGo.empty()) {
                break;
            }
            p = memalign(kHardwareFrameAlignment, size);
            if (!p) {
                break;
            }
        }

        DCFlushRange(p, size);
        if (H264DECCheckMemSegmentation(p, size) == 0) {
            break;
        }
        refused++;
        if (i == kMaxRefusedTries - 1) {
            break;
        }
        SDL_LockMutex(s_refusedMutex);
        if (s_refused.size() * (size_t) size >= kMaxRefusedBytes) {
            free(s_refused.front());
            s_refused.erase(s_refused.begin());
        }
        s_refused.push_back(p);
        SDL_UnlockMutex(s_refusedMutex);
        p = nullptr;
    }

    bool say = false;
    int totalRefused = 0, totalFrames = 0;
    SDL_LockMutex(s_refusedMutex);
    s_refusedAllocated++;
    s_refusedCount += refused;
    totalRefused = s_refusedCount;
    totalFrames = s_refusedAllocated;
    say = refused && (s_refusedCount <= 8 || s_refusedCount % 25 == 0);
    SDL_UnlockMutex(s_refusedMutex);
    if (say) {
        WHBLogPrintf("VideoDecoder: decoder memory: %d block%s refused before one fit (%d refused of %d frames so far)",
                     refused, refused == 1 ? "" : "s", totalRefused, totalFrames);
    }

    if (!p) {
        return nullptr;
    }
    AVBufferRef* ref = av_buffer_create((uint8_t*) p, size, FreeHardwareFrame, nullptr, 0);
    if (!ref) {
        free(p);
    }
    return ref;
}

int GetHardwareFrame(AVCodecContext* ctx, AVFrame* frame, int flags) {
    HardwareFrames* frames = GetHardwareFrames(ctx);
    int pitch, rows, size;

    if (!frames || frame->format != AV_PIX_FMT_NV12 || frame->width <= 0 || frame->height <= 0 ||
        frame->width > 4096 || frame->height > 4096) {
        return avcodec_default_get_buffer2(ctx, frame, flags);
    }

    pitch = (frame->width + 255) & ~255;
    rows = (frame->height + 15) & ~15;
    size = pitch * rows * 3 / 2;

    if (size != frames->size) {
        av_buffer_pool_uninit(&frames->pool);
        frames->pool = av_buffer_pool_init(size, AllocHardwareFrame);
        frames->size = frames->pool ? size : 0;
    }
    if (!frames->pool || !(frame->buf[0] = av_buffer_pool_get(frames->pool))) {
        return AVERROR(ENOMEM);
    }

    frame->data[0] = frame->buf[0]->data;
    frame->data[1] = frame->data[0] + pitch * rows;
    frame->linesize[0] = frame->linesize[1] = pitch;
    frame->extended_data = frame->data;
    frame->opaque = &s_frameTag;
    return 0;
}

void AttachHardwareFrames(AVCodecContext* ctx) {
    if (!s_refusedMutex) {
        s_refusedMutex = SDL_CreateMutex();
    }
    SDL_LockMutex(s_refusedMutex);
    s_attachedDecoders++;
    SDL_UnlockMutex(s_refusedMutex);
    ctx->opaque = new HardwareFrames;
    ctx->get_buffer2 = GetHardwareFrame;
}

void DetachHardwareFrames(AVCodecContext* ctx) {
    if (!ctx || ctx->get_buffer2 != GetHardwareFrame) {
        return;
    }
    HardwareFrames* frames = GetHardwareFrames(ctx);
    ctx->get_buffer2 = avcodec_default_get_buffer2;
    ctx->opaque = nullptr;
    if (frames) {
        av_buffer_pool_uninit(&frames->pool);
        delete frames;
    }
    SDL_LockMutex(s_refusedMutex);
    if (--s_attachedDecoders <= 0) {
        for (void* p : s_refused) {
            free(p);
        }
        s_refused.clear();
        s_attachedDecoders = 0;
    }
    SDL_UnlockMutex(s_refusedMutex);
}

struct YuvTables {
    int y[256];
    int crToR[256];
    int cbToB[256];
    int crToG[256];
    int cbToG[256];
};

YuvTables s_limitedTables;
YuvTables s_fullTables;
bool s_yuvTablesReady = false;

void BuildYuvTables() {
    if (s_yuvTablesReady) {
        return;
    }
    s_yuvTablesReady = true;

    for (int i = 0; i < 256; i++) {
        int c = i - 128;

        // Limited range
        int luma = (int) ((i - 16) * 1.164383 * 1024.0 + 0.5);
        if (luma < 0) {
            luma = 0;
        } else if (luma > 255 * 1024) {
            luma = 255 * 1024;
        }
        s_limitedTables.y[i] = luma;
        s_limitedTables.crToR[i] = (int) (1.596027 * c * 1024.0);
        s_limitedTables.cbToB[i] = (int) (2.017232 * c * 1024.0);
        s_limitedTables.crToG[i] = (int) (-0.812968 * c * 1024.0);
        s_limitedTables.cbToG[i] = (int) (-0.391762 * c * 1024.0);

        // Full range
        s_fullTables.y[i] = i * 1024;
        s_fullTables.crToR[i] = (int) (1.402 * c * 1024.0);
        s_fullTables.cbToB[i] = (int) (1.772 * c * 1024.0);
        s_fullTables.crToG[i] = (int) (-0.714136 * c * 1024.0);
        s_fullTables.cbToG[i] = (int) (-0.344136 * c * 1024.0);
    }
}

inline uint32_t PackRgba(int luma, int rAdd, int gAdd, int bAdd) {
    int r = luma + rAdd;
    int g = luma + gAdd;
    int b = luma + bAdd;

    r = r < 0 ? 0 : (r > 261120 ? 255 : r >> 10);
    g = g < 0 ? 0 : (g > 261120 ? 255 : g >> 10);
    b = b < 0 ? 0 : (b > 261120 ? 255 : b >> 10);

    return ((uint32_t) r << 24) | ((uint32_t) g << 16) | ((uint32_t) b << 8) | 0xffu;
}

void ConvertNv12ToRgba(const AVFrame* frame, uint8_t* dst, int dstPitch, bool fullRange) {
    BuildYuvTables();

    const YuvTables& tables = fullRange ? s_fullTables : s_limitedTables;
    const int width = frame->width & ~1;
    const int height = frame->height;
    int y = 0;

    for (; y + 1 < height; y += 2) {
        const uint8_t* top = frame->data[0] + (size_t) y * frame->linesize[0];
        const uint8_t* bottom = top + frame->linesize[0];
        const uint8_t* uv = frame->data[1] + (size_t) (y >> 1) * frame->linesize[1];
        uint32_t* outTop = (uint32_t*) (dst + (size_t) y * dstPitch);
        uint32_t* outBottom = (uint32_t*) (dst + (size_t) (y + 1) * dstPitch);

        for (int x = 0; x < width; x += 2) {
            int cb = uv[x];
            int cr = uv[x + 1];
            int rAdd = tables.crToR[cr];
            int bAdd = tables.cbToB[cb];
            int gAdd = tables.crToG[cr] + tables.cbToG[cb];

            outTop[x] = PackRgba(tables.y[top[x]], rAdd, gAdd, bAdd);
            outTop[x + 1] = PackRgba(tables.y[top[x + 1]], rAdd, gAdd, bAdd);
            outBottom[x] = PackRgba(tables.y[bottom[x]], rAdd, gAdd, bAdd);
            outBottom[x + 1] = PackRgba(tables.y[bottom[x + 1]], rAdd, gAdd, bAdd);
        }
    }

    if (y < height) {
        const uint8_t* row = frame->data[0] + (size_t) y * frame->linesize[0];
        const uint8_t* uv = frame->data[1] + (size_t) (y >> 1) * frame->linesize[1];
        uint32_t* out = (uint32_t*) (dst + (size_t) y * dstPitch);

        for (int x = 0; x < width; x += 2) {
            int cb = uv[x];
            int cr = uv[x + 1];
            int rAdd = tables.crToR[cr];
            int bAdd = tables.cbToB[cb];
            int gAdd = tables.crToG[cr] + tables.cbToG[cb];

            out[x] = PackRgba(tables.y[row[x]], rAdd, gAdd, bAdd);
            out[x + 1] = PackRgba(tables.y[row[x + 1]], rAdd, gAdd, bAdd);
        }
    }
}

template <class F>
bool EachNal(const AVPacket* p, int lengthSize, F f) {
    const uint8_t* d = p->data;
    const uint8_t* end = d + p->size;
    if (lengthSize > 0) {
        while (end - d > lengthSize) {
            uint32_t n = 0;
            for (int i = 0; i < lengthSize; i++) n = n << 8 | d[i];
            d += lengthSize;
            if (n == 0 || n > (uint32_t) (end - d) || !f(d[0])) return false;
            d += n;
        }
    } else {
        for (; end - d > 3; d++) {
            if (d[0] == 0 && d[1] == 0 && d[2] == 1) {
                if (!f(d[3])) return false;
                d += 2;
            }
        }
    }
    return true;
}

bool UnreferencedPicture(const AVPacket* p, int lengthSize) {
    bool slice = false;
    return EachNal(p, lengthSize, [&](uint8_t header) {
        const int type = header & 0x1f;
        if (type == 1 || type == 5) slice = true;
        return !(type == 5 || type == 7 || type == 8 || (type == 1 && header >> 5));
    }) && slice;
}

bool IdrPicture(const AVPacket* p, int lengthSize) {
    bool idr = false;
    EachNal(p, lengthSize, [&](uint8_t header) { return !(idr = (header & 0x1f) == 5); });
    return idr;
}

}

VideoDecoder::VideoDecoder()
    : mFormatCtx(nullptr), mVideoCodecCtx(nullptr), mAudioCodecCtx(nullptr),
      mSwsCtx(nullptr), mSwrCtx(nullptr), mAvioCtx(nullptr),
      mDecodeMode(DecodeMode::Software), mBaseSkipFrame(AVDISCARD_DEFAULT),
      mVideoPacketsDecoded(0), mVideoPicturesDecoded(0),
      mOutputFormat(OutputFormat::Rgba32),
      mFullRange709(false),
      mVideoStreamIndex(-1), mAudioStreamIndex(-1),
      mWidth(0), mHeight(0), mDuration(0.0), mCurrentTime(0.0), mAudioTime(0.0),
      mBuffer(nullptr), mAvioBuffer(nullptr), mSwsWidth(0), mSwsHeight(0),
      mQueueMutex(nullptr), mQueueCond(nullptr),
      mVideoQueuedBytes(0), mReadyBytes(0), mBufferBytes(0),
      mSeekRequest(false), mSeekTarget(0.0), mSeekSync(false),
      mDemuxThread(nullptr), mVideoThread(nullptr), mAudioThread(nullptr),
      mPaused(false), mLastClock(0.0), mWallBasePts(0.0), mWallBaseTime(0.0),
      mWallRunning(false), mClockNow(0.0), mClockRunning(false),
      mDroppedInRow(0), mCatchUpUntil(0.0),
      mCost(0.0), mCostSlow(0.0), mCostCount(0), mCredit(0.0),
      mUnrefShare(-1.0), mUnrefSlow(0.0), mUnrefCount(0), mThinPackets(0),
      mFps(0.0), mLengthSize(0), mThin(false), mTailsOn(false), mLead(0.0),
      mKeyframeSeen(false),
      mStatWindowStart(0), mStatDecodeUs(0), mStatScaleUs(0), mStatFrames(0),
      mStatErrors(0), mStatDropped(0), mFile(nullptr) {
    mBound[0] = mBound[1] = mBound[2] = nullptr;
    mQueueMutex = SDL_CreateMutex();
    mQueueCond = SDL_CreateCond();
    SDL_AtomicSet(&mRunning, 0);
    SDL_AtomicSet(&mArmed, 0);
    SDL_AtomicSet(&mEpoch, 0);
    SDL_AtomicSet(&mDemuxEof, 0);
    SDL_AtomicSet(&mVideoEof, 0);
    SDL_AtomicSet(&mAudioEof, 0);
    SDL_AtomicSet(&mAudioOutput, 0);
    SDL_AtomicSet(&mFramesDropped, 0);
    SDL_AtomicSet(&mVideoCut, 0);
}

VideoDecoder::~VideoDecoder() {
    Close();
    if (mQueueCond) {
        SDL_DestroyCond(mQueueCond);
        mQueueCond = nullptr;
    }
    if (mQueueMutex) {
        SDL_DestroyMutex(mQueueMutex);
        mQueueMutex = nullptr;
    }
}

int VideoDecoder::ReadPacket(void* opaque, uint8_t* buf, int buf_size) {
    FILE* file = static_cast<FILE*>(opaque);
    return fread(buf, 1, buf_size, file);
}

int64_t VideoDecoder::SeekIO(void* opaque, int64_t offset, int whence) {
    FILE* file = static_cast<FILE*>(opaque);

    if (whence == AVSEEK_SIZE) {
        long pos = ftell(file);
        fseek(file, 0, SEEK_END);
        long size = ftell(file);
        fseek(file, pos, SEEK_SET);
        return size;
    }

    if (fseek(file, offset, whence) != 0) {
        return -1;
    }

    return ftell(file);
}

bool VideoDecoder::HardwareDecodeAvailable() {
    static int available = -1;
    if (available < 0) {
        const AVCodec* codec = avcodec_find_decoder_by_name(kHardwareDecoderName);
        available = codec ? 1 : 0;
        WHBLogPrintf("VideoDecoder: hardware H.264 decoder (%s) %s", kHardwareDecoderName,
                     available ? "available" : "NOT in this FFmpeg build");
    }
    return available != 0;
}

bool VideoDecoder::HardwareCanDecode(AVCodecParameters* params) {
    if (!params || params->codec_id != AV_CODEC_ID_H264) {
        return false;
    }

    if (params->width <= 0 || params->width > 1920 ||
        params->height <= 0 || params->height > 1088) {
        return false;
    }
    if (params->format == AV_PIX_FMT_YUV420P10LE ||
        params->profile == FF_PROFILE_H264_HIGH_10 ||
        params->profile == FF_PROFILE_H264_HIGH_422 ||
        params->profile == FF_PROFILE_H264_HIGH_444_PREDICTIVE) {
        return false;
    }
    return true;
}

const char* VideoDecoder::DecodeModeName(DecodeMode mode) {
    switch (mode) {
        case DecodeMode::Hardware:          return kHardwareDecoderName;
        case DecodeMode::HardwareNoBFrames: return "h264_wiiu (no B-frames)";
        case DecodeMode::Software:          return "software h264";
    }
    return "unknown";
}

VideoDecoder::DecodeMode VideoDecoder::GetDecodeMode() {
    return s_decodeMode;
}

void VideoDecoder::SetDecodeMode(DecodeMode mode) {
    s_decodeMode = mode;
}

VideoDecoder::DecodeMode VideoDecoder::DemoteDecodeMode(DecodeMode mode) {
    DecodeMode next = mode;
    if (next == DecodeMode::Hardware) {
        next = DecodeMode::HardwareNoBFrames;
    } else if (next == DecodeMode::HardwareNoBFrames) {
        next = DecodeMode::Software;
    }
    return next;
}

void VideoDecoder::DemoteToNextMode() {
    DecodeMode current = s_decodeMode;
    DecodeMode next = DemoteDecodeMode(current);
    if (next == current) {
        return;
    }
    s_decodeMode = next;
    WHBLogPrintf("VideoDecoder: falling back to %s", DecodeModeName(next));
}

bool VideoDecoder::OpenVideoDecoder(DecodeMode mode) {
    AVCodecParameters* codecParams = mFormatCtx->streams[mVideoStreamIndex]->codecpar;
    const AVCodec* codec = nullptr;
    bool hardware = false;

    if (mode != DecodeMode::Software && HardwareCanDecode(codecParams) && HardwareDecodeAvailable()) {
        codec = avcodec_find_decoder_by_name(kHardwareDecoderName);
        hardware = codec != nullptr;
    }

    if (!codec) {
        if (codecParams->codec_id == AV_CODEC_ID_H264) {
            codec = avcodec_find_decoder_by_name("h264");
        } else {
            codec = avcodec_find_decoder(codecParams->codec_id);
        }
    }

    if (!codec) {
        WHBLogPrintf("VideoDecoder::OpenVideoDecoder: no decoder for %s",
                     avcodec_get_name(codecParams->codec_id));
        return false;
    }

    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    if (!ctx) {
        WHBLogPrintf("VideoDecoder::OpenVideoDecoder: could not allocate the codec context");
        return false;
    }

    if (avcodec_parameters_to_context(ctx, codecParams) < 0) {
        WHBLogPrintf("VideoDecoder::OpenVideoDecoder: could not copy the codec parameters");
        avcodec_free_context(&ctx);
        return false;
    }

    ctx->pkt_timebase = mFormatCtx->streams[mVideoStreamIndex]->time_base;

    if (hardware) {
        AttachHardwareFrames(ctx);

        if (mode == DecodeMode::HardwareNoBFrames) {
            ctx->skip_frame = AVDISCARD_NONREF;
        }
    } else {

        ctx->thread_count = 3;
        ctx->thread_type = FF_THREAD_SLICE;
        if (codecParams->codec_id == AV_CODEC_ID_H264) {
            ctx->flags2 |= AV_CODEC_FLAG2_FAST;
            ctx->skip_loop_filter = AVDISCARD_NONREF;
        }
    }

    if (avcodec_open2(ctx, codec, nullptr) < 0) {
        WHBLogPrintf("VideoDecoder::OpenVideoDecoder: could not open %s", codec->name);
        DetachHardwareFrames(ctx);
        avcodec_free_context(&ctx);
        return false;
    }

    mVideoCodecCtx = ctx;
    mDecodeMode = hardware ? mode : DecodeMode::Software;
    mBaseSkipFrame = ctx->skip_frame;
    mVideoPacketsDecoded = 0;
    mVideoPicturesDecoded = 0;

    WHBLogPrintf("VideoDecoder::OpenVideoDecoder: %s (%s)", codec->name,
                 DecodeModeName(mDecodeMode));
    return true;
}

bool VideoDecoder::ReopenVideoDecoder() {
    if (mVideoStreamIndex < 0) {
        return false;
    }

    DemoteToNextMode();

    if (mVideoCodecCtx) {
        DetachHardwareFrames(mVideoCodecCtx);
        avcodec_free_context(&mVideoCodecCtx);
        mVideoCodecCtx = nullptr;
    }

    if (!OpenVideoDecoder(s_decodeMode)) {
        mDecodeMode = DecodeMode::Software;
        return false;
    }

    SDL_AtomicAdd(&mEpoch, 1);
    return true;
}

bool VideoDecoder::SyncSwsContext(int width, int height) {
    if (!mVideoCodecCtx || width <= 0 || height <= 0) {
        return false;
    }

    if (mSwsCtx && mSwsWidth == width && mSwsHeight == height) {
        mWidth = width;
        mHeight = height;
        return true;
    }

    int swsFlags = SWS_FAST_BILINEAR;
    if (mVideoCodecCtx->codec_id == AV_CODEC_ID_RAWVIDEO) {
        swsFlags = SWS_POINT;
    } else if (mVideoCodecCtx->width == width && mVideoCodecCtx->height == height) {
        swsFlags = SWS_POINT;  // only used for colour conversion
    }

    if (mSwsCtx) {
        sws_freeContext(mSwsCtx);
        mSwsCtx = nullptr;
    }

    mSwsCtx = sws_getContext(width, height, mVideoCodecCtx->pix_fmt,
                             width, height, AV_PIX_FMT_RGBA,
                             swsFlags, nullptr, nullptr, nullptr);
    if (!mSwsCtx) {
        WHBLogPrintf("VideoDecoder: could not create the scaler for %dx%d", width, height);
        return false;
    }

    int srcRange = 0;
    int dstRange = 1;
    if (mVideoCodecCtx->pix_fmt == AV_PIX_FMT_YUVJ420P ||
        mVideoCodecCtx->pix_fmt == AV_PIX_FMT_YUVJ422P ||
        mVideoCodecCtx->pix_fmt == AV_PIX_FMT_YUVJ444P ||
        mVideoCodecCtx->pix_fmt == AV_PIX_FMT_YUVJ440P) {
        srcRange = 1;
    }

    int *inv_table, *table;
    int brightness, contrast, saturation;
    sws_getColorspaceDetails(mSwsCtx, &inv_table, &srcRange, &table, &dstRange,
                             &brightness, &contrast, &saturation);
    sws_setColorspaceDetails(mSwsCtx, inv_table, srcRange, table, dstRange,
                             brightness, contrast, saturation);

    mSwsWidth = width;
    mSwsHeight = height;
    mWidth = width;
    mHeight = height;
    return true;
}

static void LogFFmpeg(void* avcl, int level, const char* fmt, va_list vl) {
    if (level > AV_LOG_WARNING) {
        return;
    }
    char line[512];
    vsnprintf(line, sizeof(line), fmt, vl);
    WHBLogPrintf("[FFmpeg] %s", line);
}

bool VideoDecoder::Open(const std::string& path) {
    WHBLogPrintf("VideoDecoder::Open: %s", path.c_str());

    static bool ffmpegLogRedirected = false;
    if (!ffmpegLogRedirected) {
        ffmpegLogRedirected = true;
        av_log_set_callback(LogFFmpeg);
    }

    mFormatCtx = nullptr;

    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "probesize", "10000000", 0);
    av_dict_set(&opts, "analyzeduration", "10000000", 0);

    int ret = avformat_open_input(&mFormatCtx, path.c_str(), nullptr, &opts);
    av_dict_free(&opts);

    if (ret != 0) {
        char errbuf[128];
        av_strerror(ret, errbuf, sizeof(errbuf));
        WHBLogPrintf("VideoDecoder::Open: direct open failed (%d: %s), trying an audio hint", ret, errbuf);

        const AVInputFormat* hint = av_find_input_format("mp3");
        if (!hint) {
            hint = av_find_input_format("mpegaudio");
        }
        if (!hint) {
            hint = av_find_input_format("mp2");
        }

        if (hint) {
            mFormatCtx = nullptr;
            ret = avformat_open_input(&mFormatCtx, path.c_str(), const_cast<AVInputFormat*>(hint), nullptr);
            if (ret != 0) {
                av_strerror(ret, errbuf, sizeof(errbuf));
                WHBLogPrintf("VideoDecoder::Open: format hint failed (%d: %s)", ret, errbuf);
            }
        }

        if (ret != 0) {

            mFile = fopen(path.c_str(), "rb");
            if (!mFile) {
                WHBLogPrintf("VideoDecoder::Open: FAILED - fopen returned NULL");
                mWidth = -999;
                mHeight = 1;
                return false;
            }

            const int avio_buffer_size = 32768;
            mAvioBuffer = (uint8_t*) av_malloc(avio_buffer_size);
            if (!mAvioBuffer) {
                fclose(mFile);
                mFile = nullptr;
                mWidth = -998;
                mHeight = 1;
                return false;
            }

            mAvioCtx = avio_alloc_context(mAvioBuffer, avio_buffer_size, 0, mFile,
                                          &VideoDecoder::ReadPacket, nullptr, &VideoDecoder::SeekIO);
            if (!mAvioCtx) {
                av_free(mAvioBuffer);
                mAvioBuffer = nullptr;
                fclose(mFile);
                mFile = nullptr;
                mWidth = -997;
                mHeight = 1;
                return false;
            }

            mFormatCtx = avformat_alloc_context();
            if (!mFormatCtx) {
                mWidth = -996;
                mHeight = 1;
                Close();
                return false;
            }

            mFormatCtx->pb = mAvioCtx;

            ret = avformat_open_input(&mFormatCtx, nullptr, nullptr, nullptr);
            if (ret != 0) {
                char errbuf[128];
                av_strerror(ret, errbuf, sizeof(errbuf));
                WHBLogPrintf("VideoDecoder::Open: FAILED - avformat_open_input returned %d: %s", ret, errbuf);
                mWidth = ret;
                mHeight = 1;
                Close();
                return false;
            }
        }
    }

    if (avformat_find_stream_info(mFormatCtx, nullptr) < 0) {
        WHBLogPrintf("VideoDecoder::Open: FAILED - no stream information");
        mWidth = -2;
        mHeight = 2;
        Close();
        return false;
    }

    for (unsigned i = 0; i < mFormatCtx->nb_streams; i++) {
        AVMediaType type = mFormatCtx->streams[i]->codecpar->codec_type;
        if (type == AVMEDIA_TYPE_VIDEO && mVideoStreamIndex < 0) {
            mVideoStreamIndex = (int) i;
        }
        if (type == AVMEDIA_TYPE_AUDIO && mAudioStreamIndex < 0) {
            mAudioStreamIndex = (int) i;
        }
    }

    if (mVideoStreamIndex < 0 && mAudioStreamIndex < 0) {
        WHBLogPrintf("VideoDecoder::Open: FAILED - no audio or video stream");
        mWidth = -3;
        mHeight = 3;
        Close();
        return false;
    }

    if (mVideoStreamIndex >= 0) {
        AVCodecParameters* codecParams = mFormatCtx->streams[mVideoStreamIndex]->codecpar;
        WHBLogPrintf("VideoDecoder::Open: video %s %dx%d", avcodec_get_name(codecParams->codec_id),
                     codecParams->width, codecParams->height);

        DecodeMode wanted = s_decodeMode;
        if (wanted != DecodeMode::Software && !(HardwareCanDecode(codecParams) && HardwareDecodeAvailable())) {
            WHBLogPrintf("VideoDecoder::Open: not for the Wii U's decoder (H.264, up to 1920x1088, 8-bit 4:2:0); decoding on the CPU");
            wanted = DecodeMode::Software;
        }

        if (!OpenVideoDecoder(wanted)) {
            for (DecodeMode mode = DemoteDecodeMode(wanted); mode != wanted; mode = DemoteDecodeMode(mode)) {
                WHBLogPrintf("VideoDecoder::Open: %s did not work out, trying %s",
                             DecodeModeName(wanted), DecodeModeName(mode));
                if (OpenVideoDecoder(mode)) {
                    s_decodeMode = mode;
                    break;
                }
                if (mode == DecodeMode::Software) {
                    break;
                }
            }
        }

        if (!mVideoCodecCtx) {
            WHBLogPrintf("VideoDecoder::Open: FAILED - no decoder for %s",
                         avcodec_get_name(codecParams->codec_id));
            mWidth = (int) codecParams->codec_id;
            mHeight = 4;
            mFailedCodecName = avcodec_get_name(codecParams->codec_id);
            Close();
            return false;
        }

        mWidth = mVideoCodecCtx->width;
        mHeight = mVideoCodecCtx->height;
        WHBLogPrintf("VideoDecoder::Open: %dx%d, %s, %s", mWidth, mHeight,
                     av_get_pix_fmt_name(mVideoCodecCtx->pix_fmt), DecodeModeName(mDecodeMode));
    } else {
        mWidth = 1;
        mHeight = 1;
    }

    if (mAudioStreamIndex >= 0) {
        AVCodecParameters* audioCodecParams = mFormatCtx->streams[mAudioStreamIndex]->codecpar;
        const AVCodec* audioCodec = avcodec_find_decoder(audioCodecParams->codec_id);
        if (!audioCodec) {
            audioCodec = avcodec_find_decoder_by_name("mp3float");
        }

        if (audioCodec) {
            mAudioCodecCtx = avcodec_alloc_context3(audioCodec);
            if (!mAudioCodecCtx ||
                avcodec_parameters_to_context(mAudioCodecCtx, audioCodecParams) < 0 ||
                avcodec_open2(mAudioCodecCtx, audioCodec, nullptr) < 0) {
                WHBLogPrintf("VideoDecoder::Open: WARNING - no audio decoder, playing silent");
                if (mAudioCodecCtx) {
                    avcodec_free_context(&mAudioCodecCtx);
                }
                mAudioStreamIndex = -1;
            } else {
                WHBLogPrintf("VideoDecoder::Open: audio %s, %d Hz, %d channels", audioCodec->name,
                             mAudioCodecCtx->sample_rate, mAudioCodecCtx->channels);

                if (!mAudioCodecCtx->channel_layout) {
                    mAudioCodecCtx->channel_layout =
                        av_get_default_channel_layout(mAudioCodecCtx->channels);
                }

                mSwrCtx = swr_alloc();
                if (mSwrCtx) {
                    av_opt_set_int(mSwrCtx, "in_channel_layout", mAudioCodecCtx->channel_layout, 0);
                    av_opt_set_int(mSwrCtx, "out_channel_layout", AV_CH_LAYOUT_STEREO, 0);
                    av_opt_set_int(mSwrCtx, "in_sample_rate", mAudioCodecCtx->sample_rate, 0);
                    av_opt_set_int(mSwrCtx, "out_sample_rate", audio::RATE, 0);
                    av_opt_set_sample_fmt(mSwrCtx, "in_sample_fmt", mAudioCodecCtx->sample_fmt, 0);
                    av_opt_set_sample_fmt(mSwrCtx, "out_sample_fmt", AV_SAMPLE_FMT_S16, 0);

                    if (swr_init(mSwrCtx) < 0) {
                        WHBLogPrintf("VideoDecoder::Open: WARNING - could not set up the resampler");
                        swr_free(&mSwrCtx);
                        mSwrCtx = nullptr;
                        mAudioStreamIndex = -1;
                    }
                } else {
                    mAudioStreamIndex = -1;
                }
            }
        } else {
            WHBLogPrintf("VideoDecoder::Open: WARNING - no audio decoder for %s, playing silent",
                         avcodec_get_name(audioCodecParams->codec_id));
            mAudioStreamIndex = -1;
        }
    }

    if (mFormatCtx->duration != AV_NOPTS_VALUE) {
        mDuration = mFormatCtx->duration / (double) AV_TIME_BASE;
    }

    SDL_AtomicSet(&mEpoch, 1);
    SDL_AtomicSet(&mRunning, 1);
    SDL_AtomicSet(&mArmed, 0);
    SDL_AtomicSet(&mDemuxEof, 0);
    SDL_AtomicSet(&mVideoEof, 0);
    SDL_AtomicSet(&mAudioEof, 0);
    SDL_AtomicSet(&mVideoCut, 0);
    mPaused = false;
    mWallRunning = false;
    mLastClock = 0.0;
    mClockNow = 0.0;
    mClockRunning = false;
    SDL_AtomicSet(&mFramesDropped, 0);

    mDemuxThread = SDL_CreateThread(DemuxThreadFunc, "Demux", this);
    if (!mDemuxThread) {
        WHBLogPrintf("VideoDecoder::Open: WARNING - could not start the demuxer thread");
    }

    if (mVideoStreamIndex >= 0) {
        mVideoThread = SDL_CreateThread(VideoThreadFunc, "VideoDecode", this);
        if (!mVideoThread) {
            WHBLogPrintf("VideoDecoder::Open: WARNING - could not start the video thread");
        }
    }

    if (mAudioStreamIndex >= 0) {
        mAudioThread = SDL_CreateThread(AudioThreadFunc, "AudioDecode", this);
        if (!mAudioThread) {
            WHBLogPrintf("VideoDecoder::Open: WARNING - could not start the audio thread");
        }
    }

    WHBLogPrintf("VideoDecoder::Open: ready, %.2f s", mDuration);
    return true;
}

void VideoDecoder::Close() {
    if (mQueueMutex) {
        SDL_LockMutex(mQueueMutex);
        SDL_AtomicSet(&mRunning, 0);
        SDL_CondBroadcast(mQueueCond);
        SDL_UnlockMutex(mQueueMutex);
    }

    StopAudio();

    if (mDemuxThread) {
        SDL_WaitThread(mDemuxThread, nullptr);
        mDemuxThread = nullptr;
    }
    if (mVideoThread) {
        SDL_WaitThread(mVideoThread, nullptr);
        mVideoThread = nullptr;
    }
    if (mAudioThread) {
        SDL_WaitThread(mAudioThread, nullptr);
        mAudioThread = nullptr;
    }

    audio::shutdown();

    ReleaseBoundFrames();

    if (mQueueMutex) {
        SDL_LockMutex(mQueueMutex);
        FreeQueuedPackets();
        ClearReadyLocked();
        FreeBuffersLocked();
        SDL_UnlockMutex(mQueueMutex);
    }

    if (mSwsCtx) {
        sws_freeContext(mSwsCtx);
        mSwsCtx = nullptr;
    }
    mSwsWidth = 0;
    mSwsHeight = 0;

    if (mSwrCtx) {
        swr_free(&mSwrCtx);
        mSwrCtx = nullptr;
    }

    if (mBuffer) {
        av_free(mBuffer);
        mBuffer = nullptr;
    }

    if (mVideoCodecCtx) {
        DetachHardwareFrames(mVideoCodecCtx);
        avcodec_free_context(&mVideoCodecCtx);
        mVideoCodecCtx = nullptr;
    }

    if (mAudioCodecCtx) {
        avcodec_free_context(&mAudioCodecCtx);
        mAudioCodecCtx = nullptr;
    }

    if (mFormatCtx) {
        avformat_close_input(&mFormatCtx);
        mFormatCtx = nullptr;
    }

    if (mAvioCtx) {
        av_freep(&mAvioCtx->buffer);
        avio_context_free(&mAvioCtx);
        mAvioCtx = nullptr;
    }

    if (mFile) {
        fclose(mFile);
        mFile = nullptr;
    }
    mAvioBuffer = nullptr;

    SDL_AtomicSet(&mRunning, 0);
    SDL_AtomicSet(&mArmed, 0);
    SDL_AtomicSet(&mEpoch, 0);
    SDL_AtomicSet(&mDemuxEof, 0);
    SDL_AtomicSet(&mVideoEof, 0);
    SDL_AtomicSet(&mAudioEof, 0);
    SDL_AtomicSet(&mVideoCut, 0);

    mVideoStreamIndex = -1;
    mAudioStreamIndex = -1;
    mDecodeMode = DecodeMode::Software;
    mBaseSkipFrame = AVDISCARD_DEFAULT;
    mVideoPacketsDecoded = 0;
    mVideoPicturesDecoded = 0;
    mWidth = 0;
    mHeight = 0;
    mDuration = 0.0;
    mCurrentTime = 0.0;
    mAudioTime = 0.0;
    mSeekRequest = false;
    mSeekTarget = 0.0;
    mSeekSync = false;
    mPaused = false;
    mWallRunning = false;
    mLastClock = 0.0;
    mClockNow = 0.0;
    mClockRunning = false;
    mDroppedInRow = 0;
    mCatchUpUntil = 0.0;
    mStatWindowStart = 0;
    mStatDecodeUs = 0;
    mStatScaleUs = 0;
    mStatFrames = 0;
    mStatDropped = 0;
}

bool VideoDecoder::Seek(double seconds) {
    if (!mFormatCtx || (mVideoStreamIndex < 0 && mAudioStreamIndex < 0)) {
        return false;
    }

    if (seconds < 0.0) {
        seconds = 0.0;
    }
    if (mDuration > 0.0 && seconds > mDuration) {
        seconds = mDuration;
    }

    int epoch = SDL_AtomicGet(&mEpoch) + 1;

    SDL_LockMutex(mQueueMutex);
    SDL_AtomicSet(&mEpoch, epoch);
    mSeekTarget = seconds;
    mSeekRequest = true;
    FreeQueuedPackets();
    ClearReadyLocked();
    SDL_CondBroadcast(mQueueCond);
    SDL_UnlockMutex(mQueueMutex);

    SDL_AtomicSet(&mDemuxEof, 0);
    SDL_AtomicSet(&mVideoEof, 0);
    SDL_AtomicSet(&mAudioEof, 0);
    SDL_AtomicAdd(&mVideoCut, 1);
    SDL_AtomicSet(&mFramesDropped, 0);

    audio::stream_reset((uint32_t) epoch);
    mSeekSync = true;
    if (SDL_AtomicGet(&mAudioOutput) && !mPaused) {
        audio::stream_pause(true);
    }

    mCurrentTime = seconds;
    mAudioTime = seconds;
    mLastClock = seconds;
    mWallRunning = false;

    WHBLogPrintf("VideoDecoder::Seek: %.3f s", seconds);
    return true;
}

void VideoDecoder::ClearVideoPacketsLocked() {
    for (QueuedPacket& qp : mVideoPackets) {
        av_packet_free(&qp.packet);
    }
    mVideoPackets.clear();
    mVideoQueuedBytes = 0;
}

void VideoDecoder::FreeQueuedPackets() {
    ClearVideoPacketsLocked();

    for (QueuedPacket& qp : mAudioPackets) {
        av_packet_free(&qp.packet);
    }
    mAudioPackets.clear();
}

void VideoDecoder::ClearReadyLocked() {
    for (ReadyFrame& frame : mReady) {
        if (frame.frame) {
            av_frame_unref(frame.frame);
            if (mSpareFrames.size() < 16) {
                mSpareFrames.push_back(frame.frame);
            } else {
                av_frame_free(&frame.frame);
            }
        }
        if (frame.pixels) {
            mFreeBuffers.push_back({frame.pixels, frame.size});
        }
    }
    mReady.clear();
    mReadyBytes = 0;
}

void VideoDecoder::FreeBuffersLocked() {
    for (FrameBuffer& buffer : mFreeBuffers) {
        av_free(buffer.data);
    }
    mFreeBuffers.clear();
    mBufferBytes = 0;

    for (AVFrame* frame : mSpareFrames) {
        av_frame_free(&frame);
    }
    mSpareFrames.clear();
}

void VideoDecoder::ReleaseBoundFrames() {
    for (int i = 0; i < 3; i++) {
        if (mBound[i]) {
            av_frame_unref(mBound[i]);
            av_frame_free(&mBound[i]);
        }
    }
}

bool VideoDecoder::HasReadyRoomLocked() const {
    if ((int) mReady.size() >= MaxReadyFrames()) {
        return false;
    }
    if (mOutputFormat == OutputFormat::Nv12) {
        return true;
    }
    size_t pictureBytes = (size_t) mWidth * (size_t) mHeight * 4;
    return mReadyBytes + pictureBytes <= kMaxBufferBytes;
}

bool VideoDecoder::HasVideoRoomLocked() const {
    return mVideoPackets.size() < (size_t) kVideoQueuePackets && mVideoQueuedBytes < kVideoQueueBytes;
}

AVFrame* VideoDecoder::AcquireFrame() {
    AVFrame* frame = nullptr;
    SDL_LockMutex(mQueueMutex);
    if (!mSpareFrames.empty()) {
        frame = mSpareFrames.back();
        mSpareFrames.pop_back();
    }
    SDL_UnlockMutex(mQueueMutex);
    if (!frame) {
        frame = av_frame_alloc();
    }
    return frame;
}

void VideoDecoder::ReleaseFrame(AVFrame* frame) {
    if (!frame) {
        return;
    }
    av_frame_unref(frame);
    if (mSpareFrames.size() < 16) {
        mSpareFrames.push_back(frame);
    } else {
        av_frame_free(&frame);
    }
}

uint8_t* VideoDecoder::AcquireBuffer(size_t size) {
    if (size == 0) {
        return nullptr;
    }

    SDL_LockMutex(mQueueMutex);
    uint8_t* data = nullptr;
    for (size_t i = 0; i < mFreeBuffers.size(); i++) {
        if (mFreeBuffers[i].size == size) {
            data = mFreeBuffers[i].data;
            mFreeBuffers.erase(mFreeBuffers.begin() + i);
            break;
        }
    }
    if (!data && mBufferBytes + size <= kMaxBufferBytes) {
        data = (uint8_t*) av_malloc(size);
        if (data) {
            mBufferBytes += size;
        }
    }
    SDL_UnlockMutex(mQueueMutex);
    return data;
}

void VideoDecoder::ReleaseBuffer(uint8_t* data, size_t size) {
    if (!data) {
        return;
    }
    SDL_LockMutex(mQueueMutex);
    mFreeBuffers.push_back({data, size});
    SDL_UnlockMutex(mQueueMutex);
}

bool VideoDecoder::PopPacket(std::deque<QueuedPacket>& queue, QueuedPacket& out, bool isVideo) {
    SDL_LockMutex(mQueueMutex);
    while (SDL_AtomicGet(&mRunning) && !mSeekRequest && queue.empty() &&
           !SDL_AtomicGet(&mDemuxEof)) {
        SDL_CondWaitTimeout(mQueueCond, mQueueMutex, kQueueWaitMs);
    }
    bool have = false;
    if (!queue.empty()) {
        out = queue.front();
        queue.pop_front();
        if (isVideo && out.packet && mVideoQueuedBytes >= (size_t) out.packet->size) {
            mVideoQueuedBytes -= (size_t) out.packet->size;
        } else if (isVideo) {
            mVideoQueuedBytes = 0;
        }
        have = true;
    }
    SDL_UnlockMutex(mQueueMutex);
    return have;
}

int VideoDecoder::DemuxThreadFunc(void* data) {
    static_cast<VideoDecoder*>(data)->DemuxLoop();
    return 0;
}

void VideoDecoder::DemuxLoop() {
    SetThreadPriority(18);

    AVPacket* packet = av_packet_alloc();
    if (!packet) {
        return;
    }

    while (SDL_AtomicGet(&mRunning)) {
        bool seeking;
        size_t videoQueued, audioQueued, videoBytes;

        SDL_LockMutex(mQueueMutex);
        seeking = mSeekRequest;
        videoQueued = mVideoPackets.size();
        audioQueued = mAudioPackets.size();
        videoBytes = mVideoQueuedBytes;
        SDL_UnlockMutex(mQueueMutex);

        if (seeking) {
            PerformSeek();
            continue;
        }

        if (SDL_AtomicGet(&mDemuxEof)) {
            SDL_Delay(20);
            continue;
        }

        bool videoRoom = mVideoStreamIndex < 0 ||
                         (videoQueued < (size_t) kVideoQueuePackets && videoBytes < kVideoQueueBytes);
        bool audioLow = mAudioStreamIndex >= 0 && audioQueued < (size_t) kAudioLowWaterPackets;
        if (!videoRoom && !audioLow) {
            SDL_LockMutex(mQueueMutex);
            while (SDL_AtomicGet(&mRunning) && !mSeekRequest && !HasVideoRoomLocked() &&
                   !(mAudioStreamIndex >= 0 && mAudioPackets.size() < (size_t) kAudioLowWaterPackets)) {
                SDL_CondWaitTimeout(mQueueCond, mQueueMutex, kQueueWaitMs);
            }
            SDL_UnlockMutex(mQueueMutex);
            continue;
        }

        int ret = av_read_frame(mFormatCtx, packet);

        if (ret < 0) {
            if (ret == AVERROR_EOF) {
                SDL_AtomicSet(&mDemuxEof, 1);
                SDL_LockMutex(mQueueMutex);
                SDL_CondBroadcast(mQueueCond);
                SDL_UnlockMutex(mQueueMutex);
                WHBLogPrintf("[DEMUX] end of file at %.2f s", mCurrentTime);
            } else {
                char errbuf[128];
                av_strerror(ret, errbuf, sizeof(errbuf));
                WHBLogPrintf("[DEMUX] read failed: %s", errbuf);
                SDL_Delay(20);
            }
            continue;
        }

        int epoch = SDL_AtomicGet(&mEpoch);

        SDL_LockMutex(mQueueMutex);
        bool stale = epoch != SDL_AtomicGet(&mEpoch) || mSeekRequest;
        if (!stale && packet->stream_index == mVideoStreamIndex) {
            bool room = mVideoPackets.size() < (size_t) kVideoQueuePackets &&
                        mVideoQueuedBytes < kVideoQueueBytes;
            bool hardRoom = mVideoQueuedBytes < kVideoQueueHardBytes;

            if (hardRoom && (room || audioLow)) {
                AVPacket* queued = av_packet_alloc();
                if (queued) {
                    av_packet_move_ref(queued, packet);
                    mVideoQueuedBytes += (size_t) queued->size;
                    mVideoPackets.push_back({queued, epoch, SDL_AtomicGet(&mVideoCut)});
                }
            } else if (packet->flags & AV_PKT_FLAG_KEY) {
                ClearVideoPacketsLocked();
                SDL_AtomicAdd(&mVideoCut, 1);
                double at = packet->pts == AV_NOPTS_VALUE
                                ? 0.0
                                : packet->pts * av_q2d(mFormatCtx->streams[mVideoStreamIndex]->time_base);
                WHBLogPrintf("[DEMUX] too far behind at %.2f s, cutting the picture here", at);
                AVPacket* queued = av_packet_alloc();
                if (queued) {
                    av_packet_move_ref(queued, packet);
                    mVideoQueuedBytes += (size_t) queued->size;
                    mVideoPackets.push_back({queued, epoch, SDL_AtomicGet(&mVideoCut)});
                }
            }
        } else if (!stale && packet->stream_index == mAudioStreamIndex &&
                   mAudioPackets.size() < (size_t) kAudioQueuePackets) {
            AVPacket* queued = av_packet_alloc();
            if (queued) {
                av_packet_move_ref(queued, packet);
                mAudioPackets.push_back({queued, epoch});
            }
        }
        SDL_CondBroadcast(mQueueCond);
        SDL_UnlockMutex(mQueueMutex);

        av_packet_unref(packet);
    }

    av_packet_free(&packet);
}

void VideoDecoder::PerformSeek() {
    double target;
    SDL_LockMutex(mQueueMutex);
    target = mSeekTarget;
    mSeekRequest = false;
    FreeQueuedPackets();
    SDL_UnlockMutex(mQueueMutex);

    if (mFormatCtx->pb) {
        mFormatCtx->pb->error = 0;
    }

    int64_t timestamp = (int64_t) (target * AV_TIME_BASE);
    if (mFormatCtx->start_time != AV_NOPTS_VALUE) {
        timestamp += mFormatCtx->start_time;
    }

    int ret = avformat_seek_file(mFormatCtx, -1, INT64_MIN, timestamp, timestamp, 0);
    if (ret < 0) {
        ret = avformat_seek_file(mFormatCtx, -1, INT64_MIN, timestamp, INT64_MAX, AVSEEK_FLAG_BACKWARD);
    }
    if (ret < 0) {
        char errbuf[128];
        av_strerror(ret, errbuf, sizeof(errbuf));
        WHBLogPrintf("[DEMUX] seek to %.2f s failed: %s", target, errbuf);
    }

    SDL_AtomicSet(&mDemuxEof, 0);

    SDL_LockMutex(mQueueMutex);
    SDL_CondBroadcast(mQueueCond);
    SDL_UnlockMutex(mQueueMutex);
}

int VideoDecoder::VideoThreadFunc(void* data) {
    static_cast<VideoDecoder*>(data)->VideoLoop();
    return 0;
}

double VideoDecoder::FrameTime(const AVFrame* frame) const {
    int64_t ts = frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp : frame->pts;
    if (ts != AV_NOPTS_VALUE && mVideoStreamIndex >= 0) {
        return ts * av_q2d(mFormatCtx->streams[mVideoStreamIndex]->time_base);
    }
    double rate = GetFrameRate();
    return mCurrentTime + (rate > 0.0 ? 1.0 / rate : 1.0 / 30.0);
}

double VideoDecoder::DueIn(int64_t pts) const {
    double start = mFormatCtx && mFormatCtx->start_time != AV_NOPTS_VALUE
                       ? mFormatCtx->start_time / (double) AV_TIME_BASE
                       : 0.0;
    return pts * av_q2d(mFormatCtx->streams[mVideoStreamIndex]->time_base) - start - mClockNow;
}

bool VideoDecoder::NextKeyframe(int epoch, int64_t& pts, bool& idr) {
    SDL_LockMutex(mQueueMutex);
    bool found = false;
    for (const QueuedPacket& qp : mVideoPackets) {
        if (qp.epoch != epoch) {
            break;
        }
        if (qp.packet && (qp.packet->flags & AV_PKT_FLAG_KEY)) {
            pts = qp.packet->pts;
            found = pts != AV_NOPTS_VALUE;
            if (found) {
                idr = IdrPicture(qp.packet, mLengthSize);
            }
            break;
        }
    }
    SDL_UnlockMutex(mQueueMutex);
    return found;
}

bool VideoDecoder::TooLate(double pts) {
    if (!mClockRunning) {
        mDroppedInRow = 0;
        return false;
    }

    double lag = mClockNow - pts;
    double now = NowSeconds();

    if (!IsHardwareDecoding()) {
        if (lag > 0.3 && mVideoCodecCtx->skip_frame < AVDISCARD_NONREF) {
            mVideoCodecCtx->skip_frame = AVDISCARD_NONREF;
            mCatchUpUntil = now + 5.0;
            WHBLogPrintf("[SYNC] video %.2f s behind: skipping pictures to catch up", lag);
        } else if (lag < -0.05 && now > mCatchUpUntil && mVideoCodecCtx->skip_frame > mBaseSkipFrame) {
            mVideoCodecCtx->skip_frame = mBaseSkipFrame;
            WHBLogPrintf("[SYNC] video caught up");
        }
    }

    if (lag > (mTailsOn ? kLateTailMs : kLateMs) / 1000.0 && mDroppedInRow < 3) {
        mDroppedInRow++;
        SDL_AtomicAdd(&mFramesDropped, 1);
        mStatDropped++;
        return true;
    }

    mDroppedInRow = 0;
    return false;
}

bool VideoDecoder::WaitForReadyRoom(int epoch) {
    SDL_LockMutex(mQueueMutex);
    while (SDL_AtomicGet(&mRunning) && epoch == SDL_AtomicGet(&mEpoch) && !HasReadyRoomLocked()) {
        SDL_CondWaitTimeout(mQueueCond, mQueueMutex, kQueueWaitMs);
    }
    bool ok = SDL_AtomicGet(&mRunning) && epoch == SDL_AtomicGet(&mEpoch);
    SDL_UnlockMutex(mQueueMutex);
    return ok;
}

bool VideoDecoder::QueuePicture(AVFrame* frame, double pts, int epoch) {
    mFullRange709 = frame->color_range == AVCOL_RANGE_JPEG &&
                    (frame->colorspace == AVCOL_SPC_BT709 ||
                     (frame->colorspace == AVCOL_SPC_UNSPECIFIED && mHeight >= 700));

    if (mOutputFormat == OutputFormat::Nv12 && frame->format != AV_PIX_FMT_NV12) {
        WHBLogPrintf("VideoDecoder: %s pictures cannot go to the NV12 texture, switching to RGBA",
                     av_get_pix_fmt_name((AVPixelFormat) frame->format));
        mOutputFormat = OutputFormat::Rgba32;
    }

    if (mOutputFormat == OutputFormat::Nv12 && frame->format == AV_PIX_FMT_NV12) {
        AVFrame* keep = AcquireFrame();
        if (!keep) {
            return false;
        }
        av_frame_move_ref(keep, frame);

        SDL_LockMutex(mQueueMutex);
        mReady.push_back({keep, nullptr, 0, keep->linesize[0], pts, epoch});
        SDL_CondBroadcast(mQueueCond);
        SDL_UnlockMutex(mQueueMutex);
        return true;
    }

    if (!mSwsCtx) {
        return false;
    }

    size_t size = (size_t) mWidth * (size_t) mHeight * 4;
    uint8_t* target = AcquireBuffer(size);
    if (!target) {
        return false;
    }

    Uint64 scaleStart = SDL_GetPerformanceCounter();
    bool converted;

    if (frame->format == AV_PIX_FMT_NV12 && frame->width == mSwsWidth &&
        frame->height == mSwsHeight) {
        int range = frame->color_range != AVCOL_RANGE_UNSPECIFIED
                        ? frame->color_range
                        : mVideoCodecCtx->color_range;
        ConvertNv12ToRgba(frame, target, mSwsWidth * 4, range == AVCOL_RANGE_JPEG);
        converted = true;
    } else {
        uint8_t* dstData[4] = {target, nullptr, nullptr, nullptr};
        int dstLinesize[4] = {mWidth * 4, 0, 0, 0};
        converted = sws_scale(mSwsCtx, (const uint8_t* const*) frame->data, frame->linesize,
                              0, frame->height, dstData, dstLinesize) > 0;
    }
    mStatScaleUs += (SDL_GetPerformanceCounter() - scaleStart) * 1000000ULL / SDL_GetPerformanceFrequency();

    if (!converted) {
        ReleaseBuffer(target, size);
        return false;
    }

    SDL_LockMutex(mQueueMutex);
    mReady.push_back({nullptr, target, size, mSwsWidth * 4, pts, epoch});
    mReadyBytes += size;
    SDL_CondBroadcast(mQueueCond);
    SDL_UnlockMutex(mQueueMutex);
    return true;
}

void VideoDecoder::VideoLoop() {
    SetThreadPriority(16);

    AVFrame* frame = av_frame_alloc();
    if (!frame) {
        return;
    }

    int epoch = SDL_AtomicGet(&mEpoch);
    int cut = SDL_AtomicGet(&mVideoCut);
    bool drained = false;

    mFps = GetFrameRate();
    if (mVideoStreamIndex >= 0) {
        AVCodecParameters* par = mFormatCtx->streams[mVideoStreamIndex]->codecpar;
        mLengthSize = par->extradata_size >= 7 && par->extradata[0] == 1
                          ? (par->extradata[4] & 3) + 1
                          : 0;
    }
    mThin = IsHardwareDecoding();
    mTailsOn = mThin && mFps > 31.0 && mHeight > 720;
    mLead = mFps > 0.0 ? (MaxReadyFrames() - 1) / mFps : 0.0;

    constexpr double kBusy = 0.9;
    double decodeTook = 0.0;
    bool timed = false;
    bool tailSkip = false;
    int tail = 0;
    int nextKey = 0;
    int64_t nextKeyPts = AV_NOPTS_VALUE;
    int64_t lastKey = AV_NOPTS_VALUE;
    double gop = 0.0;
    double freeze = 0.0;
    int gops = 0;
    int idrKeys = 0;
    bool idrRare = false;

    while (SDL_AtomicGet(&mRunning)) {
        if (timed && decodeTook > 0.0) {
            mCost = mCost > 0.0 ? 0.95 * mCost + 0.05 * decodeTook : decodeTook;
            mCostSlow += (decodeTook - mCostSlow) / std::min(++mCostCount, 200);
        }
        decodeTook = 0.0;
        timed = false;

        if (!SDL_AtomicGet(&mArmed)) {
            SDL_Delay(kIdleDelayMs);
            continue;
        }

        int current = SDL_AtomicGet(&mEpoch);
        if (current != epoch) {
            epoch = current;
            cut = SDL_AtomicGet(&mVideoCut);
            avcodec_flush_buffers(mVideoCodecCtx);
            mVideoCodecCtx->skip_frame = mBaseSkipFrame;
            SDL_AtomicSet(&mVideoEof, 0);
            drained = false;
            tailSkip = false;
            tail = 0;
            nextKey = 0;
            gops = 0;
            lastKey = AV_NOPTS_VALUE;
            mKeyframeSeen = false;
            mDroppedInRow = 0;
            mCost = 0.0;
            mCredit = 0.0;
            mCostSlow = 0.0;
            mCostCount = 0;
        }

        int currentCut = SDL_AtomicGet(&mVideoCut);
        if (currentCut != cut) {
            cut = currentCut;
            avcodec_flush_buffers(mVideoCodecCtx);
            mVideoCodecCtx->skip_frame = mBaseSkipFrame;
        }

        if (drained && SDL_AtomicGet(&mVideoEof)) {
            SDL_Delay(kIdleDelayMs);
            continue;
        }

        QueuedPacket qp;
        bool havePacket = PopPacket(mVideoPackets, qp, true);

        if (havePacket && (qp.epoch != epoch || qp.cut != cut)) {
            av_packet_free(&qp.packet);
            havePacket = false;
            continue;
        }

        if (havePacket) {
            mVideoPacketsDecoded++;

            if (IsHardwareDecoding() && mVideoPicturesDecoded == 0 &&
                mVideoPacketsDecoded >= kHardwareWatchdogPackets) {
                WHBLogPrintf("[FRAME] no pictures after %d packets, switching decoder", mVideoPacketsDecoded);
                av_packet_free(&qp.packet);
                if (!ReopenVideoDecoder()) {
                    break;
                }
                epoch = SDL_AtomicGet(&mEpoch);
                continue;
            }

            const double tb = av_q2d(mFormatCtx->streams[mVideoStreamIndex]->time_base);
            const bool key = (qp.packet->flags & AV_PKT_FLAG_KEY) != 0;
            const bool hasPts = qp.packet->pts != AV_NOPTS_VALUE;
            if (key) {
                mKeyframeSeen = true;
            }

            const double need = mCost > 0.0 ? (1.0 - std::max(mUnrefShare, 0.0)) * mFps * mCost : 0.0;

            if (key && mTailsOn) {
                nextKey = 0;
                const bool idr = IdrPicture(qp.packet, mLengthSize);
                if (idr) {
                    idrKeys++;
                }
                if (hasPts && lastKey != AV_NOPTS_VALUE && qp.packet->pts > lastKey &&
                    (qp.packet->pts - lastKey) * tb > 10.0) {
                    idrRare = true;
                }
                if (idr && hasPts) {
                    if (lastKey != AV_NOPTS_VALUE && qp.packet->pts > lastKey && mClockRunning) {
                        const double g = (qp.packet->pts - lastKey) * tb;
                        const double f = mFps > 0.0 ? tail / mFps : 0.0;
                        gop = gop > 0.0 ? 0.7 * gop + 0.3 * g : g;
                        if (++gops > 2) {
                            freeze = gops == 3 ? f : 0.7 * freeze + 0.3 * f;
                        }
                    }
                    lastKey = qp.packet->pts;
                }
                tailSkip = false;
                tail = 0;
            } else if (!key && !tailSkip && mTailsOn && !idrRare && need > 0.9 && mClockRunning &&
                       hasPts && DueIn(qp.packet->pts) < mLead) {
                if (!nextKey) {
                    bool idr = false;
                    if (NextKeyframe(epoch, nextKeyPts, idr)) {
                        nextKey = idr ? 1 : 2;
                    }
                }
                if (nextKey == 1 && DueIn(nextKeyPts) < mLead) {
                    tailSkip = true;
                }
            }

            if (tailSkip) {
                tail++;
                mStatDropped++;
                av_packet_free(&qp.packet);
                continue;
            }

            const bool unref = mThin && UnreferencedPicture(qp.packet, mLengthSize);
            if (mThin) {
                double u = unref ? 1.0 : 0.0;
                mUnrefShare = mUnrefShare < 0.0 ? u : 0.98 * mUnrefShare + 0.02 * u;
                mUnrefSlow += (u - mUnrefSlow) / std::min(++mUnrefCount, 200);
                mThinPackets++;
            }

            if (mThin && mCost > 0.0 && mFps > 0.0) {
                const double keep = std::min(1.0, kBusy / (mFps * mCost));
                mCredit += keep;
                if (mCredit < 1.0 && unref) {
                    mStatDropped++;
                    av_packet_free(&qp.packet);
                    continue;
                }
                mCredit = std::max(mCredit - 1.0, -1.0);
            }

            timed = mThin && !(unref && mVideoCodecCtx->skip_frame >= AVDISCARD_NONREF);
            Uint64 decodeStart = SDL_GetPerformanceCounter();
            int sent = avcodec_send_packet(mVideoCodecCtx, qp.packet);
            double took = (double) (SDL_GetPerformanceCounter() - decodeStart) /
                          (double) SDL_GetPerformanceFrequency();
            decodeTook += took;
            mStatDecodeUs += (Uint64) (took * 1e6);
            av_packet_free(&qp.packet);
            if (sent < 0 && sent != AVERROR(EAGAIN)) {
                continue;
            }
        } else if (SDL_AtomicGet(&mDemuxEof) && !drained) {
            avcodec_send_packet(mVideoCodecCtx, nullptr);
            drained = true;
        } else if (!drained) {
            continue;
        }

        for (;;) {
            if (!SDL_AtomicGet(&mRunning) || epoch != SDL_AtomicGet(&mEpoch)) {
                break;
            }

            Uint64 decodeStart = SDL_GetPerformanceCounter();
            int received = avcodec_receive_frame(mVideoCodecCtx, frame);
            double took = (double) (SDL_GetPerformanceCounter() - decodeStart) /
                          (double) SDL_GetPerformanceFrequency();
            decodeTook += took;
            mStatDecodeUs += (Uint64) (took * 1e6);

            if (received == AVERROR_EOF) {
                if (epoch == SDL_AtomicGet(&mEpoch)) {
                    SDL_AtomicSet(&mVideoEof, 1);
                }
                break;
            }
            if (received < 0) {
                if (received != AVERROR(EAGAIN)) {
                    mStatErrors++;
                }
                break;
            }

            mVideoPicturesDecoded++;

            if (!SyncSwsContext(frame->width, frame->height)) {
                av_frame_unref(frame);
                break;
            }

            double pts = FrameTime(frame);
            double target;
            SDL_LockMutex(mQueueMutex);
            target = mSeekTarget;
            SDL_UnlockMutex(mQueueMutex);
            if (pts < target - 0.02) {
                av_frame_unref(frame);
                continue;
            }

            if (TooLate(pts)) {
                av_frame_unref(frame);
                continue;
            }

            if (!WaitForReadyRoom(epoch)) {
                av_frame_unref(frame);
                break;
            }

            if (QueuePicture(frame, pts, epoch)) {
                mStatFrames++;
            }
            av_frame_unref(frame);
        }

        ReportFrameWorkerStats(false);
    }

    ReportFrameWorkerStats(true);
    av_frame_free(&frame);
    WHBLogPrintf("[FRAME] thread stopped");
}

void VideoDecoder::ReportFrameWorkerStats(bool finalReport) {
    Uint64 now = SDL_GetPerformanceCounter();
    if (mStatWindowStart == 0) {
        mStatWindowStart = now;
        return;
    }
    double elapsed = (double) (now - mStatWindowStart) / SDL_GetPerformanceFrequency();
    if (!finalReport && elapsed < 2.0) {
        return;
    }
    if (mStatFrames > 0 || finalReport) {
        double decode = mStatFrames ? (double) mStatDecodeUs / 1000.0 / mStatFrames : 0.0;
        double colour = mStatFrames ? (double) mStatScaleUs / 1000.0 / mStatFrames : 0.0;
        SDL_LockMutex(mQueueMutex);
        size_t ready = mReady.size();
        size_t queued = mVideoPackets.size();
        double front = ready > 0 ? mReady.front().pts : 0.0;
        double back = ready > 0 ? mReady.back().pts : 0.0;
        SDL_UnlockMutex(mQueueMutex);
        WHBLogPrintf("[FRAME] %d pictures in %.1f s (%.1f/s, %.1f ms each: decode %.1f, colour %.1f) "
                     "ready %d/%d (%.2f..%.2f s), %d packets waiting, %d errors, %d dropped [%s]",
                     mStatFrames, elapsed, elapsed > 0.0 ? mStatFrames / elapsed : 0.0,
                     mStatFrames ? 1000.0 * elapsed / mStatFrames : 0.0,
                     decode, colour, (int) ready, MaxReadyFrames(), front, back, (int) queued,
                     mStatErrors, mStatDropped, DecodeModeName(mDecodeMode));
    }
    mStatWindowStart = now;
    mStatDecodeUs = 0;
    mStatScaleUs = 0;
    mStatFrames = 0;
    mStatErrors = 0;
    mStatDropped = 0;
}

double VideoDecoder::GetFrameRate() const {
    if (!mFormatCtx || mVideoStreamIndex < 0) {
        return 30.0;
    }

    AVStream* stream = mFormatCtx->streams[mVideoStreamIndex];
    AVRational frameRate = stream->avg_frame_rate;
    if (frameRate.den > 0 && frameRate.num > 0) {
        return (double) frameRate.num / (double) frameRate.den;
    }

    frameRate = stream->r_frame_rate;
    if (frameRate.den > 0 && frameRate.num > 0) {
        return (double) frameRate.num / (double) frameRate.den;
    }

    return 30.0;
}

int VideoDecoder::AudioThreadFunc(void* data) {
    static_cast<VideoDecoder*>(data)->AudioLoop();
    return 0;
}

void VideoDecoder::AudioLoop() {
    SetThreadPriority(10);

    AVFrame* frame = av_frame_alloc();
    std::vector<int16_t> pcm;
    if (!frame) {
        return;
    }

    int epoch = SDL_AtomicGet(&mEpoch);
    bool drained = false;

    while (SDL_AtomicGet(&mRunning)) {
        if (!SDL_AtomicGet(&mArmed) || !SDL_AtomicGet(&mAudioOutput)) {
            SDL_Delay(kIdleDelayMs);
            continue;
        }

        int current = SDL_AtomicGet(&mEpoch);
        if (current != epoch) {
            epoch = current;
            avcodec_flush_buffers(mAudioCodecCtx);
            SDL_AtomicSet(&mAudioEof, 0);
            drained = false;
        }

        if (drained && SDL_AtomicGet(&mAudioEof)) {
            SDL_Delay(kIdleDelayMs);
            continue;
        }

        QueuedPacket qp;
        bool havePacket = PopPacket(mAudioPackets, qp, false);

        if (havePacket && qp.epoch != epoch) {
            av_packet_free(&qp.packet);
            continue;
        }

        if (havePacket) {
            int sent = avcodec_send_packet(mAudioCodecCtx, qp.packet);
            av_packet_free(&qp.packet);
            drained = false;
            if (sent < 0 && sent != AVERROR(EAGAIN)) {
                continue;
            }
        } else if (SDL_AtomicGet(&mDemuxEof) && !drained) {
            avcodec_send_packet(mAudioCodecCtx, nullptr);
            drained = true;
        } else if (!drained) {
            continue;
        }

        for (;;) {
            if (!SDL_AtomicGet(&mRunning) || epoch != SDL_AtomicGet(&mEpoch)) {
                break;
            }

            int received = avcodec_receive_frame(mAudioCodecCtx, frame);
            if (received == AVERROR_EOF) {
                if (drained && epoch == SDL_AtomicGet(&mEpoch)) {
                    SDL_AtomicSet(&mAudioEof, 1);
                }
                break;
            }
            if (received < 0) {
                break;
            }

            int64_t ts = frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp : frame->pts;
            double pts = mAudioTime;
            if (ts != AV_NOPTS_VALUE && mAudioStreamIndex >= 0) {
                pts = ts * av_q2d(mFormatCtx->streams[mAudioStreamIndex]->time_base);
            }

            int outSamples = (int) av_rescale_rnd(
                swr_get_delay(mSwrCtx, mAudioCodecCtx->sample_rate) + frame->nb_samples,
                audio::RATE, mAudioCodecCtx->sample_rate, AV_ROUND_UP);
            if (outSamples > 0) {
                pcm.resize((size_t) outSamples * audio::CHANNELS);
                uint8_t* dst = (uint8_t*) pcm.data();
                int converted = swr_convert(mSwrCtx, &dst, outSamples,
                                            (const uint8_t**) frame->extended_data, frame->nb_samples);
                if (converted > 0) {
                    mAudioTime = pts;

                    double target;
                    SDL_LockMutex(mQueueMutex);
                    target = mSeekTarget;
                    SDL_UnlockMutex(mQueueMutex);

                    const int16_t* p = pcm.data();
                    size_t total = (size_t) converted;
                    if (pts < target - 0.005) {
                        size_t skip = (size_t) ((target - pts) * audio::RATE);
                        if (skip >= total) {
                            av_frame_unref(frame);
                            continue;
                        }
                        p += skip * audio::CHANNELS;
                        total -= skip;
                        pts = target;
                    }

                    SDL_AtomicSet(&mAudioEof, 0);

                    size_t done = 0;
                    while (done < total && SDL_AtomicGet(&mRunning) &&
                           SDL_AtomicGet(&mAudioOutput) &&
                           epoch == SDL_AtomicGet(&mEpoch)) {
                        size_t written = audio::stream_write(
                            p + done * audio::CHANNELS, total - done,
                            pts + (double) done / audio::RATE, (uint32_t) epoch);
                        if (written == 0) {
                            SDL_Delay(8);
                            continue;
                        }
                        done += written;
                    }
                }
            }

            av_frame_unref(frame);
        }
    }

    av_frame_free(&frame);
    WHBLogPrintf("[AUDIO] thread stopped");
}

void VideoDecoder::StartAudio() {
    if (mAudioStreamIndex < 0 || !mSwrCtx || SDL_AtomicGet(&mAudioOutput)) {
        return;
    }

    if (!audio::init()) {
        WHBLogPrintf("VideoDecoder::StartAudio: no sound output, the picture runs on the wall clock");
        return;
    }

    audio::stream_reset((uint32_t) SDL_AtomicGet(&mEpoch));
    audio::stream_pause(false);
    SDL_AtomicSet(&mAudioOutput, 1);

    WHBLogPrintf("VideoDecoder::StartAudio: %d Hz stereo, %d frames a callback", audio::RATE,
                 audio::CALLBACK_FRAMES);
}

void VideoDecoder::StopAudio() {
    if (!SDL_AtomicGet(&mAudioOutput)) {
        return;
    }
    audio::stream_pause(true);
    audio::stream_clear();
    SDL_AtomicSet(&mAudioOutput, 0);
}

void VideoDecoder::SetPlaybackArmed(bool armed) {
    bool wasArmed = SDL_AtomicGet(&mArmed) != 0;
    SDL_AtomicSet(&mArmed, armed ? 1 : 0);
    if (wasArmed != armed && mQueueMutex) {
        SDL_LockMutex(mQueueMutex);
        SDL_CondBroadcast(mQueueCond);
        SDL_UnlockMutex(mQueueMutex);
    }
}

VideoDecoder::Present VideoDecoder::PresentFrame(SDL_Texture* texture, double clock, bool first) {
    if (!mFormatCtx) {
        return Present::End;
    }

    mClockNow = clock;
    mClockRunning = !mPaused;

    int epoch = SDL_AtomicGet(&mEpoch);
    ReadyFrame frame;
    bool due = false;

    SDL_LockMutex(mQueueMutex);

    while (!mReady.empty() && mReady.front().epoch != epoch) {
        ReadyFrame stale = mReady.front();
        mReady.pop_front();
        mReadyBytes -= std::min(stale.size, mReadyBytes);
        if (stale.frame) {
            ReleaseFrame(stale.frame);
        }
        if (stale.pixels) {
            mFreeBuffers.push_back({stale.pixels, stale.size});
        }
    }

    while (mReady.size() >= 2 && mReady[1].pts <= clock) {
        ReadyFrame late = mReady.front();
        mReady.pop_front();
        mReadyBytes -= std::min(late.size, mReadyBytes);
        if (late.frame) {
            ReleaseFrame(late.frame);
        }
        if (late.pixels) {
            mFreeBuffers.push_back({late.pixels, late.size});
        }
        SDL_AtomicAdd(&mFramesDropped, 1);
    }

    if (!mReady.empty() && (first || mReady.front().pts <= clock + 0.004)) {
        frame = mReady.front();
        mReady.pop_front();
        mReadyBytes -= std::min(frame.size, mReadyBytes);
        due = true;
    }

    SDL_CondBroadcast(mQueueCond);
    bool ended = mReady.empty() && SDL_AtomicGet(&mVideoEof) != 0;
    SDL_UnlockMutex(mQueueMutex);

    if (!due) {
        return ended ? Present::End : Present::Waiting;
    }

    if (mSeekSync) {
        mSeekSync = false;
        if (SDL_AtomicGet(&mAudioOutput) && !mPaused) {
            audio::stream_pause(false);
        }
        WHBLogPrintf("[SYNC] seek settled at %.2f s, the clock starts with the picture",
                     frame.pts);
    }

    if (!SDL_AtomicGet(&mAudioOutput) && !mWallRunning) {
        StartWallClock(frame.pts);
    }

    mCurrentTime = frame.pts;

    if (texture && frame.frame) {
        bool bound = false;
        if (frame.frame->opaque == &s_frameTag) {
#ifdef SDL_WIIU_YUV_MATRIX
            bound = SDL_WiiUSetNVTextureMemory(texture, frame.frame->data[0], frame.frame->data[1],
                                               frame.frame->linesize[0]) == 0;
#endif
        }

        AVFrame* keep = nullptr;
        if (bound) {
            keep = mBound[2] ? mBound[2] : av_frame_alloc();
        }
        if (keep) {
            av_frame_unref(keep);
            mBound[2] = mBound[1];
            mBound[1] = mBound[0];
            mBound[0] = keep;
            av_frame_move_ref(keep, frame.frame);
            av_frame_free(&frame.frame);
        }

        if (!bound || !keep) {
            SDL_UpdateNVTexture(texture, nullptr, frame.frame->data[0], frame.frame->linesize[0],
                                frame.frame->data[1], frame.frame->linesize[1]);
            SDL_LockMutex(mQueueMutex);
            ReleaseFrame(frame.frame);
            SDL_UnlockMutex(mQueueMutex);
        }
    } else if (texture && frame.pixels) {
        SDL_UpdateTexture(texture, nullptr, frame.pixels, frame.pitch);
    }

    if (frame.pixels) {
        ReleaseBuffer(frame.pixels, frame.size);
    }
    return Present::Showed;
}

double VideoDecoder::MasterClock() {
    if (mSeekSync) {
        mClockNow = mLastClock;
        mClockRunning = false;
        return mLastClock;
    }

    if (mPaused) {
        mClockRunning = false;
        return mLastClock;
    }

    bool audioDone = SDL_AtomicGet(&mAudioEof) != 0 && audio::stream_buffered_seconds() < 0.05;
    if (SDL_AtomicGet(&mAudioOutput) && !audioDone) {
        double clock = audio::stream_clock();
        if (clock >= 0) {
            mLastClock = clock;
            mWallBasePts = clock;
            mWallBaseTime = NowSeconds();
            mClockNow = clock;
            mClockRunning = true;
            return clock;
        }
        mClockNow = mLastClock;
        mClockRunning = false;
        return mLastClock;
    }

    if (!mWallRunning && audioDone && SDL_AtomicGet(&mAudioOutput)) {
        StartWallClock(mLastClock);
        WHBLogPrintf("[SYNC] sound ended at %.2f s, the picture finishes on the wall clock", mLastClock);
    }

    if (mWallRunning) {
        mLastClock = mWallBasePts + (NowSeconds() - mWallBaseTime);
        mClockNow = mLastClock;
        mClockRunning = true;
        return mLastClock;
    }

    mClockNow = mLastClock;
    mClockRunning = false;
    return mLastClock;
}

void VideoDecoder::StartWallClock(double pts) {
    mWallBasePts = pts;
    mWallBaseTime = NowSeconds();
    mWallRunning = true;
    mClockNow = pts;
}

void VideoDecoder::SetPaused(bool paused) {
    if (mPaused == paused) {
        return;
    }

    if (paused) {
        mLastClock = MasterClock();
    }

    mPaused = paused;
    audio::stream_pause(paused || mSeekSync);
    mClockRunning = !paused;

    if (!paused) {
        mWallBasePts = mLastClock;
        mWallBaseTime = NowSeconds();
        mWallRunning = !SDL_AtomicGet(&mAudioOutput);
    }
}

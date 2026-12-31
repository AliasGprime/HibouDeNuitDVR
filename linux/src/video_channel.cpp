#include "video_channel.h"
#include "picture_light.h"
#include "util.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/log.h>
}
#include <cstring>
#include <memory>

namespace {

constexpr size_t kMaxBacklog = 10;  // ~330 ms at 30 fps

inline uint8_t Clamp(int v) { return uint8_t(v < 0 ? 0 : v > 255 ? 255 : v); }

// Planar YUV 4:2:0 (BT.601) -> BGRA. `full` = full-range (yuvj420p) instead of limited range.
void Yuv420ToBgra(const AVFrame* f, const uint8_t* luma, int lumaPitch, bool full, uint8_t* out) {
    const int w = f->width, h = f->height;
    for (int j = 0; j < h; j++) {
        const uint8_t* yr = luma + ptrdiff_t(j) * lumaPitch;
        const uint8_t* ur = f->data[1] + size_t(j / 2) * f->linesize[1];
        const uint8_t* vr = f->data[2] + size_t(j / 2) * f->linesize[2];
        uint8_t* o = out + size_t(j) * w * 4;
        for (int i = 0; i < w; i++) {
            int c = full ? yr[i] * 256 : (yr[i] - 16) * 298;
            int d = ur[i / 2] - 128;
            int e = vr[i / 2] - 128;
            if (full) {
                o[0] = Clamp((c + 454 * d + 128) >> 8);
                o[1] = Clamp((c - 88 * d - 183 * e + 128) >> 8);
                o[2] = Clamp((c + 359 * e + 128) >> 8);
            } else {
                o[0] = Clamp((c + 516 * d + 128) >> 8);
                o[1] = Clamp((c - 100 * d - 208 * e + 128) >> 8);
                o[2] = Clamp((c + 409 * e + 128) >> 8);
            }
            o[3] = 255;
            o += 4;
        }
    }
}

// Low-latency wrapper around FFmpeg's H.264 or H.265 decoder: one access unit in, pictures out at once.
class Decoder {
public:
    ~Decoder() {
        av_packet_free(&pkt_);
        av_frame_free(&frame_);
        avcodec_free_context(&ctx_);
    }

    bool Init(bool h265) {
        av_log_set_level(DebugEnabled() ? AV_LOG_WARNING : AV_LOG_QUIET);
        const AVCodec* codec = avcodec_find_decoder(h265 ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
        if (!codec) return false;
        ctx_ = avcodec_alloc_context3(codec);
        if (!ctx_) return false;
        ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
        ctx_->thread_count = 1;  // frame threading would add a frame of delay per thread
        if (avcodec_open2(ctx_, codec, nullptr) < 0) return false;
        pkt_ = av_packet_alloc();
        frame_ = av_frame_alloc();
        return pkt_ && frame_;
    }

    void Flush() { avcodec_flush_buffers(ctx_); }

    template <typename Fn>
    bool Decode(const uint8_t* data, size_t len, Fn&& fn) {
        // FFmpeg reads a little past the end of the input: give it zeroed padding.
        buf_.resize(len + AV_INPUT_BUFFER_PADDING_SIZE);
        std::memcpy(buf_.data(), data, len);
        std::memset(buf_.data() + len, 0, AV_INPUT_BUFFER_PADDING_SIZE);
        pkt_->data = buf_.data();
        pkt_->size = int(len);
        int rc = avcodec_send_packet(ctx_, pkt_);
        if (rc == AVERROR(EAGAIN)) DebugLog("send_packet EAGAIN");
        if (rc < 0 && rc != AVERROR(EAGAIN)) { DebugLog("send_packet failed %d (len %zu)", rc, len); return false; }
        int got = 0;
        for (;;) {
            rc = avcodec_receive_frame(ctx_, frame_);
            if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) {
                if (!got) DebugLog("no picture for %zu bytes (first bytes %02x %02x %02x %02x %02x)", len, data[0], data[1], data[2], data[3], len > 4 ? data[4] : 0);
                return true;
            }
            got++;
            if (rc < 0) { DebugLog("receive_frame failed %d", rc); return false; }
            if (frame_->format == AV_PIX_FMT_YUV420P || frame_->format == AV_PIX_FMT_YUVJ420P) fn(frame_);
            av_frame_unref(frame_);
        }
    }

private:
    AVCodecContext* ctx_ = nullptr;
    AVPacket* pkt_ = nullptr;
    AVFrame* frame_ = nullptr;
    std::vector<uint8_t> buf_;
};

}  // namespace

VideoChannel::VideoChannel(std::function<void()> onPicture) : onPicture_(std::move(onPicture)) {
    thread_ = std::thread([this] { Run(); });
}

VideoChannel::~VideoChannel() {
    {
        std::lock_guard<std::mutex> g(qlock_);
        stop_ = true;
    }
    qcv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void VideoChannel::Submit(std::vector<uint8_t>&& data, bool keyFrame, bool h265) {
    receivedFrames++;
    receivedBytes += data.size();
    {
        std::lock_guard<std::mutex> g(qlock_);
        if (!h265 && gapDetector_.Check(data.data(), data.size()) == H264GapDetector::Result::Gap && !waitingForKey_) {
            // A frame is missing: decoding this one would show garbage until the next key frame.
            gaps++;
            DebugLog("missing frame, waiting for next key frame");
            waitingForKey_ = true;
        }
        if (waitingForKey_) {
            if (!keyFrame) return;
            waitingForKey_ = false;
        }
        if (queue_.size() >= kMaxBacklog) {
            queue_.clear();
            if (!keyFrame) { waitingForKey_ = true; return; }
        }
        queue_.push_back({std::move(data), keyFrame, h265});
    }
    qcv_.notify_one();
}

void VideoChannel::Reset() {
    std::lock_guard<std::mutex> g(qlock_);
    queue_.clear();
    waitingForKey_ = true;
    flush_ = true;
    gapDetector_.Reset();
}

bool VideoChannel::TakePicture(std::vector<uint8_t>& bgra, int& width, int& height) {
    std::lock_guard<std::mutex> g(plock_);
    if (!pictureNew_) return false;
    bgra.swap(picture_);
    width = picW_;
    height = picH_;
    pictureNew_ = false;
    return true;
}

void VideoChannel::Run() {
    std::unique_ptr<Decoder> decoder;   // made for the first frame, whose format it depends on
    bool h265 = false;
    std::vector<uint8_t> bgra;
    PictureLight lighting;
    auto onFrame = [&](const AVFrame* f) {
        if (f->width <= 0 || f->height <= 0) return;
        bgra.resize(size_t(f->width) * f->height * 4);
        const bool full = f->format == AV_PIX_FMT_YUVJ420P || f->color_range == AVCOL_RANGE_JPEG;
        int pitch = f->linesize[0];
        const uint8_t* luma = lighting.Apply(f->data[0], pitch, f->width, f->height, full, light);
        Yuv420ToBgra(f, luma, pitch, full, bgra.data());
        {
            std::lock_guard<std::mutex> g(plock_);
            picture_.swap(bgra);
            picW_ = f->width;
            picH_ = f->height;
            pictureNew_ = true;
        }
        decodedFrames++;
        onPicture_();
    };
    for (;;) {
        Frame fr;
        bool flush;
        {
            std::unique_lock<std::mutex> lk(qlock_);
            qcv_.wait(lk, [&] { return stop_ || !queue_.empty(); });
            if (stop_) break;
            fr = std::move(queue_.front());
            queue_.pop_front();
            flush = flush_;
            flush_ = false;
        }
        if (!decoder || h265 != fr.h265) {
            h265 = fr.h265;
            decoder = std::make_unique<Decoder>();
            decoderFailed = !decoder->Init(h265);
            flush = false;
        }
        if (decoderFailed) continue;
        if (flush) decoder->Flush();
        if (!decoder->Decode(fr.data.data(), fr.data.size(), onFrame)) {
            // Corrupt or unexpected data: resynchronise on the next key frame.
            Reset();
        }
    }
}

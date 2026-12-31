#include "video_channel.h"
#include "picture_light.h"
#include "util.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>
// Define the CODECAPI_* GUIDs here (they have no import library).
#include <initguid.h>
#include <codecapi.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
}

using Microsoft::WRL::ComPtr;

namespace {

constexpr size_t kMaxBacklog = 10;  // ~330 ms at 30 fps

inline uint8_t Clamp(int v) { return uint8_t(v < 0 ? 0 : v > 255 ? 255 : v); }

// Decoded picture, 4:2:0. Chroma: two separate planes (step 1) or one with U and V in turn (NV12, step 2).
struct Yuv {
    const uint8_t *y, *u, *v;
    int yPitch, uvPitch, uvStep;
    int w, h;
    bool full;   // full range (0-255) instead of 16-235
};

// BT.601 -> BGRA
void YuvToBgra(const Yuv& p, uint8_t* out) {
    for (int j = 0; j < p.h; j++) {
        const uint8_t* yr = p.y + size_t(j) * p.yPitch;
        const uint8_t* ur = p.u + size_t(j / 2) * p.uvPitch;
        const uint8_t* vr = p.v + size_t(j / 2) * p.uvPitch;
        uint8_t* o = out + size_t(j) * p.w * 4;
        for (int i = 0; i < p.w; i++) {
            const int d = ur[i / 2 * p.uvStep] - 128;
            const int e = vr[i / 2 * p.uvStep] - 128;
            if (p.full) {
                const int c = yr[i] * 256;
                o[0] = Clamp((c + 454 * d + 128) >> 8);
                o[1] = Clamp((c - 88 * d - 183 * e + 128) >> 8);
                o[2] = Clamp((c + 359 * e + 128) >> 8);
            } else {
                const int c = (yr[i] - 16) * 298;
                o[0] = Clamp((c + 516 * d + 128) >> 8);
                o[1] = Clamp((c - 100 * d - 208 * e + 128) >> 8);
                o[2] = Clamp((c + 409 * e + 128) >> 8);
            }
            o[3] = 255;
            o += 4;
        }
    }
}

using PictureFn = std::function<void(const Yuv&)>;

// One access unit in, pictures out at once.
class Decoder {
public:
    virtual ~Decoder() = default;
    virtual bool Init() = 0;
    virtual bool Decode(const uint8_t* data, size_t len, const PictureFn& fn) = 0;
};

// FFmpeg's H.265 decoder, inside the program: Windows only has one if the user installed the "HEVC Video Extensions"
// of the Microsoft Store.
class H265Decoder : public Decoder {
public:
    ~H265Decoder() override {
        av_packet_free(&pkt_);
        av_frame_free(&frame_);
        avcodec_free_context(&ctx_);
    }

    bool Init() override {
        av_log_set_level(AV_LOG_QUIET);
        const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_HEVC);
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

    bool Decode(const uint8_t* data, size_t len, const PictureFn& fn) override {
        // FFmpeg reads a little past the end of the input: give it zeroed padding.
        buf_.resize(len + AV_INPUT_BUFFER_PADDING_SIZE);
        std::memcpy(buf_.data(), data, len);
        std::memset(buf_.data() + len, 0, AV_INPUT_BUFFER_PADDING_SIZE);
        pkt_->data = buf_.data();
        pkt_->size = int(len);
        int rc = avcodec_send_packet(ctx_, pkt_);
        if (rc < 0 && rc != AVERROR(EAGAIN)) { DebugLog("send_packet failed %d (len %zu)", rc, len); return false; }
        for (;;) {
            rc = avcodec_receive_frame(ctx_, frame_);
            if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) return true;
            if (rc < 0) { DebugLog("receive_frame failed %d", rc); return false; }
            const AVFrame* f = frame_;
            if (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P)
                fn({f->data[0], f->data[1], f->data[2], f->linesize[0], f->linesize[1], 1, f->width, f->height,
                    f->format == AV_PIX_FMT_YUVJ420P || f->color_range == AVCOL_RANGE_JPEG});
            av_frame_unref(frame_);
        }
    }

private:
    AVCodecContext* ctx_ = nullptr;
    AVPacket* pkt_ = nullptr;
    AVFrame* frame_ = nullptr;
    std::vector<uint8_t> buf_;
};

// Synchronous wrapper around the H.264 decoder of Windows (MFT), in low-latency mode.
class H264Decoder : public Decoder {
public:
    bool Init() override {
        if (FAILED(CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft_)))) return false;
        ComPtr<ICodecAPI> codecApi;
        if (SUCCEEDED(mft_.As(&codecApi))) {
            VARIANT v; VariantInit(&v);
            v.vt = VT_UI4; v.ulVal = TRUE;
            codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &v);
        }
        ComPtr<IMFMediaType> in;
        MFCreateMediaType(&in);
        in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        MFSetAttributeSize(in.Get(), MF_MT_FRAME_SIZE, 352, 240);
        MFSetAttributeRatio(in.Get(), MF_MT_FRAME_RATE, 30, 1);
        in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (FAILED(mft_->SetInputType(0, in.Get(), 0))) return false;
        if (!SetOutputNv12()) return false;
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        return true;
    }

    bool Decode(const uint8_t* data, size_t len, const PictureFn& fn) override {
        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(MFCreateMemoryBuffer(DWORD(len), &buf))) return false;
        BYTE* p = nullptr;
        buf->Lock(&p, nullptr, nullptr);
        std::memcpy(p, data, len);
        buf->Unlock();
        buf->SetCurrentLength(DWORD(len));
        ComPtr<IMFSample> sample;
        MFCreateSample(&sample);
        sample->AddBuffer(buf.Get());
        sample->SetSampleTime(pts_);
        sample->SetSampleDuration(333333);
        pts_ += 333333;
        HRESULT hr = mft_->ProcessInput(0, sample.Get(), 0);
        if (hr == MF_E_NOTACCEPTING) {
            Drain(fn);
            hr = mft_->ProcessInput(0, sample.Get(), 0);
        }
        if (FAILED(hr)) { DebugLog("ProcessInput failed 0x%08lx (len %zu)", hr, len); return false; }
        return Drain(fn);
    }

private:
    bool SetOutputNv12() {
        for (DWORD i = 0;; i++) {
            ComPtr<IMFMediaType> t;
            if (FAILED(mft_->GetOutputAvailableType(0, i, &t))) return false;
            GUID sub = {};
            t->GetGUID(MF_MT_SUBTYPE, &sub);
            if (sub != MFVideoFormat_NV12) continue;
            if (FAILED(mft_->SetOutputType(0, t.Get(), 0))) return false;
            UINT32 w = 0, h = 0;
            MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &w, &h);
            width_ = int(w); height_ = int(h);
            // H.264 pictures are coded in 16-line blocks: 1080p comes as 1088 lines, 8 of them to hide.
            showW_ = width_; showH_ = height_;
            MFVideoArea area = {};
            if (SUCCEEDED(t->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), nullptr)) &&
                area.Area.cx > 0 && area.Area.cx <= width_ && area.Area.cy > 0 && area.Area.cy <= height_) {
                showW_ = int(area.Area.cx); showH_ = int(area.Area.cy);
            }
            UINT32 stride = 0;
            stride_ = SUCCEEDED(t->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)) ? int(stride) : int(w);
            outSample_.Reset();
            return true;
        }
    }

    bool Drain(const PictureFn& fn) {
        for (;;) {
            MFT_OUTPUT_STREAM_INFO si = {};
            if (FAILED(mft_->GetOutputStreamInfo(0, &si))) return false;
            bool provides = (si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
            MFT_OUTPUT_DATA_BUFFER ob = {};
            if (!provides) {
                // A fresh output sample each time: the MS decoder fails (E_FAIL) on a reused one.
                ComPtr<IMFMediaBuffer> b;
                if (FAILED(MFCreateMemoryBuffer(si.cbSize, &b))) return false;
                outSample_.Reset();
                MFCreateSample(&outSample_);
                outSample_->AddBuffer(b.Get());
                ob.pSample = outSample_.Get();
            }
            DWORD status = 0;
            HRESULT hr = mft_->ProcessOutput(0, 1, &ob, &status);
            if (ob.pEvents) ob.pEvents->Release();
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                DebugLog("stream change");
                if (!SetOutputNv12()) return false;
                DebugLog("output %dx%d stride %d", width_, height_, stride_);
                continue;
            }
            if (FAILED(hr)) { DebugLog("ProcessOutput failed 0x%08lx provides=%d", hr, int(provides)); return false; }
            Deliver(ob.pSample, fn);
            if (provides && ob.pSample) ob.pSample->Release();
        }
    }

    void Deliver(IMFSample* sample, const PictureFn& fn) {
        if (!sample || width_ <= 0 || height_ <= 0) return;
        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(sample->ConvertToContiguousBuffer(&buf))) return;
        DWORD curLen = 0;
        buf->GetCurrentLength(&curLen);
        ComPtr<IMF2DBuffer> b2d;
        BYTE* scan0 = nullptr;
        LONG pitch = 0;
        bool locked2d = SUCCEEDED(buf.As(&b2d)) && SUCCEEDED(b2d->Lock2D(&scan0, &pitch));
        BYTE* base = scan0;
        if (!locked2d) {
            if (FAILED(buf->Lock(&base, nullptr, nullptr))) return;
            pitch = stride_ > 0 ? stride_ : width_;
        }
        if (pitch > 0) {
            // The chroma plane follows the (possibly height-aligned) luma plane.
            int alignedH = height_;
            if (curLen >= DWORD(pitch) * height_ * 3 / 2) alignedH = int(curLen * 2 / 3 / DWORD(pitch));
            if (alignedH < height_) alignedH = height_;
            const uint8_t* uv = base + size_t(pitch) * alignedH;
            fn({base, uv, uv + 1, int(pitch), int(pitch), 2, showW_, showH_, false});
        }
        if (locked2d) b2d->Unlock2D(); else buf->Unlock();
    }

    ComPtr<IMFTransform> mft_;
    ComPtr<IMFSample> outSample_;
    DWORD outSize_ = 0;
    int width_ = 0, height_ = 0, stride_ = 0;
    int showW_ = 0, showH_ = 0;   // visible part
    LONGLONG pts_ = 0;
};

}  // namespace

VideoChannel::VideoChannel(HWND notifyWnd, std::atomic<bool>* redrawPending)
    : notifyWnd_(notifyWnd), redrawPending_(redrawPending) {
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
#ifdef HIBOU_TEST_NO_GAP_CHECK  // test builds only: shows what happens without the protection
        if (false) {
#else
        if (!h265 && gapDetector_.Check(data.data(), data.size()) == H264GapDetector::Result::Gap && !waitingForKey_) {
#endif
            // A frame is missing: decoding this one would show black until the next key frame.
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
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        std::unique_ptr<Decoder> decoder;   // made for the first frame, whose format it depends on
        bool h265 = false;
        std::vector<uint8_t> bgra;
        double avgLuma = -1;
        PictureLight lighting;
        auto onPicture = [&](const Yuv& p) {
            const int w = p.w, h = p.h;
            if (DebugEnabled()) {
                // Diagnostic: report pictures much darker than the recent average (black flashes).
                long long sum = 0;
                for (int j = 0; j < h; j += 4) for (int i = 0; i < w; i += 4) sum += p.y[size_t(j) * p.yPitch + i];
                double luma = double(sum) / ((h + 3) / 4 * ((w + 3) / 4));
                if (avgLuma > 30 && luma < avgLuma * 0.5) DebugLog("dark picture: luma %.0f (usual %.0f)", luma, avgLuma);
                avgLuma = avgLuma < 0 ? luma : avgLuma * 0.95 + luma * 0.05;
            }
            bgra.resize(size_t(w) * h * 4);
            Yuv lit = p;
            lit.y = lighting.Apply(p.y, lit.yPitch, w, h, p.full, light);
            YuvToBgra(lit, bgra.data());
            {
                std::lock_guard<std::mutex> g(plock_);
                picture_.swap(bgra);
                picW_ = w; picH_ = h;
                pictureNew_ = true;
            }
            decodedFrames++;
            if (!redrawPending_->exchange(true)) PostMessageW(notifyWnd_, WM_APP_REDRAW, 0, 0);
        };
        for (;;) {
            Frame f;
            {
                std::unique_lock<std::mutex> lk(qlock_);
                qcv_.wait(lk, [&] { return stop_ || !queue_.empty(); });
                if (stop_) break;
                f = std::move(queue_.front());
                queue_.pop_front();
            }
            if (!decoder || h265 != f.h265) {
                h265 = f.h265;
                if (h265) decoder = std::make_unique<H265Decoder>(); else decoder = std::make_unique<H264Decoder>();
                decoderFailed = !decoder->Init();
            }
            if (!decoderFailed && !decoder->Decode(f.data.data(), f.data.size(), onPicture)) {
                // Corrupt or unexpected data: resynchronise on the next key frame.
                Reset();
            }
        }
    }
    CoUninitialize();
}

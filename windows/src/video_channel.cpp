#include "video_channel.h"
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

using Microsoft::WRL::ComPtr;

namespace {

constexpr size_t kMaxBacklog = 10;  // ~330 ms at 30 fps

inline uint8_t Clamp(int v) { return uint8_t(v < 0 ? 0 : v > 255 ? 255 : v); }

// NV12 (BT.601, limited range) -> BGRA
void Nv12ToBgra(const uint8_t* y, const uint8_t* uv, int pitch, int w, int h, uint8_t* out) {
    for (int j = 0; j < h; j++) {
        const uint8_t* yr = y + size_t(j) * pitch;
        const uint8_t* uvr = uv + size_t(j / 2) * pitch;
        uint8_t* o = out + size_t(j) * w * 4;
        for (int i = 0; i < w; i++) {
            int c = (yr[i] - 16) * 298;
            int d = uvr[i & ~1] - 128;
            int e = uvr[(i & ~1) + 1] - 128;
            o[0] = Clamp((c + 516 * d + 128) >> 8);
            o[1] = Clamp((c - 100 * d - 208 * e + 128) >> 8);
            o[2] = Clamp((c + 409 * e + 128) >> 8);
            o[3] = 255;
            o += 4;
        }
    }
}

// Synchronous wrapper around Microsoft's H.264 or H.265 decoder MFT, in low-latency mode.
// H.264 is part of Windows; H.265 comes with the "HEVC Video Extensions" of the Microsoft Store.
class Decoder {
public:
    using PictureFn = std::function<void(const uint8_t* y, const uint8_t* uv, int pitch, int w, int h)>;

    bool Init(bool h265) {
        if (h265 ? !FindH265() : FAILED(CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft_))))
            return false;
        ComPtr<ICodecAPI> codecApi;
        if (SUCCEEDED(mft_.As(&codecApi))) {
            VARIANT v; VariantInit(&v);
            v.vt = VT_UI4; v.ulVal = TRUE;
            codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &v);
        }
        // The H.265 decoder ignores the codec property above: without this it holds back 9 pictures.
        ComPtr<IMFAttributes> attributes;
        if (SUCCEEDED(mft_->GetAttributes(&attributes))) attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
        h265_ = h265;
        ComPtr<IMFMediaType> in;
        MFCreateMediaType(&in);
        in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in->SetGUID(MF_MT_SUBTYPE, h265 ? MFVideoFormat_HEVC : MFVideoFormat_H264);
        MFSetAttributeSize(in.Get(), MF_MT_FRAME_SIZE, h265 ? 1920 : 352, h265 ? 1080 : 240);
        MFSetAttributeRatio(in.Get(), MF_MT_FRAME_RATE, 30, 1);
        in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (FAILED(mft_->SetInputType(0, in.Get(), 0))) return false;
        if (!SetOutputNv12()) return false;
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        return true;
    }

    bool Decode(const uint8_t* data, size_t len, const PictureFn& fn) {
        ComPtr<IMFMediaBuffer> buf;
        // H.265: the start of the next picture (access unit delimiter) tells the decoder that this one
        // is complete; otherwise it waits for the next picture before showing this one.
        static const uint8_t kEnd[] = {0, 0, 0, 1, 0x46, 0x01, 0x50};
        const size_t end = h265_ ? sizeof kEnd : 0;
        if (FAILED(MFCreateMemoryBuffer(DWORD(len + end), &buf))) return false;
        BYTE* p = nullptr;
        buf->Lock(&p, nullptr, nullptr);
        std::memcpy(p, data, len);
        std::memcpy(p + len, kEnd, end);
        buf->Unlock();
        buf->SetCurrentLength(DWORD(len + end));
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
    bool FindH265() {
        MFT_REGISTER_TYPE_INFO in = {MFMediaType_Video, MFVideoFormat_HEVC};
        IMFActivate** list = nullptr;
        UINT32 n = 0;
        if (FAILED(MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &in, nullptr, &list, &n)))
            return false;
        for (UINT32 i = 0; i < n; i++) {
            if (!mft_) list[i]->ActivateObject(IID_PPV_ARGS(&mft_));
            list[i]->Release();
        }
        CoTaskMemFree(list);
        return mft_ != nullptr;
    }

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
            fn(base, base + size_t(pitch) * alignedH, int(pitch), showW_, showH_);
        }
        if (locked2d) b2d->Unlock2D(); else buf->Unlock();
    }

    ComPtr<IMFTransform> mft_;
    ComPtr<IMFSample> outSample_;
    DWORD outSize_ = 0;
    bool h265_ = false;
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
        auto onPicture = [&](const uint8_t* y, const uint8_t* uv, int pitch, int w, int h) {
            if (DebugEnabled()) {
                // Diagnostic: report pictures much darker than the recent average (black flashes).
                long long sum = 0;
                for (int j = 0; j < h; j += 4) for (int i = 0; i < w; i += 4) sum += y[size_t(j) * pitch + i];
                double luma = double(sum) / ((h + 3) / 4 * ((w + 3) / 4));
                if (avgLuma > 30 && luma < avgLuma * 0.5) DebugLog("dark picture: luma %.0f (usual %.0f)", luma, avgLuma);
                avgLuma = avgLuma < 0 ? luma : avgLuma * 0.95 + luma * 0.05;
            }
            bgra.resize(size_t(w) * h * 4);
            Nv12ToBgra(y, uv, pitch, w, h, bgra.data());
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
                decoder = std::make_unique<Decoder>();
                decoderFailed = !decoder->Init(h265);
                h265Missing = decoderFailed && h265;
            }
            if (!decoderFailed && !decoder->Decode(f.data.data(), f.data.size(), onPicture)) {
                // Corrupt or unexpected data: resynchronise on the next key frame.
                Reset();
            }
        }
    }
    CoUninitialize();
}

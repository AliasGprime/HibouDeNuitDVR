// One camera's decode pipeline: a worker thread feeding the Media Foundation H.264 decoder,
// with no jitter buffer. The newest decoded picture (BGRA) is kept for the UI to draw.
// If frames pile up (decoder slower than the stream), the backlog is dropped and decoding
// resumes at the next key frame, so latency never grows. Same policy as the Android app.
// A missing frame (lost by the DVR or the network) would make the decoder show black until the
// next key frame: such gaps are detected and the last good picture stays on screen instead.
#pragma once
#include "h264_gap.h"
#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

class VideoChannel {
public:
    // notifyWnd receives WM_APP_REDRAW (coalesced) when a new picture is ready.
    VideoChannel(HWND notifyWnd, std::atomic<bool>* redrawPending);
    ~VideoChannel();

    void Submit(std::vector<uint8_t>&& data, bool keyFrame, bool h265 = false);
    // Drops queued frames and waits for the next key frame (used when the stream restarts).
    void Reset();
    // Copies the newest picture if it changed since the last call.
    bool TakePicture(std::vector<uint8_t>& bgra, int& width, int& height);

    std::atomic<uint64_t> decodedFrames{0};
    std::atomic<uint64_t> receivedFrames{0};
    std::atomic<bool> decoderFailed{false};
    std::atomic<bool> h265Missing{false};  // Windows has no H.265 decoder (Microsoft Store extension)
    std::atomic<uint64_t> gaps{0};  // missing-frame resynchronisations

private:
    struct Frame { std::vector<uint8_t> data; bool key = false, h265 = false; };
    void Run();

    HWND notifyWnd_;
    std::atomic<bool>* redrawPending_;
    std::thread thread_;
    std::mutex qlock_;
    std::condition_variable qcv_;
    std::deque<Frame> queue_;
    H264GapDetector gapDetector_;
    bool waitingForKey_ = true;
    bool stop_ = false;

    std::mutex plock_;
    std::vector<uint8_t> picture_;
    int picW_ = 0, picH_ = 0;
    bool pictureNew_ = false;
};

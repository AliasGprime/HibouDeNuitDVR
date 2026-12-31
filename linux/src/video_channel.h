// One camera's decode pipeline: a worker thread feeding FFmpeg's H.264/H.265 decoder (built into the
// program, see build.sh), with no jitter buffer. The newest decoded picture (BGRA) is kept for
// the UI to draw. If frames pile up (decoder slower than the stream), the backlog is dropped and
// decoding resumes at the next key frame, so latency never grows. Same policy as the other apps.
// A missing frame (lost by the DVR or the network) would make the decoder show garbage until the
// next key frame: such gaps are detected and the last good picture stays on screen instead.
#pragma once
#include "h264_gap.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

class VideoChannel {
public:
    // `onPicture` is called on the decoder thread when a new picture is ready.
    explicit VideoChannel(std::function<void()> onPicture);
    ~VideoChannel();

    void Submit(std::vector<uint8_t>&& data, bool keyFrame, bool h265 = false);
    // Drops queued frames and waits for the next key frame (used when the stream restarts).
    void Reset();
    // Swaps in the newest picture (BGRA, width*4 bytes per row) if it changed since the last call.
    bool TakePicture(std::vector<uint8_t>& bgra, int& width, int& height);

    std::atomic<uint64_t> decodedFrames{0};
    std::atomic<uint64_t> receivedFrames{0}, receivedBytes{0};
    std::atomic<int> light{50};     // see PictureLight
    std::atomic<bool> decoderFailed{false};
    std::atomic<uint64_t> gaps{0};  // missing-frame resynchronisations

private:
    struct Frame { std::vector<uint8_t> data; bool key = false, h265 = false; };
    void Run();

    std::function<void()> onPicture_;
    std::thread thread_;
    std::mutex qlock_;
    std::condition_variable qcv_;
    std::deque<Frame> queue_;
    H264GapDetector gapDetector_;
    bool waitingForKey_ = true;
    bool flush_ = false;     // decoder state must be cleared before the next frame
    bool stop_ = false;

    std::mutex plock_;
    std::vector<uint8_t> picture_;
    int picW_ = 0, picH_ = 0;
    bool pictureNew_ = false;
};

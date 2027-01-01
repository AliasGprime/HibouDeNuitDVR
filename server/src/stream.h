// One picture (normal or reduced) of one camera: a single connection, kept open, cut into ready-to-send pictures.
#pragma once
#include "config.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// A whole picture as it travels to the viewers: RTP packets in RTSP framing. Shared by all of them, never changed.
// A recorder can later be fed from the same place (Stream::OnFrame has the plain H.264 or H.265 picture).
struct Frame {
    std::string wire;
    bool key = false;
    std::string sdp;                // key pictures only: what describes the video
    std::chrono::steady_clock::time_point at;
};
using FramePtr = std::shared_ptr<const Frame>;

class Stream {
public:
    using Clock = std::chrono::steady_clock;
    using FrameFn = std::function<void(int index, FramePtr)>;

    Stream(int index, const CameraConfig& camera, bool low, FrameFn onFrame);
    ~Stream();
    void Check();                   // about once a second, always from the same thread: watches over the connection
    void Renew() { renew_ = true; } // opens the camera again (its picture size was changed)

    struct Status { std::string text; double fps = 0, kbits = 0; int restarts = 0; };
    Status GetStatus();

    const std::string label, host;
    const bool low;

private:
    void Open();
    void OnState(RtspClient::State state, const std::string& message);
    void OnFrame(std::vector<uint8_t>&& data, bool key, bool h265);

    const int index_;
    const IpCamConfig config_;
    FrameFn onFrame_;
    std::unique_ptr<RtspClient> client_;
    std::atomic<bool> renew_{false};
    std::atomic<int64_t> lastFrame_{0};         // ms of the steady clock
    Clock::time_point opened_, renewed_, measured_;

    // Only on the network thread of client_ (and while it is stopped).
    uint16_t seq_ = 0;
    uint32_t ts_ = 0, lastIn_ = 0;
    Clock::time_point lastAt_;

    std::mutex lock_;                           // what follows
    bool connected_ = false, refused_ = false, everWorked_ = false;
    std::string message_ = "connexion";
    std::string logged_;
    Clock::time_point loggedAt_, refusedAt_;
    int lost_ = 0;
    uint64_t frames_ = 0, bytes_ = 0;
    Status status_;
};

int64_t NowMs();
void Log(const std::string& text);

// Cuts a picture (Annex B) into RTP packets in RTSP framing, channel 0. Exposed for tests.
void Packetize(const std::vector<uint8_t>& au, bool h265, uint32_t ts, uint16_t& seq, std::string& out);
std::string DescribeVideo(const std::vector<uint8_t>& au, bool h265);

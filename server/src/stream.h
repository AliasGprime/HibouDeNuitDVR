// What the viewers can ask for: one picture (normal or reduced) of an IP camera, or one camera of a Swann DVR. A single
// connection to the camera or the DVR, kept open, whose video is cut into ready-to-send pictures.
#pragma once
#include "config.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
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

    Stream(int index, std::string label, std::string path, FrameFn onFrame);
    virtual ~Stream() = default;
    virtual void Check() = 0;       // about once a second, always from the same thread: watches over the connection
    virtual void Renew() {}         // opens the camera again (its picture size was changed)

    struct Status { std::string text; double fps = 0, kbits = 0, keySeconds = 0; int restarts = 0; };
    Status GetStatus();

    const std::string label;
    const std::string path;         // in the address asked by the viewers

protected:
    // The camera's clock (90 kHz) in `time`; 0 = it has none.
    void Picture(std::vector<uint8_t>&& data, bool key, bool h265, uint32_t time);
    void SetState(bool connected, const std::string& message);
    void Measure();
    bool Silent();                  // connected, but nothing comes any more

private:
    const int index_;
    FrameFn onFrame_;
    std::atomic<int64_t> lastFrame_{0};         // ms of the steady clock

    // Only on the network thread.
    uint16_t seq_ = 0;
    uint32_t ts_ = 0, lastIn_ = 0;
    Clock::time_point lastAt_, lastKey_;

    std::mutex lock_;                           // what follows
    bool connected_ = false;
    std::string message_ = "connexion", logged_;
    Clock::time_point loggedAt_, measured_;
    int lost_ = 0;
    uint64_t frames_ = 0, bytes_ = 0;
    Status status_;
};

class CameraStream : public Stream {
public:
    CameraStream(int index, const CameraConfig& camera, bool low, FrameFn onFrame);
    ~CameraStream() override;
    void Check() override;
    void Renew() override { renew_ = true; }

private:
    void Open();
    void OnState(RtspClient::State state, const std::string& message);

    const IpCamConfig config_;
    std::unique_ptr<RtspClient> client_;
    std::atomic<bool> renew_{false}, refused_{false}, everWorked_{false};
    std::atomic<int64_t> refusedAt_{0};
    Clock::time_point renewed_;
};

class SwannDvr;

class SwannStream : public Stream {
public:
    SwannStream(int index, const CameraConfig& dvr, int channel, std::shared_ptr<SwannDvr> connection, FrameFn onFrame);
    ~SwannStream() override;
    void Check() override;

private:
    friend class SwannDvr;
    const int channel_;
    const std::shared_ptr<SwannDvr> connection_;
};

// The connection to a Swann DVR: a single one for all its cameras.
class SwannDvr : private DvrClient::Listener {
public:
    explicit SwannDvr(const CameraConfig& config) : client_(config.Dvr(), this) { client_.Start(); }
    ~SwannDvr() { client_.Stop(); }
    void Add(int channel, SwannStream* stream);
    void Remove(int channel);       // on return, the stream is not used any more
    void Again(int channel) { client_.StartChannel(channel); }

private:
    void OnState(DvrClient::State state, const std::string& message) override;
    void OnFrame(int channel, std::vector<uint8_t>&& data, bool key) override;

    std::mutex lock_;
    std::map<int, SwannStream*> streams_;
    DvrClient client_;
};

int64_t NowMs();
void Log(const std::string& text);

// Cuts a picture (Annex B) into RTP packets in RTSP framing, channel 0. Exposed for tests.
void Packetize(const std::vector<uint8_t>& au, bool h265, uint32_t ts, uint16_t& seq, std::string& out);
std::string DescribeVideo(const std::vector<uint8_t>& au, bool h265);

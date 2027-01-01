// Live video of an IP camera on the local network, over RTSP (RTP carried in the same TCP
// connection). Shared by the Windows and Linux apps. Only ever talks to the configured address.
#pragma once
#include "relay_cameras.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

// What the settings show as the kind of camera; it is told by the path.
enum class IpCamKind { Tapo, XiongMai, Other };

struct IpCamConfig {
    int channel = 0;                // number in the layouts
    std::string name;               // given by the user; empty = "Caméra IP"
    int lens = 0;                   // when last seen: 1 wide, 2 near, 0 not known (XiongMai)
    bool enabled = false;
    bool fromRelay = false;         // added with the relay, and kept as the relay says
    std::string host;               // all strings are UTF-8
    int port = 554;
    std::string user = "admin";
    std::string password;
    bool lowRes = false;            // secondary stream: smaller picture, less work
    int dvrCamera = 0;              // 1 to 16: camera of the DVR at `host`, which does not speak RTSP (relay only)
    std::string path;               // RTSP path for other brands; empty = XiongMai cameras (iCSee, XMEye…)

    IpCamKind Kind() const { return path.empty() ? IpCamKind::XiongMai : path == kTapoPath ? IpCamKind::Tapo : IpCamKind::Other; }
    bool Shown() const { return enabled && !host.empty(); }
    static constexpr const char* kTapoPath = "/stream1";   // "/stream2" is its smaller picture
};

// The user's own DVR (server/): connects once to each camera and gives its picture to all the viewers.
struct RelayConfig {
    bool enabled = false;
    std::string host;               // UTF-8
    int port = 8554;
    std::string user, password;     // its own account, not the one of a camera

    bool Used() const { return enabled && !host.empty(); }
    bool operator==(const RelayConfig& o) const {
        return enabled == o.enabled && host == o.host && port == o.port && user == o.user && password == o.password;
    }
};

// What a relay answers when asked for its cameras.
struct RelayAnswer {
    enum Result { Ok, Absent, Refused, TooOld, Failed } result = Failed;
    std::vector<RelayCamera> cameras;
};
RelayAnswer AskRelay(const RelayConfig& relay);      // takes up to a few seconds

// Rebuilds pictures (Annex B) from RTP packets: H.264 (RFC 6184) or H.265 (RFC 7798).
class RtpVideo {
public:
    using FrameFn = std::function<void(std::vector<uint8_t>&& data, bool keyFrame, bool h265)>;
    RtpVideo(FrameFn fn, bool h265) : fn_(std::move(fn)), h265_(h265) {}
    void SetParameterSets(std::vector<uint8_t> annexB) { params_ = std::move(annexB); }
    void Packet(const uint8_t* p, size_t n);
    uint32_t Timestamp() const { return ts_; }       // of the picture being delivered (90 kHz)

private:
    void Nal(const uint8_t* p, size_t n);
    void Begin(const uint8_t* header);               // 1 byte (H.264) or 2 (H.265)
    void Flush();

    FrameFn fn_;
    bool h265_;
    std::vector<uint8_t> params_, au_;
    bool haveTs_ = false, picture_ = false, key_ = false, sps_ = false, fragment_ = false;
    uint32_t ts_ = 0;
};

class RtspClient {
public:
    enum class State { Connecting, Connected, Disconnected, AuthFailed,
                       Direct };                     // camera of the DVR: to be asked from the DVR itself until the next state
    using StateFn = std::function<void(State, const std::string& message)>;

    // Both callbacks run on the network thread. With a relay, the picture comes from it; the camera itself is used when
    // the relay is off or does not have this camera, until the relay answers again.
    RtspClient(IpCamConfig config, StateFn onState, RtpVideo::FrameFn onFrame, RelayConfig relay = {});
    ~RtspClient();
    void Start();
    void Stop();
    void StopSoon() { running_ = false; }            // without waiting: Start() or Stop() does
    void Renew() { renew_ = true; }                  // the next Start() also makes the relay open the camera again
    bool ViaRelay() const { return viaRelay_; }      // where the picture comes from
    uint32_t FrameTime() const { return frameTime_; }  // in onFrame only: the camera's own clock (90 kHz)

private:
    friend RelayAnswer AskRelay(const RelayConfig& relay);
    struct Response { int status = 0; std::string headers, body; };

    void Run();
    void Session();                                  // one connection; throws std::runtime_error when it ends
    void AwaitRelay();                               // camera of the DVR, while the relay is away
    void UseRelay(bool on);                          // fills target_
    void Connect();
    bool RelayAnswers();                             // tried from time to time while the camera is used directly
    void CloseProbe();
    void Close();
    bool WaitIo(bool write, int ms);
    void SendAll(const std::string& s);
    void Fill();                                     // receives at least one byte into buf_
    void Need(size_t n) { while (buf_.size() < n) Fill(); }
    void SendRequest(const std::string& method, const std::string& url, const std::string& extra);
    Response ReadResponse();
    Response Request(const std::string& method, const std::string& url, const std::string& extra = "");
    std::vector<std::string> Paths() const;

    IpCamConfig config_;
    RelayConfig relay_;
    IpCamConfig target_;                             // where this session connects: the camera or the relay
    std::atomic<bool> viaRelay_{false};
    bool relayDown_ = false, probeRelay_ = false, relaySeen_ = false;
    std::atomic<bool> renew_{false};
    uint32_t frameTime_ = 0;
    intptr_t probe_ = -1;
    StateFn onState_;
    RtpVideo::FrameFn onFrame_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> refused_{false};              // wrong password: this client never tries again
    intptr_t sock_ = -1;
    std::string buf_, realm_, nonce_, session_;
    bool digest_ = false, basic_ = false, qop_ = false;
    int cseq_ = 0;
};

// Exposed for tests.
std::string Md5Hex(const std::string& s);
std::string XmPasswordHash(const std::string& password);

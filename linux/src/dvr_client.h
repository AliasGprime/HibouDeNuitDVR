// Client for the proprietary protocol of the Swann SWDVR-81250H (DVR5208), TCP port 9000.
// See PROTOCOL.md at the root of the repository. Same logic as windows/src/dvr_client.cpp.
#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

struct DvrConfig {
    std::string host = "192.168.1.18";   // UTF-8
    int port = 9000;
    std::string user = "admin";
    std::string password;
    int channels = 8;
    std::set<int> disabled;   // 0-based channels never requested
};

class DvrClient {
public:
    enum class State { Connecting, Connected, Disconnected, AuthFailed };

    struct Listener {
        virtual ~Listener() = default;
        // All callbacks run on the network thread.
        virtual void OnState(State state, const std::string& message) = 0;
        virtual void OnFrame(int channel, std::vector<uint8_t>&& data, bool keyFrame) = 0;
    };

    DvrClient(DvrConfig config, Listener* listener);
    ~DvrClient();

    void Start();
    void Stop();
    // Starts (or restarts, to get a key frame right away) the live stream of a channel.
    void StartChannel(int channel);
    void StopChannel(int channel);

private:
    struct Partial { std::vector<uint8_t> buf; size_t have = 0; bool key = false; };

    void RunLoop();
    bool Login();
    void ReadLoop();
    void OnVideo(int seq, const uint8_t* body, size_t len);
    bool WaitData();
    bool RecvExact(void* dst, size_t n);
    void Send(uint32_t cmd, uint32_t seq, uint32_t arg, const uint8_t* body, size_t len);
    void RequestStart(int channel);   // lock held
    void RequestStop(int channel);    // lock held
    void CloseSocket();
    void SleepWhileRunning(int ms);

    DvrConfig config_;
    Listener* listener_;
    std::thread thread_;
    std::atomic<bool> running_{false};

    std::mutex lock_;                 // guards everything below
    std::atomic<int> sock_{-1};
    bool connected_ = false;
    uint32_t nextSeq_ = 1;
    std::set<int> wanted_;
    std::map<int, int> seqToChannel_;
    std::map<int, int> channelToSeq_;
    std::map<int, Partial> partial_;
    std::mutex sendLock_;
};

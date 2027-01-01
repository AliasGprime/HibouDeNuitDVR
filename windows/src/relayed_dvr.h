// The cameras of the DVR, asked from the user's own relay when there is one, from the DVR itself otherwise (no relay, relay
// off or without this DVR). Takes the place of a DvrClient. Shared by the Windows and Linux apps.
// Include the dvr_client.h of the application before it: each system has its own, and quotes would always find the Windows one.
#pragma once
#include "rtsp_client.h"
#ifdef _WIN32
#include "util.h"
#endif

#include <map>
#include <memory>
#include <mutex>
#include <set>

class RelayedDvr : private DvrClient::Listener {
public:
    RelayedDvr(const DvrConfig& config, const RelayConfig& relay, DvrClient::Listener* listener)
        : config_(config), relay_(relay), listener_(listener), dvr_(config, this) {}
    ~RelayedDvr() { Stop(); }

    void Start() {
        if (!relay_.Used()) StartDvr();
    }

    void Stop() {
        {
            std::lock_guard<std::mutex> g(lock_);
            wanted_.clear();
        }
        for (auto& c : relayed_) c.second->StopSoon();
        relayed_.clear();
        dvr_.Stop();
    }

    void StartChannel(int ch) {
        if (!relay_.Used()) { dvr_.StartChannel(ch); return; }
        {
            std::lock_guard<std::mutex> g(lock_);
            wanted_.insert(ch);
        }
        auto& c = relayed_[ch];
        if (!c) {
            IpCamConfig cam;
            cam.host = Utf8(config_.host);
            cam.dvrCamera = ch + 1;
            c = std::make_unique<RtspClient>(
                cam, [this, ch](RtspClient::State s, const std::string& m) { OnRelay(ch, s, m); },
                [this, ch](std::vector<uint8_t>&& data, bool key, bool) { listener_->OnFrame(ch, std::move(data), key); }, relay_);
        }
        c->Start();
    }

    void StopChannel(int ch) {
        if (!relay_.Used()) { dvr_.StopChannel(ch); return; }
        {
            std::lock_guard<std::mutex> g(lock_);
            wanted_.erase(ch);
            states_.erase(ch);
            if (direct_.erase(ch)) dvr_.StopChannel(ch);
        }
        if (auto c = relayed_.find(ch); c != relayed_.end()) c->second->StopSoon();
    }

    // Where the picture of a camera comes from.
    bool ViaRelay(int ch) {
        std::lock_guard<std::mutex> g(lock_);
        return relay_.Used() && !direct_.count(ch);
    }

private:
    using Text = decltype(DvrConfig::host);          // wide on Windows
    using State = DvrClient::State;
#ifdef _WIN32
    static std::string Utf8(const Text& s) { return ToUtf8(s); }
    static Text Native(const std::string& s) { return FromUtf8(s); }
#else
    static std::string Utf8(const Text& s) { return s; }
    static Text Native(const std::string& s) { return s; }
#endif

    void StartDvr() {
        if (!dvrStarted_.exchange(true)) dvr_.Start();
    }

    // One state for all the cameras: what goes wrong is only told when none of them has a picture.
    void OnRelay(int ch, RtspClient::State s, const std::string& message) {
        std::lock_guard<std::mutex> g(lock_);                // also while telling, to keep the states in order
        if (!wanted_.count(ch)) return;
        if (s == RtspClient::State::Direct) {
            states_.erase(ch);
            direct_.insert(ch);
            dvr_.StartChannel(ch);
            StartDvr();
            // Already connected when its cameras come back on screen: replaces what the relay's side just told.
            if (dvrTold_) listener_->OnState(dvrState_, dvrMessage_);
            return;
        }
        if (direct_.erase(ch)) dvr_.StopChannel(ch);         // the relay is back
        states_[ch] = s;
        if (!direct_.empty()) return;                        // the DVR itself tells its state
        for (const auto& other : states_) if (other.second == RtspClient::State::Connected) s = other.second;
        if (s == RtspClient::State::Connected) listener_->OnState(State::Connected, Text());
        else listener_->OnState(s == RtspClient::State::Connecting ? State::Connecting : State::Disconnected, Native(message));
    }

    // From the DVR itself.
    void OnState(State state, const Text& message) override {
        std::lock_guard<std::mutex> g(lock_);
        dvrTold_ = true;
        dvrState_ = state;
        dvrMessage_ = message;
        if (!relay_.Used() || !direct_.empty()) listener_->OnState(state, message);
    }
    void OnFrame(int ch, std::vector<uint8_t>&& data, bool key) override { listener_->OnFrame(ch, std::move(data), key); }

    const DvrConfig config_;
    const RelayConfig relay_;
    DvrClient::Listener* const listener_;
    std::atomic<bool> dvrStarted_{false};
    std::mutex lock_;                                // what follows
    std::set<int> wanted_, direct_;
    std::map<int, RtspClient::State> states_;
    // Last state of the DVR itself, which only tells it when it changes.
    bool dvrTold_ = false;
    State dvrState_ = State::Connecting;
    Text dvrMessage_;
    DvrClient dvr_;
    std::map<int, std::unique_ptr<RtspClient>> relayed_;   // only touched by the thread of the window; stopped first
};

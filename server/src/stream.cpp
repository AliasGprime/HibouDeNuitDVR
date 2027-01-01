#include "stream.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

constexpr size_t kPayload = 1400;
constexpr int kSilentMs = 20000;            // the client has its own limits (8 to 10 s); this is the last resort

// Calls fn for each unit of a picture (Annex B).
template <typename Fn>
void ForEachNal(const std::vector<uint8_t>& au, Fn fn) {
    const uint8_t* d = au.data();
    const size_t n = au.size();
    size_t start = SIZE_MAX;
    for (size_t i = 0; i + 3 <= n;) {
        // memchr goes from one 1 to the next, much faster than looking at every byte on a slow processor.
        const auto* one = static_cast<const uint8_t*>(std::memchr(d + i, 1, n - i));
        if (!one) break;
        i = size_t(one - d) + 1;
        if (i < 3 || one[-1] || one[-2]) continue;
        size_t end = i - 3;
        if (start != SIZE_MAX) {
            while (end > start && d[end - 1] == 0) end--;
            if (end > start) fn(d + start, end - start);
        }
        start = i;
    }
    size_t end = n;
    while (start != SIZE_MAX && end > start && d[end - 1] == 0) end--;      // the DVR fills its pictures with zeros
    if (start != SIZE_MAX && end > start) fn(d + start, end - start);
}

int NalType(const uint8_t* p, bool h265) { return h265 ? p[0] >> 1 & 63 : p[0] & 31; }

std::string Base64(const uint8_t* p, size_t n) {
    static const char* set = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = uint32_t(p[i]) << 16 | (i + 1 < n ? p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        out += set[v >> 18 & 63];
        out += set[v >> 12 & 63];
        out += i + 1 < n ? set[v >> 6 & 63] : '=';
        out += i + 2 < n ? set[v & 63] : '=';
    }
    return out;
}

}  // namespace

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void Log(const std::string& text) {
    std::printf("%s\n", text.c_str());
    std::fflush(stdout);
}

void Packetize(const std::vector<uint8_t>& au, bool h265, uint32_t ts, uint16_t& seq, std::string& out) {
    out.reserve(out.size() + au.size() + (au.size() / kPayload + 8) * 24);
    const size_t hdr = h265 ? 2 : 1;
    size_t lastPacket = SIZE_MAX;
    auto packet = [&](const uint8_t* head, size_t headLen, const uint8_t* p, size_t n) {
        const size_t len = 12 + headLen + n;
        lastPacket = out.size();
        const uint8_t h[16] = {'$', 0, uint8_t(len >> 8), uint8_t(len), 0x80, 96, uint8_t(seq >> 8), uint8_t(seq),
                               uint8_t(ts >> 24), uint8_t(ts >> 16), uint8_t(ts >> 8), uint8_t(ts), 'H', 'D', 'N', 1};
        seq++;
        out.append(reinterpret_cast<const char*>(h), sizeof h);
        out.append(reinterpret_cast<const char*>(head), headLen);
        out.append(reinterpret_cast<const char*>(p), n);
    };
    ForEachNal(au, [&](const uint8_t* p, size_t n) {
        if (n <= hdr) return;
        if (n <= kPayload) { packet(nullptr, 0, p, n); return; }
        const int type = NalType(p, h265);
        for (size_t off = hdr; off < n;) {
            const size_t part = std::min(kPayload, n - off);
            const uint8_t edge = uint8_t((off == hdr ? 0x80 : 0) | (off + part == n ? 0x40 : 0));
            if (h265) {
                const uint8_t head[3] = {uint8_t((p[0] & 0x81) | 49 << 1), p[1], uint8_t(edge | type)};
                packet(head, 3, p + off, part);
            } else {
                const uint8_t head[2] = {uint8_t((p[0] & 0xE0) | 28), uint8_t(edge | type)};
                packet(head, 2, p + off, part);
            }
            off += part;
        }
    });
    if (lastPacket != SIZE_MAX) out[lastPacket + 5] = char(0x80 | 96);      // marker: end of the picture
}

std::string DescribeVideo(const std::vector<uint8_t>& au, bool h265) {
    std::string vps, sps, pps, profile;
    ForEachNal(au, [&](const uint8_t* p, size_t n) {
        const int t = NalType(p, h265);
        if (h265 && t == 32 && vps.empty()) vps = Base64(p, n);
        if (t == (h265 ? 33 : 7) && sps.empty()) {
            sps = Base64(p, n);
            if (!h265 && n >= 4) {
                char b[8];
                std::snprintf(b, sizeof b, "%02X%02X%02X", p[1], p[2], p[3]);
                profile = b;
            }
        }
        if (t == (h265 ? 34 : 8) && pps.empty()) pps = Base64(p, n);
    });
    if (sps.empty() || pps.empty()) return "";
    std::string s = "v=0\r\no=- 1 1 IN IP4 0.0.0.0\r\ns=HibouDeNuitDVR\r\nc=IN IP4 0.0.0.0\r\nt=0 0\r\na=control:*\r\na=range:npt=now-\r\n"
                    "m=video 0 RTP/AVP 96\r\n";
    if (h265) s += "a=rtpmap:96 H265/90000\r\na=fmtp:96 sprop-vps=" + vps + ";sprop-sps=" + sps + ";sprop-pps=" + pps + "\r\n";
    else s += "a=rtpmap:96 H264/90000\r\na=fmtp:96 packetization-mode=1;profile-level-id=" + profile + ";sprop-parameter-sets=" + sps + "," + pps + "\r\n";
    return s + "a=control:trackID=0\r\n";
}

// ---------------------------------------------------------------- what all the sources share

Stream::Stream(int index, std::string l, std::string p, FrameFn onFrame)
    : label(std::move(l)), path(std::move(p)), index_(index), onFrame_(std::move(onFrame)), measured_(Clock::now()) {}

void Stream::SetState(bool connected, const std::string& message) {
    std::string log;
    {
        std::lock_guard<std::mutex> g(lock_);
        const auto now = Clock::now();
        if (connected) lastFrame_ = NowMs();
        if (connected_ && !connected) lost_++;
        connected_ = connected;
        message_ = message;
        // A camera that stays away is told once, then twice a day, not every 3 seconds.
        if (message_ != logged_ || now - loggedAt_ > std::chrono::hours(12)) log = logged_ = message_;
        if (!log.empty()) loggedAt_ = now;
    }
    if (!log.empty()) Log(label + " : " + log);
}

void Stream::Picture(std::vector<uint8_t>&& data, bool key, bool h265, uint32_t time) {
    const auto now = Clock::now();
    lastFrame_ = NowMs();
    // The clock of the camera, made continuous across reconnections and jumps.
    const int64_t elapsed = lastAt_ == Clock::time_point() ? 0 : std::chrono::duration_cast<std::chrono::microseconds>(now - lastAt_).count() * 9 / 100;
    const int64_t step = time ? int32_t(time - lastIn_) : 0;
    ts_ += uint32_t(step > 0 && std::llabs(step - elapsed) < 5 * 90000 ? step : elapsed > 0 ? elapsed : 1);
    lastIn_ = time;
    lastAt_ = now;

    auto f = std::make_shared<Frame>();
    f->key = key;
    f->at = now;
    if (key) f->sdp = DescribeVideo(data, h265);
    Packetize(data, h265, ts_, seq_, f->wire);
    {
        std::lock_guard<std::mutex> g(lock_);
        frames_++;
        bytes_ += data.size();
        if (key) {
            if (lastKey_ != Clock::time_point()) status_.keySeconds = std::chrono::duration<double>(now - lastKey_).count();
            lastKey_ = now;
        }
    }
    if (!f->wire.empty()) onFrame_(index_, std::move(f));
}

void Stream::Measure() {
    const auto now = Clock::now();
    std::lock_guard<std::mutex> g(lock_);
    const double s = std::chrono::duration<double>(now - measured_).count();
    if (s < 5) return;
    status_.fps = double(frames_) / s;
    status_.kbits = double(bytes_) * 8 / 1000 / s;
    frames_ = bytes_ = 0;
    measured_ = now;
}

bool Stream::Silent() {
    std::lock_guard<std::mutex> g(lock_);
    return connected_ && NowMs() - lastFrame_ > kSilentMs;
}

Stream::Status Stream::GetStatus() {
    std::lock_guard<std::mutex> g(lock_);
    Status s = status_;
    s.text = message_;
    s.restarts = lost_;
    return s;
}

// ---------------------------------------------------------------- IP camera

CameraStream::CameraStream(int index, const CameraConfig& camera, bool low, FrameFn onFrame)
    : Stream(index, (camera.name.empty() ? camera.host : camera.name) + (low ? ", image réduite" : ", image normale"),
             "/" + camera.host + (low ? "/2" : "/1"), std::move(onFrame)),
      config_(camera.Stream(low)), renewed_(Clock::now() - std::chrono::hours(1)) {
    Open();
}

// Stop() before letting go of the client: its thread still uses client_ until then.
CameraStream::~CameraStream() { client_->Stop(); }

void CameraStream::Open() {
    if (client_) client_->Stop();
    client_ = std::make_unique<RtspClient>(
        config_, [this](RtspClient::State s, const std::string& m) { OnState(s, m); },
        [this](std::vector<uint8_t>&& data, bool key, bool h265) { Picture(std::move(data), key, h265, client_->FrameTime()); });
    client_->Start();
}

void CameraStream::OnState(RtspClient::State state, const std::string& message) {
    if (state == RtspClient::State::Connecting) return;      // says nothing new
    if (state == RtspClient::State::Connected) { everWorked_ = true; SetState(true, "image reçue"); return; }
    SetState(false, message);
    if (state == RtspClient::State::AuthFailed) { refusedAt_ = NowMs(); refused_ = true; }
}

void CameraStream::Check() {
    Measure();
    bool reopen = false;
    if (refused_) {
        // Cameras lock the account after a few wrong passwords: rare tries, unless it used to work (a camera that is just
        // starting can refuse a good password).
        reopen = NowMs() - refusedAt_ > (everWorked_ ? 2 : 20) * 60000;
    } else if (Silent()) {
        SetState(false, "aucune image depuis 20 s, nouvelle connexion");
        reopen = true;
    }
    if (renew_.exchange(false) && Clock::now() - renewed_ > std::chrono::seconds(10)) {
        renewed_ = Clock::now();
        Log(label + " : nouvelle connexion demandée par une application");
        reopen = true;
    }
    if (reopen) { refused_ = false; Open(); }
}

// ---------------------------------------------------------------- Swann DVR

SwannStream::SwannStream(int index, const CameraConfig& dvr, int channel, std::shared_ptr<SwannDvr> connection, FrameFn onFrame)
    : Stream(index, (dvr.name.empty() ? "Swann" : dvr.name) + ", caméra " + std::to_string(channel + 1),
             "/" + dvr.host + "/canal" + std::to_string(channel + 1), std::move(onFrame)),
      channel_(channel), connection_(std::move(connection)) {
    connection_->Add(channel_, this);
}

SwannStream::~SwannStream() { connection_->Remove(channel_); }

void SwannStream::Check() {
    Measure();
    if (!Silent()) return;
    SetState(false, "aucune image depuis 20 s, nouvelle demande");
    connection_->Again(channel_);
}

void SwannDvr::Add(int channel, SwannStream* stream) {
    {
        std::lock_guard<std::mutex> g(lock_);
        streams_[channel] = stream;
    }
    client_.StartChannel(channel);
}

void SwannDvr::Remove(int channel) {
    client_.StopChannel(channel);
    std::lock_guard<std::mutex> g(lock_);
    streams_.erase(channel);
}

void SwannDvr::OnState(DvrClient::State state, const std::string& message) {
    if (state == DvrClient::State::Connecting || state == DvrClient::State::Connected) return;   // the pictures will tell
    std::lock_guard<std::mutex> g(lock_);
    for (auto& s : streams_) s.second->SetState(false, state == DvrClient::State::AuthFailed ? "connexion refusée par le Swann" : message);
}

void SwannDvr::OnFrame(int channel, std::vector<uint8_t>&& data, bool key) {
    std::lock_guard<std::mutex> g(lock_);
    const auto s = streams_.find(channel);
    if (s == streams_.end()) return;
    if (key) s->second->SetState(true, "image reçue");
    s->second->Picture(std::move(data), key, false, 0);
}

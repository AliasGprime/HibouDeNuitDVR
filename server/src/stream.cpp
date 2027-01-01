#include "stream.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

constexpr size_t kPayload = 1400;
constexpr int kSilentMs = 20000;            // the client has its own limits (8 to 10 s); this is the last resort

// Calls fn for each unit of a picture made by RtpVideo (4-byte start codes).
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
    if (start != SIZE_MAX && start < n) fn(d + start, n - start);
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

// ---------------------------------------------------------------- one connection to the camera

Stream::Stream(int index, const CameraConfig& camera, bool lowPicture, FrameFn onFrame)
    : label((camera.name.empty() ? camera.host : camera.name) + (lowPicture ? ", image réduite" : ", image normale")),
      host(camera.host), low(lowPicture), index_(index), config_(camera.Stream(lowPicture)), onFrame_(std::move(onFrame)),
      renewed_(Clock::now() - std::chrono::hours(1)), measured_(Clock::now()) {
    Open();
}

// Stop() before letting go of the client: its thread still uses client_ until then.
Stream::~Stream() { client_->Stop(); }

void Stream::Open() {
    if (client_) client_->Stop();
    opened_ = Clock::now();
    lastFrame_ = NowMs();
    client_ = std::make_unique<RtspClient>(
        config_, [this](RtspClient::State s, const std::string& m) { OnState(s, m); },
        [this](std::vector<uint8_t>&& data, bool key, bool h265) { OnFrame(std::move(data), key, h265); });
    client_->Start();
}

void Stream::OnState(RtspClient::State state, const std::string& message) {
    std::string log;
    {
        std::lock_guard<std::mutex> g(lock_);
        const auto now = Clock::now();
        if (state == RtspClient::State::Connecting) return;      // says nothing new
        if (state == RtspClient::State::Connected) {
            connected_ = everWorked_ = true;
            message_ = "image reçue";
        } else {
            if (connected_) lost_++;
            connected_ = false;
            message_ = message;
            if (state == RtspClient::State::AuthFailed) { refused_ = true; refusedAt_ = now; }
        }
        // A camera that stays away is told once, then twice a day, not every 3 seconds.
        if (message_ != logged_ || now - loggedAt_ > std::chrono::hours(12)) log = logged_ = message_;
        if (!log.empty()) loggedAt_ = now;
    }
    if (!log.empty()) Log(label + " : " + log);
}

void Stream::OnFrame(std::vector<uint8_t>&& data, bool key, bool h265) {
    const auto now = Clock::now();
    lastFrame_ = NowMs();
    // The clock of the camera, made continuous across reconnections and jumps.
    const uint32_t in = client_->FrameTime();
    const int64_t elapsed = lastAt_ == Clock::time_point() ? 0 : std::chrono::duration_cast<std::chrono::microseconds>(now - lastAt_).count() * 9 / 100;
    const int64_t step = int32_t(in - lastIn_);
    ts_ += uint32_t(step > 0 && std::llabs(step - elapsed) < 5 * 90000 ? step : elapsed > 0 ? elapsed : 1);
    lastIn_ = in;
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
    }
    if (!f->wire.empty()) onFrame_(index_, std::move(f));
}

void Stream::Check() {
    const auto now = Clock::now();
    bool reopen = false;
    std::string why;
    {
        std::lock_guard<std::mutex> g(lock_);
        const double s = std::chrono::duration<double>(now - measured_).count();
        if (s >= 5) {
            status_.fps = double(frames_) / s;
            status_.kbits = double(bytes_) * 8 / 1000 / s;
            frames_ = bytes_ = 0;
            measured_ = now;
        }
        if (refused_) {
            // Cameras lock the account after a few wrong passwords: rare tries, unless it used to work (a camera that is
            // just starting can refuse a good password).
            if (now - refusedAt_ > (everWorked_ ? std::chrono::minutes(2) : std::chrono::minutes(20))) { refused_ = false; reopen = true; }
        } else if (connected_ && NowMs() - lastFrame_ > kSilentMs) {
            reopen = true;
            connected_ = false;
            lost_++;
            why = "aucune image depuis 20 s, nouvelle connexion";
        }
    }
    if (renew_.exchange(false) && now - renewed_ > std::chrono::seconds(10)) {
        renewed_ = now;
        reopen = true;
        why = "nouvelle connexion demandée par une application";
    }
    if (!why.empty()) Log(label + " : " + why);
    if (reopen) Open();
}

Stream::Status Stream::GetStatus() {
    std::lock_guard<std::mutex> g(lock_);
    Status s = status_;
    s.text = message_;
    s.restarts = lost_;
    return s;
}

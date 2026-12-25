#include "dvr_client.h"
#include "util.h"

#include <ws2tcpip.h>
#include <bcrypt.h>
#include <chrono>
#include <cstring>

namespace {

constexpr uint32_t kMagic = 0x0ABCDEF0;
constexpr size_t kHeader = 20;
constexpr uint32_t kCmdLogin = 0x01;
constexpr uint32_t kCmdLiveStart = 0x03;
constexpr uint32_t kCmdLiveStop = 0x04;
constexpr uint32_t kStatusOk = 200;
constexpr size_t kLoginBody = 1792;
constexpr size_t kMaxBody = 4 * 1024 * 1024;

uint32_t Le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24); }
void PutLe32(uint8_t* p, uint32_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); p[2] = uint8_t(v >> 16); p[3] = uint8_t(v >> 24); }

// The DVR expects uppercase hex MD5, truncated to 31 chars + NUL, in a 32-byte field.
void HashField(const std::wstring& s, uint8_t* out32) {
    std::string utf8 = ToUtf8(s);
    uint8_t md5[16] = {};
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_MD5_ALGORITHM, nullptr, 0) == 0) {
        BCryptHash(alg, nullptr, 0, (PUCHAR)utf8.data(), (ULONG)utf8.size(), md5, sizeof(md5));
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    static const char* hex = "0123456789ABCDEF";
    std::memset(out32, 0, 32);
    for (int i = 0; i < 31; i++) out32[i] = hex[(md5[i / 2] >> ((i % 2) ? 0 : 4)) & 15];
}

}  // namespace

DvrClient::DvrClient(DvrConfig config, Listener* listener) : config_(std::move(config)), listener_(listener) {}

DvrClient::~DvrClient() { Stop(); }

void DvrClient::Start() {
    if (running_) return;
    running_ = true;
    thread_ = std::thread([this] { RunLoop(); });
}

void DvrClient::Stop() {
    if (!running_.exchange(false)) {
        if (thread_.joinable()) thread_.join();
        return;
    }
    CloseSocket();
    if (thread_.joinable()) thread_.join();
}

void DvrClient::StartChannel(int channel) {
    std::lock_guard<std::mutex> g(lock_);
    wanted_.insert(channel);
    if (connected_) RequestStart(channel);
}

void DvrClient::StopChannel(int channel) {
    std::lock_guard<std::mutex> g(lock_);
    wanted_.erase(channel);
    if (connected_) RequestStop(channel);
}

void DvrClient::RequestStart(int channel) {
    if (channelToSeq_.count(channel)) RequestStop(channel);
    int seq = int(nextSeq_++);
    seqToChannel_[seq] = channel;
    channelToSeq_[channel] = seq;
    // u32 channel, u32 stream handle (unique per stream, we use the seq), 8 bytes 0.
    uint8_t body[16] = {};
    PutLe32(body, uint32_t(channel));
    PutLe32(body + 4, uint32_t(seq));
    Send(kCmdLiveStart, uint32_t(seq), 0, body, sizeof(body));
}

void DvrClient::RequestStop(int channel) {
    auto it = channelToSeq_.find(channel);
    if (it == channelToSeq_.end()) return;
    int seq = it->second;
    channelToSeq_.erase(it);
    seqToChannel_.erase(seq);
    partial_.erase(seq);
    uint8_t body[16] = {};
    PutLe32(body, uint32_t(channel));
    PutLe32(body + 4, uint32_t(seq));
    Send(kCmdLiveStop, uint32_t(seq), 0, body, sizeof(body));
}

void DvrClient::Send(uint32_t cmd, uint32_t seq, uint32_t arg, const uint8_t* body, size_t len) {
    std::vector<uint8_t> msg(kHeader + len);
    PutLe32(&msg[0], kMagic);
    PutLe32(&msg[4], cmd);
    PutLe32(&msg[8], uint32_t(len));
    PutLe32(&msg[12], seq);
    PutLe32(&msg[16], arg);
    if (len) std::memcpy(&msg[kHeader], body, len);
    std::lock_guard<std::mutex> g(sendLock_);
    SOCKET s = sock_;
    if (s == INVALID_SOCKET) return;
    size_t off = 0;
    while (off < msg.size()) {
        int n = send(s, (const char*)msg.data() + off, int(msg.size() - off), 0);
        if (n <= 0) return;  // the reader will notice the broken connection
        off += size_t(n);
    }
}

void DvrClient::CloseSocket() {
    std::lock_guard<std::mutex> g(sendLock_);
    if (sock_ != INVALID_SOCKET) {
        shutdown(sock_, SD_BOTH);
        closesocket(sock_);
        sock_ = INVALID_SOCKET;
    }
}

// Waits for data. 10 s of silence mean a dead connection, but only while a camera is requested:
// with only the IP camera on screen, the DVR has nothing to send.
bool DvrClient::WaitData() {
    auto quietSince = std::chrono::steady_clock::now();
    while (running_) {
        pollfd p = {};
        p.fd = sock_;
        p.events = POLLIN;
        if (WSAPoll(&p, 1, 500) != 0) return true;   // data, or an error that recv will report
        const auto now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> g(lock_);
        if (connected_ && wanted_.empty()) quietSince = now;
        else if (now - quietSince >= std::chrono::seconds(10)) return false;
    }
    return false;
}

bool DvrClient::RecvExact(void* dst, size_t n) {
    uint8_t* p = static_cast<uint8_t*>(dst);
    while (n > 0) {
        SOCKET s = sock_;
        if (s == INVALID_SOCKET || !WaitData()) return false;
        int r = recv(s, (char*)p, int(n > 1 << 20 ? 1 << 20 : n), 0);
        if (r <= 0) return false;
        p += r;
        n -= size_t(r);
    }
    return true;
}

static SOCKET ConnectWithTimeout(const std::wstring& host, int port, int timeoutMs, std::wstring& err) {
    ADDRINFOW hints = {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    ADDRINFOW* res = nullptr;
    std::wstring portStr = std::to_wstring(port);
    if (GetAddrInfoW(host.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
        err = L"adresse introuvable";
        return INVALID_SOCKET;
    }
    SOCKET result = INVALID_SOCKET;
    for (ADDRINFOW* ai = res; ai && result == INVALID_SOCKET; ai = ai->ai_next) {
        SOCKET s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
        connect(s, ai->ai_addr, int(ai->ai_addrlen));
        fd_set w, e;
        FD_ZERO(&w); FD_ZERO(&e); FD_SET(s, &w); FD_SET(s, &e);
        timeval tv = {timeoutMs / 1000, (timeoutMs % 1000) * 1000};
        if (select(0, nullptr, &w, &e, &tv) > 0 && FD_ISSET(s, &w)) {
            nb = 0;
            ioctlsocket(s, FIONBIO, &nb);
            result = s;
        } else {
            closesocket(s);
            err = L"le DVR ne répond pas";
        }
    }
    FreeAddrInfoW(res);
    return result;
}

void DvrClient::RunLoop() {
    DWORD backoff = 500;
    while (running_) {
        listener_->OnState(State::Connecting, L"");
        std::wstring err;
        SOCKET s = ConnectWithTimeout(config_.host, config_.port, 5000, err);
        if (s != INVALID_SOCKET) {
            BOOL one = TRUE;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
            int rcvbuf = 1 << 20;
            setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char*)&rcvbuf, sizeof(rcvbuf));
            DWORD timeout = 10000;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));
            { std::lock_guard<std::mutex> g(sendLock_); sock_ = s; }

            if (!Login()) {
                if (running_) listener_->OnState(State::AuthFailed, L"");
                CloseSocket();
                for (int i = 0; i < 100 && running_; i++) Sleep(100);
                continue;
            }
            {
                std::lock_guard<std::mutex> g(lock_);
                connected_ = true;
                seqToChannel_.clear(); channelToSeq_.clear(); partial_.clear();
                for (int ch : std::set<int>(wanted_)) RequestStart(ch);
            }
            listener_->OnState(State::Connected, L"");
            backoff = 500;
            ReadLoop();
            err = L"connexion interrompue";
        }
        { std::lock_guard<std::mutex> g(lock_); connected_ = false; }
        CloseSocket();
        if (!running_) break;
        listener_->OnState(State::Disconnected, err);
        for (DWORD t = 0; t < backoff && running_; t += 100) Sleep(100);
        backoff = backoff * 2 > 5000 ? 5000 : backoff * 2;
    }
}

bool DvrClient::Login() {
    std::vector<uint8_t> body(kLoginBody, 0);
    HashField(config_.user, &body[0]);
    HashField(config_.password, &body[32]);
    Send(kCmdLogin, 0, 0, body.data(), body.size());
    uint8_t h[kHeader];
    if (!RecvExact(h, kHeader) || Le32(h) != kMagic) return false;
    uint32_t len = Le32(h + 8);
    if (len > kMaxBody) return false;
    std::vector<uint8_t> skip(len);
    if (len && !RecvExact(skip.data(), len)) return false;
    return Le32(h + 4) == kCmdLogin && Le32(h + 16) == kStatusOk;
}

void DvrClient::ReadLoop() {
    std::vector<uint8_t> body(64 * 1024);
    uint8_t h[kHeader];
    while (running_) {
        if (!RecvExact(h, kHeader)) return;
        if (Le32(h) != kMagic) return;
        uint32_t cmd = Le32(h + 4), len = Le32(h + 8), seq = Le32(h + 12);
        if (len > kMaxBody) return;
        if (len > body.size()) body.resize(len);
        if (len && !RecvExact(body.data(), len)) return;
        if (cmd == kCmdLiveStart && len > 16) OnVideo(int(seq), body.data(), len);
        // other messages (0x06 stream info, 0x5b/0x5c status pushes): ignored
    }
}

// Video body: "Nkdc" "H264" u32 dataLen u32 extLen u32 timestamp u32 0, ext bytes, H.264 data.
// Big frames continue in following messages with the same seq and no frame header.
// "Nkdc" + "H264": N = channel digit, k = '0' for a key frame.
static bool IsFrameHeader(const uint8_t* b, size_t len) {
    return len >= 24 && b[2] == 'd' && b[3] == 'c' && b[4] == 'H' && b[5] == '2' && b[6] == '6' && b[7] == '4';
}

void DvrClient::OnVideo(int seq, const uint8_t* body, size_t len) {
    int channel;
    {
        std::vector<uint8_t> done;
        bool doneKey = false;
        {
            std::lock_guard<std::mutex> g(lock_);
            auto it = seqToChannel_.find(seq);
            if (it == seqToChannel_.end()) return;
            channel = it->second;
            auto p = partial_.find(seq);
            if (p != partial_.end() && IsFrameHeader(body, len)) {
                // The DVR gave up on the unfinished frame and started a new one: drop the partial one
                // (the decoder side notices the missing frame and waits for the next key frame).
                DebugLog("ch %d: incomplete frame abandoned", it->second);
                partial_.erase(p);
                p = partial_.end();
            }
            if (p != partial_.end()) {
                Partial& part = p->second;
                size_t n = std::min(len, part.buf.size() - part.have);
                std::memcpy(part.buf.data() + part.have, body, n);
                part.have += n;
                if (part.have < part.buf.size()) return;
                done = std::move(part.buf);
                doneKey = part.key;
                partial_.erase(p);
            }
        }
        if (!done.empty()) {
            listener_->OnFrame(channel, std::move(done), doneKey);
            return;
        }
    }
    if (!IsFrameHeader(body, len)) return;
    uint32_t dataLen = Le32(body + 8), ext = Le32(body + 12);
    if (dataLen == 0 || dataLen > kMaxBody || ext > 1024) return;
    bool key = body[1] == '0';
    size_t start = 24 + ext;
    size_t avail = len > start ? len - start : 0;
    std::vector<uint8_t> frame(dataLen);
    size_t n = std::min<size_t>(avail, dataLen);
    std::memcpy(frame.data(), body + start, n);
    if (n >= dataLen) {
        listener_->OnFrame(channel, std::move(frame), key);
    } else {
        std::lock_guard<std::mutex> g(lock_);
        Partial part;
        part.buf = std::move(frame);
        part.have = n;
        part.key = key;
        partial_[seq] = std::move(part);
    }
}

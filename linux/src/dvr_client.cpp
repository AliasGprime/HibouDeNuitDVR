#include "dvr_client.h"
#include "util.h"

#include <QCryptographicHash>
#include <QByteArray>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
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
void HashField(const std::string& utf8, uint8_t* out32) {
    QByteArray md5 = QCryptographicHash::hash(QByteArray::fromStdString(utf8), QCryptographicHash::Md5);
    static const char* hex = "0123456789ABCDEF";
    std::memset(out32, 0, 32);
    for (int i = 0; i < 31; i++) out32[i] = uint8_t(hex[(uint8_t(md5[i / 2]) >> ((i % 2) ? 0 : 4)) & 15]);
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
    running_ = false;
    // Unblocks a recv() in progress; the network thread closes the socket itself.
    {
        std::lock_guard<std::mutex> g(sendLock_);
        int s = sock_;
        if (s >= 0) shutdown(s, SHUT_RDWR);
    }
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
    int s = sock_;
    if (s < 0) return;
    size_t off = 0;
    while (off < msg.size()) {
        ssize_t n = send(s, msg.data() + off, msg.size() - off, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;  // the reader will notice the broken connection
        off += size_t(n);
    }
}

// Network thread only.
void DvrClient::CloseSocket() {
    std::lock_guard<std::mutex> g(sendLock_);
    int s = sock_.exchange(-1);
    if (s >= 0) {
        shutdown(s, SHUT_RDWR);
        close(s);
    }
}

void DvrClient::SleepWhileRunning(int ms) {
    for (int t = 0; t < ms && running_; t += 100) std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

// Waits for data. 10 s of silence mean a dead connection, but only while a camera is requested:
// with only the IP camera on screen, the DVR has nothing to send.
bool DvrClient::WaitData() {
    auto quietSince = std::chrono::steady_clock::now();
    while (running_) {
        pollfd p = {};
        p.fd = sock_;
        p.events = POLLIN;
        if (poll(&p, 1, 500) != 0) return true;   // data, or an error that recv will report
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
        int s = sock_;
        if (s < 0 || !WaitData()) return false;
        ssize_t r = recv(s, p, n > (1 << 20) ? (1 << 20) : n, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        p += r;
        n -= size_t(r);
    }
    return true;
}

// Connects with a timeout, giving up early when `running` turns false.
static int ConnectWithTimeout(const std::string& host, int port, int timeoutMs, const std::atomic<bool>& running,
                              std::string& err) {
    addrinfo hints = {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* res = nullptr;
    std::string portStr = std::to_string(port);
    if (getaddrinfo(host.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
        err = "adresse introuvable";
        return -1;
    }
    int result = -1;
    err = "le DVR ne répond pas";
    for (addrinfo* ai = res; ai && result < 0 && running; ai = ai->ai_next) {
        int s = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
        if (s < 0) continue;
        int flags = fcntl(s, F_GETFL, 0);
        fcntl(s, F_SETFL, flags | O_NONBLOCK);
        int rc = connect(s, ai->ai_addr, ai->ai_addrlen);
        bool ok = rc == 0;
        if (!ok && errno == EINPROGRESS) {
            for (int waited = 0; waited < timeoutMs && running; waited += 100) {
                pollfd pfd = {s, POLLOUT, 0};
                int pr = poll(&pfd, 1, 100);
                if (pr > 0) {
                    int soerr = 0;
                    socklen_t sl = sizeof(soerr);
                    getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &sl);
                    ok = soerr == 0;
                    if (soerr == ECONNREFUSED) err = "connexion refusée par le DVR";
                    break;
                }
            }
        }
        if (ok) {
            fcntl(s, F_SETFL, flags & ~O_NONBLOCK);
            result = s;
        } else {
            close(s);
        }
    }
    freeaddrinfo(res);
    return result;
}

void DvrClient::RunLoop() {
    int backoff = 500;
    while (running_) {
        listener_->OnState(State::Connecting, "");
        std::string err;
        int s = ConnectWithTimeout(config_.host, config_.port, 5000, running_, err);
        if (s >= 0) {
            int one = 1;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
            int rcvbuf = 1 << 20;
            setsockopt(s, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
            timeval tv = {10, 0};
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            { std::lock_guard<std::mutex> g(sendLock_); sock_ = s; }

            if (!Login()) {
                if (running_) listener_->OnState(State::AuthFailed, "");
                CloseSocket();
                SleepWhileRunning(10000);
                continue;
            }
            {
                std::lock_guard<std::mutex> g(lock_);
                connected_ = true;
                seqToChannel_.clear(); channelToSeq_.clear(); partial_.clear();
                for (int ch : std::set<int>(wanted_)) RequestStart(ch);
            }
            listener_->OnState(State::Connected, "");
            backoff = 500;
            ReadLoop();
            err = "connexion interrompue";
        }
        { std::lock_guard<std::mutex> g(lock_); connected_ = false; }
        CloseSocket();
        if (!running_) break;
        listener_->OnState(State::Disconnected, err);
        SleepWhileRunning(backoff);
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

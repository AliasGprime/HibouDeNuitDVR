#include "ptz_client.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#define poll WSAPoll
#else
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#define closesocket close
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace {

using namespace std::chrono_literals;

enum { kLogin = 1000, kKeepAlive = 1006, kPtz = 1400 };
struct AuthError : std::runtime_error { using std::runtime_error::runtime_error; };

const char* Name(PtzMove m) {
    switch (m) {
    case PtzMove::Up: return "DirectionUp";
    case PtzMove::Down: return "DirectionDown";
    // Seen on the real camera: the protocol names the way the picture slides, not the way the camera turns.
    case PtzMove::Left: return "DirectionRight";
    case PtzMove::Right: return "DirectionLeft";
    case PtzMove::ZoomIn: return "ZoomTile";       // the protocol's own spelling
    case PtzMove::ZoomOut: return "ZoomWide";
    default: return "";
    }
}

std::string JsonText(const std::string& s) {
    std::string out = "\"";
    char b[8];
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += char(c); }
        else if (c < 32) { std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
        else out += char(c);
    }
    return out + "\"";
}

int Ret(const std::string& json) {
    size_t p = json.find("\"Ret\"");
    p = p == std::string::npos ? p : json.find(':', p);
    return p == std::string::npos ? 0 : std::atoi(json.c_str() + p + 1);
}
bool Ok(int ret) { return ret == 100 || ret == 515; }

}  // namespace

PtzClient::PtzClient(IpCamConfig config, std::function<void(const std::string&)> onError, int port)
    : config_(std::move(config)), onError_(std::move(onError)), port_(port) {
    thread_ = std::thread([this] { Run(); });
}

PtzClient::~PtzClient() {
    { std::lock_guard<std::mutex> g(lock_); quit_ = true; }
    wake_.notify_all();
    thread_.join();
}

void PtzClient::Move(PtzMove move) {
    {
        std::lock_guard<std::mutex> g(lock_);
        if (move == want_) return;
        want_ = move;
        if (move != PtzMove::None) { tap_ = move; tapAt_ = Clock::now(); }
    }
    wake_.notify_all();
}

void PtzClient::Ready(bool on) {
    {
        std::lock_guard<std::mutex> g(lock_);
        if (on == ready_) return;
        ready_ = on;
    }
    wake_.notify_all();
}

bool PtzClient::Quitting() {
    std::lock_guard<std::mutex> g(lock_);
    return quit_;
}

void PtzClient::Run() {
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    PtzMove moving = PtzMove::None;
    Clock::time_point startedAt, usedAt, retryAt;
    int stopFailures = 0;
    // The real camera zooms one step per command: while the button is held, the command is repeated.
    const auto zoomRepeat = 250ms;
    std::unique_lock<std::mutex> lk(lock_);
    for (;;) {
        auto work = [&] { return quit_ || tap_ != PtzMove::None || want_ != moving; };
        auto early = [&] { return ready_ && sock_ == -1 && !refused_ && Clock::now() >= retryAt; };
        bool repeat = false;
        if (moving == PtzMove::ZoomIn || moving == PtzMove::ZoomOut) {
            repeat = !wake_.wait_until(lk, startedAt + zoomRepeat, work);
        } else if (!wake_.wait_for(lk, 5s, [&] { return work() || early(); })) {
            // Idle: hang up after a while (the camera would do it), unless moves are expected or going on.
            if (sock_ == -1 || Clock::now() - usedAt < 10s) continue;
            const bool ready = ready_;
            lk.unlock();
            if (moving == PtzMove::None && !ready) Close();
            else try {
                char name[16];
                std::snprintf(name, sizeof name, "0x%08X", unsigned(session_));
                Send(kKeepAlive, std::string("{\"Name\":\"KeepAlive\",\"SessionID\":\"") + name + "\"}");
                std::string r;
                if (moving == PtzMove::None) Reply(kKeepAlive, 250, r);   // also notices a closed connection
                usedAt = Clock::now();
            } catch (const std::exception&) { Close(); }   // the stop will reconnect
            lk.lock();
            continue;
        }
        if (!repeat && !work()) {
            // Log in before the first press. A failure is only shown if the user then presses.
            lk.unlock();
            try { Connect(); usedAt = Clock::now(); }
            catch (const AuthError&) { Close(); refused_ = true; }
            catch (const std::exception&) { Close(); retryAt = Clock::now() + 15s; }
            lk.lock();
            continue;
        }
        if (quit_) { tap_ = want_ = PtzMove::None; }
        const PtzMove next = tap_ != PtzMove::None ? tap_ : want_;
        const auto pressedAt = tapAt_;
        tap_ = PtzMove::None;
        if (quit_ && moving == PtzMove::None) break;
        lk.unlock();
        std::string error;
        bool report = false;
        try {
            if (moving != PtzMove::None && (moving != next || repeat)) {
                std::this_thread::sleep_until(startedAt + 200ms);   // a tap still moves a little
                Command(moving, false);
                moving = PtzMove::None;
                stopFailures = 0;
            }
            if (next != PtzMove::None && next != moving) {
                if (refused_) throw AuthError("identifiant ou mot de passe refusé");
                if (sock_ == -1) Connect();
                bool held;
                { std::lock_guard<std::mutex> g(lock_); held = want_ == next && !quit_; }
                // Released long ago (slow connection): too late to move.
                if (held || Clock::now() - pressedAt < 1500ms) {
                    moving = next;                       // before sending: if in doubt, a stop will follow
                    startedAt = Clock::now();
                    Command(next, true);
                }
                report = !repeat;
            }
            usedAt = Clock::now();
        } catch (const std::exception& e) {
            Close();
            report = true;
            error = e.what();
            if (dynamic_cast<const AuthError*>(&e)) { refused_ = true; moving = PtzMove::None; }
            // The camera may still be turning: reconnect to stop it, a few times.
            else if (moving != PtzMove::None && ++stopFailures > (Quitting() ? 1 : 3)) { moving = PtzMove::None; stopFailures = 0; }
            if (moving != PtzMove::None) {
                std::this_thread::sleep_for(300ms);
                try { Connect(); } catch (const std::exception&) { Close(); }
            }
            std::lock_guard<std::mutex> g(lock_);
            want_ = PtzMove::None;                       // needs a new press
        }
        if (report) {
            if (!Quitting()) onError_(error);
        }
        lk.lock();
    }
    lk.unlock();
    Close();
#ifdef _WIN32
    WSACleanup();
#endif
}

void PtzClient::Close() {
#ifdef _WIN32
    if (sock_ != -1) closesocket(SOCKET(sock_));
#else
    if (sock_ != -1) closesocket(int(sock_));
#endif
    sock_ = -1;
    buf_.clear();
}

void PtzClient::WaitIo(bool write, Clock::time_point end) {
    for (;;) {
        pollfd p = {};
        p.fd = decltype(p.fd)(sock_);
        p.events = write ? POLLOUT : POLLIN;
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - Clock::now()).count();
        if (poll(&p, 1, int(std::clamp<long long>(left, 0, 100))) > 0) return;
        if (left <= 0) throw std::runtime_error("la caméra ne répond pas");
    }
}

void PtzClient::Connect() {
    Close();
    session_ = seq_ = 0;
    addrinfo hints = {}, *list = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(config_.host.c_str(), std::to_string(port_).c_str(), &hints, &list) != 0 || !list)
        throw std::runtime_error("adresse introuvable");
    bool ok = false;
    for (addrinfo* a = list; a && !ok; a = a->ai_next) {
        sock_ = intptr_t(socket(a->ai_family, a->ai_socktype, a->ai_protocol));
        if (sock_ == -1) continue;
#ifdef _WIN32
        u_long on = 1;
        auto fd = SOCKET(sock_);
        ioctlsocket(fd, FIONBIO, &on);
#else
        int fd = int(sock_);
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
#endif
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
        ok = connect(fd, a->ai_addr, socklen_t(a->ai_addrlen)) == 0;
        if (!ok) {
            try {
                WaitIo(true, Clock::now() + 2500ms);
                int err = 0;
                socklen_t len = sizeof err;
                getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len);
                ok = err == 0;
            } catch (const std::exception&) {}
        }
        if (!ok) Close();
    }
    freeaddrinfo(list);
    if (!ok) throw std::runtime_error("la caméra ne répond pas");

    Send(kLogin, "{\"EncryptType\":\"MD5\",\"LoginType\":\"DVRIP-Web\",\"PassWord\":\"" + XmPasswordHash(config_.password) +
                 "\",\"UserName\":" + JsonText(config_.user) + "}");
    std::string r;
    if (!Reply(kLogin, 4000, r)) throw std::runtime_error("la caméra ne répond pas");
    if (!Ok(Ret(r))) throw AuthError("identifiant ou mot de passe refusé");
}

// Header: FF 00 00 00 | u32 session | u32 sequence | 2 bytes | u16 message | u32 length, then JSON.
void PtzClient::Send(int msg, const std::string& json) {
    if (sock_ == -1) throw std::runtime_error("connexion interrompue");
    std::string d(20, '\0');
    auto put = [&d](size_t at, uint32_t v, int n) { for (int i = 0; i < n; i++) d[at + size_t(i)] = char(v >> (8 * i)); };
    put(0, 0xFF, 1);
    put(4, session_, 4);
    put(8, seq_++, 4);
    put(14, uint32_t(msg), 2);
    put(16, uint32_t(json.size() + 2), 4);
    d += json + '\n' + '\0';
    const auto end = Clock::now() + 2s;
    for (size_t off = 0; off < d.size();) {
        WaitIo(true, end);
#ifdef _WIN32
        int n = send(SOCKET(sock_), d.data() + off, int(d.size() - off), 0);
        if (n < 0 && WSAGetLastError() == WSAEWOULDBLOCK) continue;
#else
        ssize_t n = send(int(sock_), d.data() + off, d.size() - off, MSG_NOSIGNAL);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
#endif
        if (n <= 0) throw std::runtime_error("connexion interrompue");
        off += size_t(n);
    }
}

bool PtzClient::Reply(int msg, int ms, std::string& body) {
    const auto end = Clock::now() + std::chrono::milliseconds(ms);
    for (;;) {
        while (buf_.size() >= 20) {
            auto get = [this](size_t at, int n) { uint32_t v = 0; for (int i = 0; i < n; i++) v |= uint32_t(uint8_t(buf_[at + size_t(i)])) << (8 * i); return v; };
            uint32_t len = get(16, 4);
            int id = int(get(14, 2));
            if (get(0, 1) != 0xFF || len > 1u << 20) throw std::runtime_error("réponse invalide de la caméra");
            if (buf_.size() < 20 + len) break;
            uint32_t session = get(4, 4);
            body = buf_.substr(20, len);
            buf_.erase(0, 20 + len);
            if (id != msg + 1 && !(msg == kLogin && id == kLogin)) continue;   // older answer, alarm…
            if (msg == kLogin) session_ = session;
            return true;
        }
        try { WaitIo(false, end); } catch (const std::exception&) { return false; }
        char tmp[4096];
#ifdef _WIN32
        int n = recv(SOCKET(sock_), tmp, sizeof tmp, 0);
        if (n < 0 && WSAGetLastError() == WSAEWOULDBLOCK) continue;
#else
        ssize_t n = recv(int(sock_), tmp, sizeof tmp, 0);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
#endif
        if (n <= 0) throw std::runtime_error("connexion interrompue");
        buf_.append(tmp, size_t(n));
    }
}

void PtzClient::Command(PtzMove move, bool start) {
    char session[16];
    std::snprintf(session, sizeof session, "0x%08X", unsigned(session_));
    // Preset 65535 starts a move that lasts until the same command with -1.
    Send(kPtz, std::string("{\"Name\":\"OPPTZControl\",\"SessionID\":\"") + session +
               "\",\"OPPTZControl\":{\"Command\":\"" + Name(move) +
               "\",\"Parameter\":{\"AUX\":{\"Number\":0,\"Status\":\"On\"},\"Channel\":0,\"MenuOpts\":\"Enter\","
               "\"POINT\":{\"bottom\":0,\"left\":0,\"right\":0,\"top\":0},\"Pattern\":\"SetBegin\",\"Preset\":" +
               (start ? "65535" : "-1") + ",\"Step\":5,\"Tour\":0}}}");
    std::string r;
    // The answer is only informative while starting (do not delay the stop); a stop must be
    // confirmed (if this camera ever answers).
    if (Reply(kPtz, start || !answers_ ? 250 : 1500, r)) {
        answers_ = true;
        if (start && !Ok(Ret(r))) throw std::runtime_error("mouvement refusé (code " + std::to_string(Ret(r)) + ")");
    } else if (!start && answers_) {
        throw std::runtime_error("arrêt non confirmé par la caméra");
    }
}

std::vector<PtzButton> PtzButtons(float w, float h, float unit) {
    float s = std::min({44 * unit, h / 5, w / 6}), g = s * 0.08f, x = 14 * unit, y = h - 14 * unit - 3 * s - 2 * g;
    float c = s + g, z = x + 3 * c + s * 0.35f;
    return {{PtzMove::Up, x + c, y, s}, {PtzMove::Left, x, y + c, s}, {PtzMove::Right, x + 2 * c, y + c, s},
            {PtzMove::Down, x + c, y + 2 * c, s}, {PtzMove::ZoomIn, z, y + c * 0.5f, s}, {PtzMove::ZoomOut, z, y + c * 1.5f, s}};
}

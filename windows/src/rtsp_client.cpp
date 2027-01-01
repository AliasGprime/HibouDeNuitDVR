#include "rtsp_client.h"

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
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <stdexcept>

namespace {

using Clock = std::chrono::steady_clock;

struct AuthError : std::runtime_error { using std::runtime_error::runtime_error; };
struct Stopped : std::runtime_error { Stopped() : std::runtime_error("") {} };
struct RelayAbsent : std::runtime_error { using std::runtime_error::runtime_error; };
struct RelayWithout : std::runtime_error { RelayWithout() : std::runtime_error("") {} };   // it does not have this camera
struct RelayBack : std::runtime_error { RelayBack() : std::runtime_error("") {} };

void CloseSocket(intptr_t& s) {
#ifdef _WIN32
    if (s != -1) closesocket(SOCKET(s));
#else
    if (s != -1) closesocket(int(s));
#endif
    s = -1;
}

// Non-blocking for its whole life: every wait goes through poll, which Stop() can interrupt.
intptr_t NewSocket(const addrinfo* a) {
    intptr_t s = intptr_t(socket(a->ai_family, a->ai_socktype, a->ai_protocol));
    if (s == -1) return s;
#ifdef _WIN32
    u_long on = 1;
    ioctlsocket(SOCKET(s), FIONBIO, &on);
    auto fd = SOCKET(s);
#else
    int fd = int(s);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
    return s;
}

bool SocketOk(intptr_t s) {
    int err = 0;
    socklen_t len = sizeof err;
#ifdef _WIN32
    getsockopt(SOCKET(s), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len);
#else
    getsockopt(int(s), SOL_SOCKET, SO_ERROR, &err, &len);
#endif
    return err == 0;
}

std::array<uint8_t, 16> Md5(const std::string& s) {
    static const int shift[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};
    std::string m = s;
    m += char(0x80);
    while (m.size() % 64 != 56) m += '\0';
    uint64_t bits = uint64_t(s.size()) * 8;
    for (int i = 0; i < 8; i++) m += char(bits >> (8 * i));
    uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t w[16];
        for (int i = 0; i < 16; i++) {
            const uint8_t* p = reinterpret_cast<const uint8_t*>(m.data()) + off + i * 4;
            w[i] = p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        for (int i = 0; i < 64; i++) {
            uint32_t f;
            int g;
            if (i < 16) { f = (b & c) | (~b & d); g = i; }
            else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
            else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
            else { f = c ^ (b | ~d); g = (7 * i) % 16; }
            uint32_t k = uint32_t(std::floor(std::fabs(std::sin(double(i + 1))) * 4294967296.0));
            uint32_t x = a + f + k + w[g];
            int r = shift[i / 16][i % 4];
            a = d; d = c; c = b;
            b += x << r | x >> (32 - r);
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    }
    std::array<uint8_t, 16> out;
    for (int i = 0; i < 16; i++) out[size_t(i)] = uint8_t(h[i / 4] >> (8 * (i % 4)));
    return out;
}

const char* kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string Base64Encode(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i += 3) {
        uint32_t v = uint8_t(s[i]) << 16;
        if (i + 1 < s.size()) v |= uint8_t(s[i + 1]) << 8;
        if (i + 2 < s.size()) v |= uint8_t(s[i + 2]);
        out += kB64[v >> 18 & 63];
        out += kB64[v >> 12 & 63];
        out += i + 1 < s.size() ? kB64[v >> 6 & 63] : '=';
        out += i + 2 < s.size() ? kB64[v & 63] : '=';
    }
    return out;
}

std::vector<uint8_t> Base64Decode(const std::string& s) {
    std::vector<uint8_t> out;
    uint32_t v = 0;
    int bits = 0;
    for (char c : s) {
        const char* p = c ? std::strchr(kB64, c) : nullptr;
        if (!p) break;
        v = v << 6 | uint32_t(p - kB64);
        bits += 6;
        if (bits >= 8) { bits -= 8; out.push_back(uint8_t(v >> bits)); }
    }
    return out;
}

std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower(uint8_t(c)));
    return s;
}

std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::vector<std::string> Lines(const std::string& s) {
    std::vector<std::string> v;
    for (size_t pos = 0; pos < s.size();) {
        size_t e = std::min(s.find('\n', pos), s.size());
        v.push_back(Trim(s.substr(pos, e - pos)));
        pos = e + 1;
    }
    return v;
}

// All the values of a header (a server may offer several WWW-Authenticate).
std::vector<std::string> Headers(const std::string& headers, const std::string& name) {
    std::vector<std::string> v;
    for (const auto& l : Lines(headers)) {
        size_t c = l.find(':');
        if (c != std::string::npos && Lower(Trim(l.substr(0, c))) == name) v.push_back(Trim(l.substr(c + 1)));
    }
    return v;
}

std::string Header(const std::string& headers, const std::string& name) {
    auto v = Headers(headers, name);
    return v.empty() ? "" : v[0];
}

std::string Quoted(const std::string& s, const std::string& key) {
    size_t p = Lower(s).find(key + "=\"");
    if (p == std::string::npos) return "";
    p += key.size() + 2;
    size_t e = s.find('"', p);
    return e == std::string::npos ? "" : s.substr(p, e - p);
}

// Characters that would break the request line or the camera's own parsing.
std::string UrlEscape(const std::string& s) {
    std::string out;
    char b[4];
    for (unsigned char c : s) {
        if (std::isalnum(c) || (c && std::strchr("-._~!$*()", c))) out += char(c);
        else { std::snprintf(b, sizeof b, "%%%02X", c); out += b; }
    }
    return out;
}

struct Sdp { bool video = false; std::string codec, control, base; std::vector<uint8_t> params; };

Sdp ParseSdp(const std::string& s) {
    Sdp d;
    bool in = false, header = true;
    for (const auto& l : Lines(s)) {
        if (l.rfind("m=", 0) == 0) {
            header = false;
            in = l.rfind("m=video", 0) == 0 && !d.video;
            if (in) d.video = true;
        } else if (l.rfind("a=control:", 0) == 0) {
            if (in) d.control = l.substr(10);
            else if (header && l.substr(10) != "*") d.base = l.substr(10);
        } else if (in && l.rfind("a=rtpmap:", 0) == 0) {
            size_t sp = l.find(' ');
            if (sp != std::string::npos) d.codec = Lower(l.substr(sp + 1, l.find('/', sp) - sp - 1));
        } else if (in && l.rfind("a=fmtp:", 0) == 0) {
            // H.264: one list; H.265: one list per kind.
            for (const char* key : {"sprop-parameter-sets=", "sprop-vps=", "sprop-sps=", "sprop-pps="}) {
                size_t p = l.find(key);
                if (p == std::string::npos) continue;
                std::string v = l.substr(p + std::strlen(key));
                v = v.substr(0, v.find(';'));
                for (size_t pos = 0; pos < v.size();) {
                    size_t e = std::min(v.find(',', pos), v.size());
                    auto nal = Base64Decode(Trim(v.substr(pos, e - pos)));
                    if (!nal.empty()) {
                        d.params.insert(d.params.end(), {0, 0, 0, 1});
                        d.params.insert(d.params.end(), nal.begin(), nal.end());
                    }
                    pos = e + 1;
                }
            }
        }
    }
    return d;
}

}  // namespace

std::string Md5Hex(const std::string& s) {
    std::string out;
    char b[3];
    for (uint8_t v : Md5(s)) { std::snprintf(b, sizeof b, "%02x", v); out += b; }
    return out;
}

// XiongMai cameras expect this 8-character digest where others take the password itself.
std::string XmPasswordHash(const std::string& password) {
    static const char* set = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    auto d = Md5(password);
    std::string out;
    for (size_t i = 0; i < 16; i += 2) out += set[(d[i] + d[i + 1]) % 62];
    return out;
}

// ---------------------------------------------------------------- RTP

void RtpVideo::Packet(const uint8_t* p, size_t n) {
    if (n < 12 || p[0] >> 6 != 2) return;
    size_t head = 12 + size_t(p[0] & 15) * 4;
    if (p[0] & 0x10) {
        if (n < head + 4) return;
        head += 4 + size_t(p[head + 2] << 8 | p[head + 3]) * 4;
    }
    if (p[0] & 0x20) {
        size_t pad = p[n - 1];
        if (pad > n) return;
        n -= pad;
    }
    if (n <= head) return;
    uint32_t ts = uint32_t(p[4]) << 24 | p[5] << 16 | p[6] << 8 | p[7];
    bool marker = (p[1] & 0x80) != 0;
    if (haveTs_ && ts != ts_ && picture_) Flush();
    ts_ = ts;
    haveTs_ = true;
    p += head;
    n -= head;
    // Both formats have single units, aggregates of several units, and fragments of one unit.
    const size_t hdr = h265_ ? 2 : 1;
    if (n <= hdr) return;
    int type = h265_ ? p[0] >> 1 & 63 : p[0] & 31;
    if (type == (h265_ ? 48 : 24)) {
        for (size_t i = hdr; i + 2 < n;) {
            size_t len = size_t(p[i] << 8 | p[i + 1]);
            i += 2;
            if (len <= hdr || i + len > n) break;
            Nal(p + i, len);
            i += len;
        }
    } else if (type == (h265_ ? 49 : 28)) {
        uint8_t fu = p[hdr];
        if (fu & 0x80) {
            uint8_t header[2] = {uint8_t(h265_ ? (p[0] & 0x81) | (fu & 63) << 1 : (p[0] & 0xE0) | (fu & 31)), p[1]};
            Begin(header);
            fragment_ = true;
        }
        if (fragment_) au_.insert(au_.end(), p + hdr + 1, p + n);
        if (fu & 0x40) fragment_ = false;
    } else if (type < (h265_ ? 48 : 24)) {
        Nal(p, n);
    }
    if (au_.size() > 8u << 20) { au_.clear(); picture_ = key_ = sps_ = fragment_ = false; }
    // Some cameras also set the marker on the parameter sets: wait for the picture itself.
    if (marker && picture_) Flush();
}

void RtpVideo::Begin(const uint8_t* header) {
    int type = h265_ ? header[0] >> 1 & 63 : header[0] & 31;
    if (type == (h265_ ? 33 : 7)) sps_ = true;
    if (h265_ ? type >= 16 && type <= 21 : type == 5) key_ = true;
    if (h265_ ? type < 32 : type >= 1 && type <= 5) picture_ = true;
    const uint8_t start[4] = {0, 0, 0, 1};
    au_.insert(au_.end(), start, start + 4);
    au_.insert(au_.end(), header, header + (h265_ ? 2 : 1));
}

void RtpVideo::Nal(const uint8_t* p, size_t n) {
    Begin(p);
    au_.insert(au_.end(), p + (h265_ ? 2 : 1), p + n);
}

void RtpVideo::Flush() {
    if (key_ && !sps_) au_.insert(au_.begin(), params_.begin(), params_.end());
    fn_(std::move(au_), key_, h265_);
    au_ = {};
    picture_ = key_ = sps_ = fragment_ = false;
}

// ---------------------------------------------------------------- RTSP

RtspClient::RtspClient(IpCamConfig config, StateFn onState, RtpVideo::FrameFn onFrame, RelayConfig relay)
    : config_(std::move(config)), relay_(std::move(relay)), onState_(std::move(onState)), onFrame_(std::move(onFrame)) {}

RtspClient::~RtspClient() { Stop(); }

void RtspClient::Start() {
    if (running_ || refused_) return;
    if (thread_.joinable()) thread_.join();
    running_ = true;
    thread_ = std::thread([this] { Run(); });
}

void RtspClient::Stop() {
    running_ = false;                      // noticed within 100 ms by WaitIo
    if (thread_.joinable()) thread_.join();
}

void RtspClient::Run() {
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    while (running_) {
        onState_(State::Connecting, "");
        bool now = false;                   // no pause before the next try
        UseRelay(relay_.Used() && !relayDown_);
        try {
            if (config_.dvrCamera && !viaRelay_) AwaitRelay();
            Session();
        } catch (const Stopped&) {
        } catch (const RelayBack&) {
            relayDown_ = false;
            now = true;
        } catch (const RelayWithout&) {
            relayDown_ = now = true;
            probeRelay_ = false;
        } catch (const RelayAbsent&) {
            // Just restarting, perhaps: a relay that was there gets a second chance before the camera is used directly.
            if (relaySeen_) relaySeen_ = false;
            else relayDown_ = probeRelay_ = now = true;
        } catch (const AuthError& e) {
            // No retry: cameras lock the account after a few wrong passwords.
            refused_ = true;
            if (running_) onState_(State::AuthFailed, e.what());
            Close();
            break;
        } catch (const std::exception& e) {
            if (running_) onState_(State::Disconnected, e.what());
            if (!viaRelay_) relayDown_ = false;  // the camera does not answer: the relay comes first again
        }
        Close();
        for (int i = 0; i < 30 && running_ && !now; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
#ifdef _WIN32
    WSACleanup();
#endif
}

void RtspClient::UseRelay(bool on) {
    viaRelay_ = on;
    target_ = config_;
    if (!on) return;
    target_.host = relay_.host;
    target_.port = relay_.port;
    target_.user = relay_.user;
    target_.password = relay_.password;
    // The relay knows a camera by its address.
    target_.path = "/" + config_.host + (config_.dvrCamera ? "/canal" + std::to_string(config_.dvrCamera) : config_.lowRes ? "/2" : "/1");
}

void RtspClient::AwaitRelay() {
    onState_(State::Direct, "");
    for (auto next = Clock::now();;) {
        if (!running_) throw Stopped();
        if (probeRelay_ && Clock::now() >= next) {
            if (RelayAnswers()) throw RelayBack();
            next = Clock::now() + std::chrono::seconds(probe_ != -1 ? 2 : 10);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

void RtspClient::CloseProbe() { CloseSocket(probe_); }

bool RtspClient::RelayAnswers() {
    if (probe_ != -1) {
        pollfd p = {};
        p.fd = decltype(p.fd)(probe_);
        p.events = POLLOUT;
        const bool ok = poll(&p, 1, 0) > 0 && (p.revents & POLLOUT) && !(p.revents & (POLLERR | POLLHUP)) && SocketOk(probe_);
        CloseProbe();
        return ok;
    }
    addrinfo hints = {}, *list = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(relay_.host.c_str(), std::to_string(relay_.port).c_str(), &hints, &list) != 0 || !list) return false;
    probe_ = NewSocket(list);
    if (probe_ != -1) (void)!connect(decltype(pollfd::fd)(probe_), list->ai_addr, socklen_t(list->ai_addrlen));
    freeaddrinfo(list);
    return false;                          // the answer is looked at next time
}

void RtspClient::Close() {
    CloseSocket(sock_);
    CloseProbe();
    buf_.clear();
}

bool RtspClient::WaitIo(bool write, int ms) {
    auto end = Clock::now() + std::chrono::milliseconds(ms);
    do {
        if (!running_) throw Stopped();
        pollfd p = {};
        p.fd = decltype(p.fd)(sock_);
        p.events = write ? POLLOUT : POLLIN;
        if (poll(&p, 1, 100) > 0) return true;
    } while (Clock::now() < end);
    return false;
}

void RtspClient::Connect() {
    addrinfo hints = {}, *list = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(target_.host.c_str(), std::to_string(target_.port).c_str(), &hints, &list) != 0 || !list) {
        if (viaRelay_) throw RelayAbsent("le relais ne répond pas");
        throw std::runtime_error("adresse introuvable");
    }
    bool ok = false;
    for (addrinfo* a = list; a && !ok && running_; a = a->ai_next) {
        sock_ = NewSocket(a);
        if (sock_ == -1) continue;
        ok = connect(decltype(pollfd::fd)(sock_), a->ai_addr, socklen_t(a->ai_addrlen)) == 0;
        if (!ok) {
            try {
                ok = WaitIo(true, viaRelay_ ? 2500 : 4000) && SocketOk(sock_);
            } catch (...) { freeaddrinfo(list); throw; }
        }
        if (!ok) Close();
    }
    freeaddrinfo(list);
    if (ok) return;
    if (viaRelay_) throw RelayAbsent("le relais ne répond pas");
    throw std::runtime_error("la caméra ne répond pas");
}

void RtspClient::SendAll(const std::string& s) {
    for (size_t off = 0; off < s.size();) {
        if (!WaitIo(true, 4000)) throw std::runtime_error("connexion interrompue");
#ifdef _WIN32
        int n = send(SOCKET(sock_), s.data() + off, int(s.size() - off), 0);
        if (n < 0 && WSAGetLastError() == WSAEWOULDBLOCK) continue;
#else
        ssize_t n = send(int(sock_), s.data() + off, s.size() - off, MSG_NOSIGNAL);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
#endif
        if (n <= 0) throw std::runtime_error("connexion interrompue");
        off += size_t(n);
    }
}

void RtspClient::Fill() {
    char tmp[65536];
    for (;;) {
        if (!WaitIo(false, 8000)) throw std::runtime_error("plus rien reçu de la caméra");
#ifdef _WIN32
        int n = recv(SOCKET(sock_), tmp, sizeof tmp, 0);
        if (n < 0 && WSAGetLastError() == WSAEWOULDBLOCK) continue;
#else
        ssize_t n = recv(int(sock_), tmp, sizeof tmp, 0);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
#endif
        if (n <= 0) throw std::runtime_error("connexion interrompue");
        buf_.append(tmp, size_t(n));
        return;
    }
}

void RtspClient::SendRequest(const std::string& method, const std::string& url, const std::string& extra) {
    std::string r = method + " " + url + " RTSP/1.0\r\nCSeq: " + std::to_string(++cseq_) + "\r\nUser-Agent: HibouDeNuitDVR\r\n";
    if (digest_) {
        std::string ha1 = Md5Hex(target_.user + ":" + realm_ + ":" + target_.password), ha2 = Md5Hex(method + ":" + url);
        std::string tail;
        std::string resp;
        if (qop_) {
            char nc[9];
            std::snprintf(nc, sizeof nc, "%08x", unsigned(cseq_));
            std::string cnonce = Md5Hex(nonce_ + nc).substr(0, 16);
            resp = Md5Hex(ha1 + ":" + nonce_ + ":" + nc + ":" + cnonce + ":auth:" + ha2);
            tail = std::string(", qop=auth, nc=") + nc + ", cnonce=\"" + cnonce + "\"";
        } else {
            resp = Md5Hex(ha1 + ":" + nonce_ + ":" + ha2);
        }
        r += "Authorization: Digest username=\"" + target_.user + "\", realm=\"" + realm_ + "\", nonce=\"" + nonce_ +
             "\", uri=\"" + url + "\", response=\"" + resp + "\"" + tail + "\r\n";
    } else if (basic_) {
        r += "Authorization: Basic " + Base64Encode(target_.user + ":" + target_.password) + "\r\n";
    }
    if (!session_.empty()) r += "Session: " + session_ + "\r\n";
    SendAll(r + extra + "\r\n");
}

RtspClient::Response RtspClient::ReadResponse() {
    for (;;) {
        Need(4);
        if (buf_[0] == '$') {                                   // video already flowing: skip it
            size_t n = 4 + size_t(uint8_t(buf_[2]) << 8 | uint8_t(buf_[3]));
            Need(n);
            buf_.erase(0, n);
            continue;
        }
        size_t e;
        while ((e = buf_.find("\r\n\r\n")) == std::string::npos) {
            if (buf_.size() > 65536) throw std::runtime_error("réponse RTSP invalide");
            Fill();
        }
        Response r;
        r.headers = buf_.substr(0, e + 2);
        buf_.erase(0, e + 4);
        size_t len = size_t(std::max(0, std::atoi(Header(r.headers, "content-length").c_str())));
        if (len > 1u << 20) throw std::runtime_error("réponse RTSP invalide");
        Need(len);
        r.body = buf_.substr(0, len);
        buf_.erase(0, len);
        if (r.headers.rfind("RTSP/1.", 0) != 0) continue;       // a request from the camera: ignored
        r.status = std::atoi(r.headers.c_str() + 8);
        return r;
    }
}

RtspClient::Response RtspClient::Request(const std::string& method, const std::string& url, const std::string& extra) {
    for (bool retried = false;; retried = true) {
        SendRequest(method, url, extra);
        Response r = ReadResponse();
        if (r.status != 401 || retried) return r;
        digest_ = basic_ = false;
        for (const auto& h : Headers(r.headers, "www-authenticate")) {
            if (Lower(h).rfind("digest", 0) == 0) {
                realm_ = Quoted(h, "realm");
                nonce_ = Quoted(h, "nonce");
                qop_ = Lower(h).find("qop=") != std::string::npos;
                digest_ = true;
            } else if (Lower(h).rfind("basic", 0) == 0) {
                basic_ = true;
            }
        }
        if (!digest_ && !basic_) return r;
    }
}

std::vector<std::string> RtspClient::Paths() const {
    if (target_.Kind() == IpCamKind::Tapo && target_.lowRes) return {"/stream2"};
    if (!target_.path.empty()) return {target_.path[0] == '/' ? target_.path : "/" + target_.path};
    // XiongMai: the account is part of the path. Most firmwares take the hashed password, some the plain one.
    std::string a = "/user=" + UrlEscape(target_.user) + "_password=";
    std::string b = std::string("_channel=0_stream=") + (target_.lowRes ? "1" : "0") + "&onvif=0.sdp?real_stream";
    return {a + XmPasswordHash(target_.password) + b, a + UrlEscape(target_.password) + b};
}

void RtspClient::Session() {
    std::string root = "rtsp://" + (target_.host.find(':') != std::string::npos ? "[" + target_.host + "]" : target_.host) +
                       ":" + std::to_string(target_.port);
    Response r;
    std::string url;
    const auto paths = Paths();
    for (size_t i = 0; i < paths.size(); i++) {
        Close();
        digest_ = basic_ = false;
        session_.clear();
        cseq_ = 0;
        r = {};
        Connect();
        url = root + paths[i];
        try {
            r = Request("DESCRIBE", url, std::string("Accept: application/sdp\r\n") + (viaRelay_ && renew_.exchange(false) ? "X-Hibou-Renew: 1\r\n" : ""));
        } catch (const Stopped&) {
            throw;
        } catch (const std::runtime_error&) {
            // Some cameras hang up on a refused account instead of answering.
            if (sock_ != -1 && i + 1 < paths.size()) continue;
            throw;
        }
        if (r.status == 200) break;
    }
    if (viaRelay_) {
        relaySeen_ = true;
        if (r.status == 404) throw RelayWithout();
        if (r.status == 401 || r.status == 403) throw AuthError("identifiant ou mot de passe du relais refusé");
        if (r.status == 503) throw std::runtime_error("le relais attend cette caméra");
    }
    if (r.status == 401 || r.status == 403) throw AuthError("identifiant ou mot de passe refusé");
    if (r.status != 200) throw std::runtime_error("la caméra a répondu « erreur " + std::to_string(r.status) + " »");

    Sdp sdp = ParseSdp(r.body);
    if (!sdp.video) throw std::runtime_error("aucune vidéo proposée");
    const bool h265 = sdp.codec == "h265" || sdp.codec == "hevc";
    if (!h265 && sdp.codec != "h264")
        throw std::runtime_error("format vidéo " + sdp.codec + " non pris en charge (choisir H.264 ou H.265 dans la caméra)");

    std::string base = Header(r.headers, "content-base");
    if (base.empty()) base = !sdp.base.empty() && sdp.base.rfind("rtsp://", 0) == 0 ? sdp.base : url;
    std::string track = sdp.control;
    if (track.empty() || track == "*") track = base;
    else if (track.rfind("rtsp://", 0) != 0) track = base + (base.back() == '/' ? "" : "/") + track;
    // Never let the camera send us (and our credentials) to another machine.
    if (track.rfind(root, 0) != 0) {
        size_t slash = track.find('/', 7);
        track = root + (slash == std::string::npos ? "/" : track.substr(slash));
    }

    r = Request("SETUP", track, "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n");
    if (r.status != 200) throw std::runtime_error("flux vidéo refusé (erreur " + std::to_string(r.status) + ")");
    std::string session = Header(r.headers, "session");
    int timeout = 60;
    size_t t = Lower(session).find("timeout=");
    if (t != std::string::npos) timeout = std::atoi(session.c_str() + t + 8);
    session_ = Trim(session.substr(0, session.find(';')));
    int channel = 0;
    std::string transport = Lower(Header(r.headers, "transport"));
    t = transport.find("interleaved=");
    if (t != std::string::npos) channel = std::atoi(transport.c_str() + t + 12);

    // PLAY: video may arrive before the answer, so both are handled by the loop below.
    RtpVideo* current = nullptr;
    RtpVideo rtp([&](std::vector<uint8_t>&& data, bool key, bool is265) {
        frameTime_ = current->Timestamp();
        onFrame_(std::move(data), key, is265);
    }, h265);
    current = &rtp;
    rtp.SetParameterSets(sdp.params);
    SendRequest("PLAY", url, "Range: npt=0.000-\r\n");
    bool playing = false;
    auto keepAlive = std::chrono::seconds(std::clamp(timeout / 2, 5, 25));
    auto next = Clock::now() + keepAlive;
    auto lastVideo = Clock::now();
    auto nextProbe = Clock::now();
    for (;;) {
        if (relayDown_ && probeRelay_ && Clock::now() >= nextProbe) {
            if (RelayAnswers()) throw RelayBack();
            nextProbe = Clock::now() + std::chrono::seconds(probe_ != -1 ? 2 : 10);
        }
        if (Clock::now() - lastVideo > std::chrono::seconds(10)) throw std::runtime_error("plus d'image de la caméra");
        if (Clock::now() >= next) {
            SendRequest("GET_PARAMETER", url, "");
            next = Clock::now() + keepAlive;
        }
        Need(4);
        if (buf_[0] == '$') {
            // Handle everything already received in one go (one erase).
            size_t pos = 0;
            while (buf_.size() - pos >= 4 && buf_[pos] == '$') {
                const uint8_t* p = reinterpret_cast<const uint8_t*>(buf_.data()) + pos;
                size_t n = size_t(p[2] << 8 | p[3]);
                if (buf_.size() - pos < 4 + n) break;
                if (p[1] == channel) {
                    if (!playing) { playing = true; onState_(State::Connected, ""); }
                    lastVideo = Clock::now();
                    rtp.Packet(p + 4, n);
                }
                pos += 4 + n;
            }
            buf_.erase(0, pos);
            if (pos == 0) Fill();
        } else if (buf_.compare(0, 4, "RTSP") == 0) {
            r = ReadResponse();
            if (!playing && r.status != 200) throw std::runtime_error("lecture refusée (erreur " + std::to_string(r.status) + ")");
        } else {
            buf_.erase(0, 1);                                   // resynchronise on the next packet
        }
    }
}

// ---------------------------------------------------------------- the cameras of the relay

RelayAnswer AskRelay(const RelayConfig& relay) {
    RelayAnswer a;
    std::random_device random;
    std::string mine;
    for (int i = 0; i < 4; i++) {
        char b[9];
        std::snprintf(b, sizeof b, "%08x", unsigned(random()));
        mine += b;
    }
    RtspClient c({}, nullptr, nullptr, relay);
    c.running_ = true;
    c.UseRelay(true);
    try {
        c.Connect();
        const std::string url = "rtsp://" + (relay.host.find(':') != std::string::npos ? "[" + relay.host + "]" : relay.host) + ":" +
                                std::to_string(relay.port) + "/";
        const RtspClient::Response r = c.Request("GET_PARAMETER", url, "X-Hibou-Cameras: " + mine + "\r\n");
        std::string text;
        if (r.status == 401 || r.status == 403) a.result = RelayAnswer::Refused;
        else if (r.status != 200) a.result = RelayAnswer::Failed;
        else if (r.body.empty()) a.result = RelayAnswer::TooOld;
        else if (Open(r.body, Md5Hex(relay.user + ":" + c.realm_ + ":" + relay.password), c.nonce_, mine, text) && ParseRelayCameras(text, a.cameras))
            a.result = RelayAnswer::Ok;
    } catch (const RelayAbsent&) {
        a.result = RelayAnswer::Absent;
    } catch (const std::exception&) {
    }
    c.Close();
    c.running_ = false;
    return a;
}

#include "rtsp_server.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <strings.h>

namespace {

constexpr size_t kMaxClients = 200;        // one connection per camera shown
constexpr size_t kCatchUp = 8;              // the viewers keep at most 10 pictures waiting
constexpr auto kLate = std::chrono::milliseconds(1200);     // a viewer further behind jumps to the next key picture
constexpr size_t kMaxQueued = 6u << 20;     // the same limit in bytes, for each viewer

std::string RandomHex() {
    unsigned char b[16];
    if (getrandom(b, sizeof b, 0) != ssize_t(sizeof b)) return "";
    std::string s;
    for (unsigned char c : b) { s += "0123456789abcdef"[c >> 4]; s += "0123456789abcdef"[c & 15]; }
    return s;
}

// A header of the request, whose lines all end with \r\n.
std::string Header(const std::string& headers, const char* name) {
    const size_t len = std::strlen(name);
    for (size_t pos = 0; pos < headers.size();) {
        const size_t e = std::min(headers.find("\r\n", pos), headers.size());
        if (e - pos > len && headers[pos + len] == ':' && strncasecmp(headers.c_str() + pos, name, len) == 0) {
            size_t a = pos + len + 1;
            while (a < e && headers[a] == ' ') a++;
            return headers.substr(a, e - a);
        }
        pos = e + 2;
    }
    return "";
}

// The value of a field of the Authorization header, with or without quotes.
std::string Field(const std::string& s, const std::string& key) {
    for (size_t p = 0; (p = s.find(key + "=", p)) != std::string::npos; p++) {
        if (p && s[p - 1] != ' ' && s[p - 1] != ',') continue;      // "nonce" inside "cnonce"
        p += key.size() + 1;
        if (p < s.size() && s[p] == '"') return s.substr(p + 1, std::min(s.find('"', p + 1), s.size()) - p - 1);
        return s.substr(p, std::min(s.find_first_of(", ", p), s.size()) - p);
    }
    return "";
}

// "rtsp://host:port/a/b" -> "/a/b"
std::string PathOf(const std::string& url) {
    if (url.rfind("rtsp://", 0) != 0) return url;
    const size_t p = url.find('/', 7);
    return p == std::string::npos ? "/" : url.substr(p);
}

bool SameText(const std::string& a, const std::string& b) {        // in a time that tells nothing
    if (a.size() != b.size()) return false;
    unsigned char d = 0;
    for (size_t i = 0; i < a.size(); i++) d |= uint8_t(a[i] ^ b[i]);
    return d == 0;
}

}  // namespace

RtspServer::RtspServer(const ServerConfig& config) : config_(config) {
    epoll_ = epoll_create1(EPOLL_CLOEXEC);
    event_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    epoll_event e = {};
    e.events = EPOLLIN;
    e.data.ptr = &event_;
    epoll_ctl(epoll_, EPOLL_CTL_ADD, event_, &e);
}

RtspServer::~RtspServer() {
    for (auto& c : clients_) if (c->fd >= 0) close(c->fd);
    for (int fd : {listen_, event_, epoll_}) if (fd >= 0) close(fd);
}

bool RtspServer::Listen(std::string& error) {
    // One IPv6 socket serves both kinds of addresses; plain IPv4 when the system has no IPv6.
    for (int family : {AF_INET6, AF_INET}) {
        listen_ = socket(family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (listen_ < 0) continue;
        int on = 1, off = 0;
        setsockopt(listen_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
        sockaddr_in6 a6 = {};
        sockaddr_in a4 = {};
        a6.sin6_family = AF_INET6;
        a4.sin_family = AF_INET;
        a6.sin6_port = a4.sin_port = htons(uint16_t(config_.port));
        if (family == AF_INET6) setsockopt(listen_, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off);
        const auto* addr = family == AF_INET6 ? reinterpret_cast<sockaddr*>(&a6) : reinterpret_cast<sockaddr*>(&a4);
        if (bind(listen_, addr, family == AF_INET6 ? sizeof a6 : sizeof a4) == 0 && listen(listen_, 32) == 0) {
            epoll_event e = {};
            e.events = EPOLLIN;
            e.data.ptr = &listen_;
            epoll_ctl(epoll_, EPOLL_CTL_ADD, listen_, &e);
            return true;
        }
        error = "port " + std::to_string(config_.port) + " : " + std::strerror(errno);
        close(listen_);
        listen_ = -1;
    }
    return false;
}

void RtspServer::SetStreams(std::vector<Stream*> streams) {
    live_.resize(streams.size());
    for (size_t i = 0; i < streams.size(); i++) live_[i].source = streams[i];
}

int RtspServer::Viewers(int index) const {
    return int(std::count_if(clients_.begin(), clients_.end(), [&](const auto& c) { return c->playing && c->stream == index; }));
}

void RtspServer::Wake() {
    const uint64_t one = 1;
    (void)!write(event_, &one, sizeof one);
}

void RtspServer::Publish(int index, FramePtr frame) {
    {
        std::lock_guard<std::mutex> g(lock_);
        // Only if this loop is stuck; the watchdog of the system then restarts everything.
        if (arrived_.size() > 2000) return;
        arrived_.emplace_back(index, std::move(frame));
    }
    Wake();
}

void RtspServer::Poll(int ms) {
    epoll_event events[64];
    const int n = epoll_wait(epoll_, events, 64, ms);
    for (int i = 0; i < n; i++) {
        if (events[i].data.ptr == &event_) {
            uint64_t v;
            (void)!read(event_, &v, sizeof v);
        } else if (events[i].data.ptr == &listen_) {
            Accept();
        } else {
            Client& c = *static_cast<Client*>(events[i].data.ptr);
            if (events[i].events & (EPOLLERR | EPOLLHUP)) c.dead = true;
            if (!c.dead && (events[i].events & EPOLLIN)) Read(c);
            if (!c.dead && (events[i].events & EPOLLOUT)) Flush(c);
        }
    }
    std::vector<std::pair<int, FramePtr>> arrived;
    {
        std::lock_guard<std::mutex> g(lock_);
        arrived.swap(arrived_);
    }
    for (auto& [index, frame] : arrived) {
        if (size_t(index) >= live_.size()) continue;
        Live& l = live_[size_t(index)];
        l.last = frame->at;
        if (frame->key) {
            if (!frame->sdp.empty()) l.sdp = frame->sdp;
            l.key = frame;
            l.after.clear();
            l.complete = true;
        } else if (l.complete) {
            if (l.after.size() < kCatchUp) l.after.push_back(frame);
            else { l.complete = false; l.after.clear(); }
        }
        for (auto& c : clients_) if (c->playing && c->stream == index && !c->dead) Give(*c, frame);
    }
    Sweep();
}

void RtspServer::Accept() {
    for (;;) {
        sockaddr_storage a = {};
        socklen_t len = sizeof a;
        const int fd = accept4(listen_, reinterpret_cast<sockaddr*>(&a), &len, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) return;
        if (clients_.size() >= kMaxClients) { close(fd); continue; }
        int on = 1, lowat = 65536, idle = 20, every = 10, count = 3;
        unsigned timeout = 20000;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
        // The waiting pictures stay here, where they can be thrown away, and not in the system's own queue.
        setsockopt(fd, IPPROTO_TCP, TCP_NOTSENT_LOWAT, &lowat, sizeof lowat);
        // A device that left without a word.
        setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &timeout, sizeof timeout);
        setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on);
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &every, sizeof every);
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof count);
        auto c = std::make_unique<Client>();
        c->fd = fd;
        char text[INET6_ADDRSTRLEN] = "";
        if (a.ss_family == AF_INET6) inet_ntop(AF_INET6, &reinterpret_cast<sockaddr_in6*>(&a)->sin6_addr, text, sizeof text);
        else inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(&a)->sin_addr, text, sizeof text);
        c->address = text;
        if (c->address.rfind("::ffff:", 0) == 0) c->address.erase(0, 7);
        c->nonce = RandomHex();
        c->session = RandomHex().substr(0, 16);
        c->since = c->heard = Clock::now();
        if (c->nonce.empty()) { close(fd); continue; }
        epoll_event e = {};
        e.events = EPOLLIN;
        e.data.ptr = c.get();
        epoll_ctl(epoll_, EPOLL_CTL_ADD, fd, &e);
        clients_.push_back(std::move(c));
    }
}

void RtspServer::Read(Client& c) {
    char buf[8192];
    const ssize_t n = recv(c.fd, buf, sizeof buf, 0);       // the rest, if any, comes with the next turn
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) { c.dead = true; return; }
    if (n < 0) return;
    c.heard = Clock::now();
    c.in.append(buf, size_t(n));
    while (!c.dead && !c.closing && !c.in.empty()) {
        if (c.in[0] == '$') {                               // receiver reports: not needed
            if (c.in.size() < 4) return;
            const size_t len = 4 + size_t(uint8_t(c.in[2]) << 8 | uint8_t(c.in[3]));
            if (c.in.size() < len) return;
            c.in.erase(0, len);
            continue;
        }
        const size_t e = c.in.find("\r\n\r\n");
        if (e == std::string::npos) {
            if (c.in.size() > 16384) c.dead = true;
            return;
        }
        const std::string request = c.in.substr(0, e + 2);
        const long body = std::atol(Header(request, "Content-Length").c_str());
        if (body < 0 || body > 8192) { c.dead = true; return; }
        if (c.in.size() < e + 4 + size_t(body)) return;
        c.in.erase(0, e + 4 + size_t(body));
        Handle(c, request);
    }
}

void RtspServer::Reply(Client& c, const std::string& cseq, const std::string& status, const std::string& headers, const std::string& body) {
    std::string s = "RTSP/1.0 " + status + "\r\n" + (cseq.empty() ? "" : "CSeq: " + cseq + "\r\n") + "Server: HibouDeNuitDVR\r\n" + headers;
    if (!body.empty()) s += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    c.out.push_back({nullptr, s + "\r\n" + body});
    Flush(c);
}

bool RtspServer::Login(Client& c, const std::string& method, const std::string& url, const std::string& headers) {
    const std::string a = Header(headers, "Authorization");
    if (strncasecmp(a.c_str(), "Digest ", 7) != 0) return false;
    const std::string uri = Field(a, "uri"), nc = Field(a, "nc"), cnonce = Field(a, "cnonce"), qop = Field(a, "qop");
    const std::string tail = qop.empty() ? "" : nc + ":" + cnonce + ":" + qop + ":";
    const std::string expected = Md5Hex(config_.key + ":" + c.nonce + ":" + tail + Md5Hex(method + ":" + uri));
    if (Field(a, "username") == config_.user && Field(a, "nonce") == c.nonce && PathOf(uri) == PathOf(url) &&
        SameText(Field(a, "response"), expected)) return true;
    // Each wrong password costs a second, and three of them the connection.
    c.failures++;
    c.hold = Clock::now() + std::chrono::seconds(1);
    Log("Identifiant ou mot de passe du DVR refusé pour " + c.address);
    return false;
}

// "/<address>/1" (normal), "/<address>/2" (reduced) or "/<address of a DVR>/canal3", with or without the track behind.
int RtspServer::FindStream(const std::string& url) const {
    std::string p = PathOf(url);
    if (const size_t t = p.find("/trackID="); t != std::string::npos) p.resize(t);
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    for (size_t i = 0; i < live_.size(); i++)
        if (p == live_[i].source->path) return int(i);
    return -1;
}

void RtspServer::Handle(Client& c, const std::string& request) {
    const size_t a = request.find(' '), b = request.find(' ', a + 1), eol = request.find("\r\n");
    if (a == std::string::npos || b == std::string::npos || b > eol || request.compare(b + 1, 7, "RTSP/1.") != 0) { c.dead = true; return; }
    const std::string method = request.substr(0, a), url = request.substr(a + 1, b - a - 1), headers = request.substr(eol + 2);
    std::string cseq = Header(headers, "CSeq");
    cseq = cseq.substr(0, std::min(cseq.find_first_not_of("0123456789"), size_t(10)));
    if (method == "OPTIONS") {
        Reply(c, cseq, "200 OK", "Public: OPTIONS, DESCRIBE, SETUP, PLAY, GET_PARAMETER, SET_PARAMETER, TEARDOWN\r\n");
        return;
    }
    // Once per connection: nobody else can speak in it.
    if (!c.logged && !(c.logged = Login(c, method, url, headers))) {
        if (c.failures >= 3) c.closing = true;
        Reply(c, cseq, "401 Unauthorized", std::string("WWW-Authenticate: Digest realm=\"") + kRealm + "\", nonce=\"" + c.nonce + "\", algorithm=MD5, qop=\"auth\"\r\n");
        return;
    }
    const std::string session = "Session: " + c.session + ";timeout=60\r\n";
    if (method == "DESCRIBE") {
        const int i = FindStream(url);
        if (i < 0) { Reply(c, cseq, "404 Not Found"); return; }
        Live& l = live_[size_t(i)];
        if (!Header(headers, "X-Hibou-Renew").empty()) {
            l.source->Renew();
            l.key = nullptr;                                // its pictures are of the past
            l.after.clear();
            l.complete = false;
        }
        if (!l.key || l.sdp.empty() || Clock::now() - l.last > std::chrono::seconds(6)) { Reply(c, cseq, "503 Service Unavailable", "Retry-After: 3\r\n"); return; }
        Reply(c, cseq, "200 OK", "Content-Type: application/sdp\r\nContent-Base: " + url + "/\r\n", l.sdp);
    } else if (method == "SETUP") {
        const int i = FindStream(url);
        if (i < 0) { Reply(c, cseq, "404 Not Found"); return; }
        if (c.playing) { Reply(c, cseq, "455 Method Not Valid in This State"); return; }
        if (Header(headers, "Transport").find("RTP/AVP/TCP") == std::string::npos) { Reply(c, cseq, "461 Unsupported Transport"); return; }
        c.stream = i;
        Reply(c, cseq, "200 OK", "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n" + session);
    } else if (method == "PLAY") {
        if (c.stream < 0) { Reply(c, cseq, "455 Method Not Valid in This State"); return; }
        Reply(c, cseq, "200 OK", session + "Range: npt=now-\r\n");
        if (c.playing || c.dead) return;
        c.playing = true;
        // A picture at once: the last key one, then what follows if it is short. Otherwise the movement starts with
        // the next key picture; sending everything since the last one would flood the decoder of the viewer.
        c.waitKey = false;
        Live& l = live_[size_t(c.stream)];
        if (l.key) Give(c, l.key);
        for (const auto& f : l.after) Give(c, f);
        c.waitKey = !l.complete;
    } else if (const std::string theirs = Header(headers, "X-Hibou-Cameras"); method == "GET_PARAMETER" && theirs.size() == 32) {
        // What a viewer needs to add all the cameras by itself, and to reach them while this program is away.
        std::vector<RelayCamera> list;
        for (const auto& cam : config_.cameras) {
            RelayCamera r;
            r.name = cam.name; r.brand = cam.brand; r.host = cam.host; r.port = cam.port; r.user = cam.user; r.password = cam.password;
            if (cam.brand == "autre") r.path = cam.path;
            if (cam.IsDvr()) r.channels = cam.channels;
            list.push_back(r);
        }
        Reply(c, cseq, "200 OK", session + "Content-Type: text/plain\r\n", Seal(RelayCamerasText(list), config_.key, c.nonce, theirs));
    } else if (method == "GET_PARAMETER" || method == "SET_PARAMETER") {
        Reply(c, cseq, "200 OK", session);
    } else if (method == "TEARDOWN") {
        c.playing = false;
        c.closing = true;
        Reply(c, cseq, "200 OK");
    } else {
        Reply(c, cseq, "501 Not Implemented");
    }
}

void RtspServer::Give(Client& c, const FramePtr& frame) {
    if (c.waitKey && !frame->key) return;
    // Late: forget the pictures not begun yet and start again on a key one.
    size_t queued = 0;
    const Item* oldest = nullptr;
    for (const auto& i : c.out) { queued += i.Data().size(); if (i.frame && !oldest) oldest = &i; }
    if (oldest && !c.waitKey && (queued > kMaxQueued || (oldest->frame->at < frame->at && frame->at - oldest->frame->at > kLate))) {
        const size_t before = c.out.size();
        for (auto i = c.out.begin(); i != c.out.end();) {
            const bool begun = i == c.out.begin() && c.sent > 0;
            i = i->frame && !begun ? c.out.erase(i) : std::next(i);
        }
        skipped_ += before - c.out.size();
        c.waitKey = true;
    }
    // Nothing goes behind a picture that still does not leave, not even a key one: it would be old when it arrives.
    if (c.waitKey && (!frame->key || (!c.out.empty() && c.out.front().frame))) { skipped_++; return; }
    c.waitKey = false;
    c.out.push_back({frame, {}});
    if (!c.wantWrite) Flush(c);
}

void RtspServer::Flush(Client& c) {
    if (c.hold > Clock::now()) return;                      // Sweep comes back to it
    while (!c.out.empty()) {
        const std::string& s = c.out.front().Data();
        const ssize_t n = send(c.fd, s.data() + c.sent, s.size() - c.sent, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) { Watch(c, true); return; }
        if (n < 0) { c.dead = true; return; }
        c.sent += size_t(n);
        if (c.sent < s.size()) continue;
        c.out.pop_front();
        c.sent = 0;
    }
    Watch(c, false);
    if (c.closing) c.dead = true;
}

void RtspServer::Watch(Client& c, bool write) {
    if (c.wantWrite == write) return;
    c.wantWrite = write;
    epoll_event e = {};
    e.events = EPOLLIN | (write ? uint32_t(EPOLLOUT) : 0);
    e.data.ptr = &c;
    epoll_ctl(epoll_, EPOLL_CTL_MOD, c.fd, &e);
}

void RtspServer::Sweep() {
    const auto now = Clock::now();
    for (auto i = clients_.begin(); i != clients_.end();) {
        Client& c = **i;
        if (!c.dead && c.hold != Clock::time_point() && c.hold <= now) { c.hold = {}; Flush(c); }
        // Not logged in quickly, or silent for a long time (the viewers speak every 25 s at least).
        if (!c.playing && now - c.since > std::chrono::seconds(20)) c.dead = true;
        if (now - c.heard > std::chrono::seconds(100)) c.dead = true;
        if (!c.dead) { ++i; continue; }
        close(c.fd);
        i = clients_.erase(i);
    }
}

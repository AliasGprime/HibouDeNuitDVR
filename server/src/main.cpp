// HibouDeNuit's own DVR, first part: one connection to each camera, its live picture given to all the viewers.
#include "rtsp_server.h"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <thread>

namespace {

volatile sig_atomic_t g_stop = 0;
RtspServer* g_server = nullptr;

void OnSignal(int) {
    g_stop = 1;
    if (g_server) g_server->Wake();
}

// Tells systemd that the program is ready, or still alive (its watchdog restarts it otherwise).
void Notify(const char* text) {
    const char* path = std::getenv("NOTIFY_SOCKET");
    if (!path || !*path) return;
    sockaddr_un a = {};
    a.sun_family = AF_UNIX;
    const size_t len = std::strlen(path);
    if (len >= sizeof a.sun_path) return;
    std::memcpy(a.sun_path, path, len);
    if (a.sun_path[0] == '@') a.sun_path[0] = 0;
    const int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    sendto(fd, text, std::strlen(text), MSG_NOSIGNAL, reinterpret_cast<sockaddr*>(&a), socklen_t(offsetof(sockaddr_un, sun_path) + len));
    close(fd);
}

void WriteStatus(const std::string& path, const std::vector<std::unique_ptr<Stream>>& streams, const RtspServer& server) {
    std::string s = "HibouDeNuit DVR " APP_VERSION "\n";
    char b[160];
    for (size_t i = 0; i < streams.size(); i++) {
        const Stream::Status st = streams[i]->GetStatus();
        std::snprintf(b, sizeof b, " | %.1f images/s, %.0f kbit/s, clé aux %.1f s | %d appareil(s) | %d coupure(s)\n", st.fps, st.kbits, st.keySeconds, server.Viewers(int(i)), st.restarts);
        s += streams[i]->label + " : " + st.text + b;
    }
    s += "Images sautées pour des appareils trop lents : " + std::to_string(server.Skipped()) + "\n";
    std::ofstream(path + ".nouveau", std::ios::trunc) << s;
    chmod((path + ".nouveau").c_str(), 0644);      // nothing secret in it
    std::rename((path + ".nouveau").c_str(), path.c_str());
}

int Serve(const std::string& configPath, const std::string& statusPath) {
    ServerConfig config;
    std::string error;
    if (!LoadConfig(configPath, config, error)) { Log("Réglages : " + error); return 78; }
    struct sigaction sa = {};
    sa.sa_handler = OnSignal;
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);
    signal(SIGPIPE, SIG_IGN);

    RtspServer server(config);
    if (!server.Listen(error)) { Log(error); return 1; }
    g_server = &server;
    std::vector<std::unique_ptr<Stream>> streams;
    std::vector<Stream*> list;
    const Stream::FrameFn publish = [&](int i, FramePtr f) { server.Publish(i, std::move(f)); };
    for (const auto& cam : config.cameras) {
        if (cam.IsDvr()) {
            auto connection = std::make_shared<SwannDvr>(cam);
            for (int ch = 0; ch < cam.channels; ch++) {
                streams.push_back(std::make_unique<SwannStream>(int(streams.size()), cam, ch, connection, publish));
                list.push_back(streams.back().get());
            }
            continue;
        }
        for (bool low : {false, true}) {
            if (low && !cam.HasLow()) continue;
            streams.push_back(std::make_unique<CameraStream>(int(streams.size()), cam, low, publish));
            list.push_back(streams.back().get());
        }
    }
    server.SetStreams(list);
    Log("HibouDeNuit DVR " APP_VERSION " : " + std::to_string(config.cameras.size()) + " source(s), port " + std::to_string(config.port));

    // Opening a connection again can take a moment: not in the thread that serves the viewers.
    std::atomic<int64_t> checked{NowMs()};
    std::mutex m;
    std::condition_variable cv;
    bool quit = false;
    std::thread checker([&] {
        std::unique_lock<std::mutex> g(m);
        while (!cv.wait_for(g, std::chrono::seconds(1), [&] { return quit; })) {
            for (auto& s : streams) s->Check();
            checked = NowMs();
        }
    });
    Notify("READY=1");
    int64_t alive = 0, status = 0;
    while (!g_stop) {
        server.Poll(1000);
        const int64_t now = NowMs();
        if (now - alive > 5000 && now - checked < 60000) { Notify("WATCHDOG=1"); alive = now; }
        if (now - status > 5000) { WriteStatus(statusPath, streams, server); status = now; }
    }
    Notify("STOPPING=1");
    {
        std::lock_guard<std::mutex> g(m);
        quit = true;
    }
    cv.notify_all();
    checker.join();
    streams.clear();
    g_server = nullptr;
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string command = argc > 1 ? argv[1] : "";
    const std::string config = argc > 2 ? argv[2] : kConfigPath, status = argc > 3 ? argv[3] : kStatusPath;
    if (command == "servir") return Serve(config, status);
    if (command == "configurer") {
        umask(077);
        const int rc = Configure(config);
        if (rc == 0 && config == kConfigPath) {
            std::cout << "Redémarrage du DVR…\n" << std::flush;
            return std::system("systemctl restart hibou-dvr") == 0 ? 0 : 1;
        }
        return rc;
    }
    if (command == "etat") {
        std::ifstream f(argc > 2 ? argv[2] : kStatusPath);
        if (!f) { std::cout << "Le DVR ne fonctionne pas.\n"; return 1; }
        std::cout << f.rdbuf();
        return 0;
    }
    std::cout << "HibouDeNuit DVR " APP_VERSION "\n"
                 "  hibou-dvr etat         ce que fait le DVR en ce moment\n"
                 "  hibou-dvr configurer   caméras et mot de passe (avec sudo)\n";
    return command.empty() ? 0 : 2;
}

// A viewer without a window: same connection code as the real ones. Checks the pictures of tests/fausse_camera.py, which
// carry a number and the time they were made, and prints one line of JSON per second.
#include "config.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

int main(int argc, char** argv) {
    if (argc < 9) { std::puts("faux-client relay port user password camera cameraPort low(0/1) seconds"); return 2; }
    RelayConfig relay;
    relay.enabled = std::strcmp(argv[1], "-") != 0;
    relay.host = argv[1]; relay.port = std::atoi(argv[2]); relay.user = argv[3]; relay.password = argv[4];
    IpCamConfig cam;
    cam.enabled = true;
    cam.host = argv[5]; cam.port = std::atoi(argv[6]); cam.lowRes = argv[7][0] == '1';
    cam.user = "essai"; cam.password = "essai"; cam.path = IpCamConfig::kTapoPath;
    std::mutex lock;
    long frames = 0, keys = 0, holes = 0, bad = 0;
    double worst = 0, sum = 0, first = -1;
    uint64_t last = 0;
    std::string state;
    const auto start = std::chrono::steady_clock::now();
    auto since = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
    RtspClient client(cam, [&](RtspClient::State s, const std::string& m) {
        std::lock_guard<std::mutex> g(lock);
        state = std::to_string(int(s)) + " " + m;
    }, [&](std::vector<uint8_t>&& d, bool key, bool) {
        std::lock_guard<std::mutex> g(lock);
        if (first < 0) first = since();
        // The last unit is the picture: start code, header (1 or 2 bytes), then "HIBO", number, time, filling, checksum.
        static const char mark[] = "HIBO";
        size_t p = std::string::npos;
        for (size_t i = 0; i + 40 < d.size() && p == std::string::npos && i < 400; i++) if (!std::memcmp(&d[i], mark, 4)) p = i;
        if (p == std::string::npos) { bad++; return; }
        auto hex = [&](size_t off, size_t n) { return std::strtoull(std::string(reinterpret_cast<char*>(&d[p + off]), n).c_str(), nullptr, 16); };
        const uint64_t number = hex(4, 12), ms = hex(16, 12);
        uint8_t x = 0;
        for (size_t i = p; i + 1 < d.size(); i++) x = uint8_t(x * 3 + d[i]);
        if ((x | 1) != d.back()) bad++;
        if (!key && number != last + 1) holes++;     // a key picture may come after a jump, another one never
        last = number;
        frames++;
        keys += key;
        const double now = double(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
        const double late = now - double(ms);
        if (!(key && frames == 1)) { sum += late; if (late > worst) worst = late; }
    }, relay);
    client.Start();
    const int seconds = std::atoi(argv[8]);
    for (int i = 0; i < seconds; i++) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        std::lock_guard<std::mutex> g(lock);
        std::printf("{\"t\":%.0f,\"images\":%ld,\"cles\":%ld,\"trous\":%ld,\"abimees\":%ld,\"retard\":%.1f,\"pire\":%.0f,\"premiere\":%.2f,\"etat\":\"%s\"}\n",
                    since(), frames, keys, holes, bad, frames ? sum / double(frames) : 0, worst, first, state.c_str());
        std::fflush(stdout);
        frames = keys = 0;
        sum = worst = 0;
    }
    client.Stop();
}

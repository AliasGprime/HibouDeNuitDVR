// Computer statistics on Linux: /proc and /sys (hwmon sensors, amdgpu), NVML for NVIDIA cards.
#include "nvml.h"
#include "perf.h"

#include <sys/statvfs.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace {

std::string ReadText(const fs::path& p) {
    std::ifstream f(p);
    std::string s;
    std::getline(f, s);
    return s;
}

double ReadNumber(const fs::path& p) {
    std::ifstream f(p);
    double v;
    return f >> v ? v : PerfSample::kNone;
}

std::vector<fs::path> List(const fs::path& dir) {
    std::vector<fs::path> v;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) v.push_back(it->path());
    std::sort(v.begin(), v.end());
    return v;
}

class LinuxPerfSource : public PerfSource {
public:
    explicit LinuxPerfSource(fs::path root) : root_(std::move(root)) {
        FindCpuSensor();
        FindCard();
    }

    void Read(PerfSample& s) override {
        ReadCpu(s);
        if (!cpuTemp_.empty()) s.cpuTemp = ReadNumber(cpuTemp_) / 1000;
        ReadMemory(s);
        if (!nvml_.Read(s)) ReadCard(s);
        ReadNetwork(s);
        struct statvfs d;
        if (statvfs("/", &d) == 0 && d.f_blocks > 0) {
            s.diskUsed = double(d.f_blocks - d.f_bfree) * d.f_frsize;
            s.diskTotal = s.diskUsed + double(d.f_bavail) * d.f_frsize;   // like df
        }
    }

private:
    void FindCpuSensor() {
        // Whole-CPU sensor: AMD "Tdie"/"Tctl", Intel "Package id 0"; otherwise the first temperature.
        for (const fs::path& h : List(root_ / "sys/class/hwmon")) {
            std::string name = ReadText(h / "name");
            if (name != "k10temp" && name != "zenpower" && name != "coretemp" && name != "cpu_thermal") continue;
            int best = 99;
            for (const fs::path& f : List(h)) {
                std::string n = f.filename().string();
                if (n.rfind("temp", 0) != 0 || n.size() < 6 || n.substr(n.size() - 6) != "_input") continue;
                std::string label = ReadText(h / (n.substr(0, n.size() - 6) + "_label"));
                int rank = label == "Tdie" ? 0 : label == "Tctl" ? 1 : label.rfind("Package", 0) == 0 ? 1 : 2;
                if (rank < best) { best = rank; cpuTemp_ = f; }
            }
            if (!cpuTemp_.empty()) return;
        }
        for (const fs::path& z : List(root_ / "sys/class/thermal"))
            if (ReadText(z / "type") == "x86_pkg_temp") { cpuTemp_ = z / "temp"; return; }
    }

    void FindCard() {
        // The card with the most memory of its own (a dedicated card rather than the integrated one).
        double best = -1;
        for (const fs::path& c : List(root_ / "sys/class/drm")) {
            std::string n = c.filename().string();
            if (n.rfind("card", 0) != 0 || n.find('-') != std::string::npos) continue;  // "card0-HDMI-A-1" = an output
            fs::path dev = c / "device";
            double vram = ReadNumber(dev / "mem_info_vram_total");
            if (std::isnan(vram)) vram = 0;
            if (vram <= best) continue;
            best = vram;
            card_ = dev;
            cardSensors_.clear();
            for (const fs::path& h : List(dev / "hwmon")) { cardSensors_ = h; break; }
        }
    }

    void ReadCard(PerfSample& s) {
        if (card_.empty()) return;
        s.gpuLoad = ReadNumber(card_ / "gpu_busy_percent");
        s.vramUsed = ReadNumber(card_ / "mem_info_vram_used");
        s.vramTotal = ReadNumber(card_ / "mem_info_vram_total");
        if (cardSensors_.empty()) return;
        s.gpuTemp = ReadNumber(cardSensors_ / "temp1_input") / 1000;
        double w = ReadNumber(cardSensors_ / "power1_average");
        if (std::isnan(w)) w = ReadNumber(cardSensors_ / "power1_input");
        s.gpuWatts = w / 1e6;
    }

    void ReadCpu(PerfSample& s) {
        std::ifstream f(root_ / "proc/stat");
        std::string cpu;
        double v[8] = {};
        f >> cpu;
        for (double& x : v) f >> x;
        if (f) {
            double idle = v[3] + v[4], total = 0;   // idle + iowait
            for (double x : v) total += x;
            if (prevTotal_ > 0 && total > prevTotal_) s.cpuLoad = 100 * (1 - (idle - prevIdle_) / (total - prevTotal_));
            prevIdle_ = idle;
            prevTotal_ = total;
        }
        double sum = 0;
        int n = 0;
        for (const fs::path& c : List(root_ / "sys/devices/system/cpu")) {
            double khz = ReadNumber(c / "cpufreq/scaling_cur_freq");
            if (!std::isnan(khz)) { sum += khz / 1000; n++; }
        }
        if (n == 0) {
            std::ifstream info(root_ / "proc/cpuinfo");
            for (std::string line; std::getline(info, line);)
                if (line.rfind("cpu MHz", 0) == 0) {
                    size_t c = line.find(':');
                    if (c != std::string::npos) { std::istringstream ss(line.substr(c + 1)); double m; if (ss >> m) { sum += m; n++; } }
                }
        }
        if (n > 0) s.cpuMhz = sum / n;
    }

    void ReadMemory(PerfSample& s) {
        std::ifstream f(root_ / "proc/meminfo");
        double total = PerfSample::kNone, avail = PerfSample::kNone, kb;
        std::string key;
        for (std::string line; std::getline(f, line);) {
            std::istringstream ss(line);
            if (!(ss >> key >> kb)) continue;
            if (key == "MemTotal:") total = kb * 1024;
            if (key == "MemAvailable:") avail = kb * 1024;
        }
        s.ramTotal = total;
        s.ramUsed = total - avail;
    }

    void ReadNetwork(PerfSample& s) {
        // Physical adapters only: a VPN or a bridge would count the same traffic twice.
        double in = 0, out = 0;
        for (const fs::path& n : List(root_ / "sys/class/net")) {
            std::error_code ec;
            if (!fs::exists(n / "device", ec)) continue;
            double r = ReadNumber(n / "statistics/rx_bytes"), t = ReadNumber(n / "statistics/tx_bytes");
            if (!std::isnan(r) && !std::isnan(t)) { in += r; out += t; }
        }
        auto now = std::chrono::steady_clock::now();
        if (haveNet_) {
            double sec = std::chrono::duration<double>(now - prevNetTime_).count();
            if (sec > 0) {
                s.netDown = std::max(0.0, in - prevIn_) / sec;
                s.netUp = std::max(0.0, out - prevOut_) / sec;
            }
        }
        haveNet_ = true;
        prevNetTime_ = now;
        prevIn_ = in;
        prevOut_ = out;
    }

    fs::path root_, cpuTemp_, card_, cardSensors_;
    Nvml nvml_;
    double prevIdle_ = 0, prevTotal_ = 0, prevIn_ = 0, prevOut_ = 0;
    bool haveNet_ = false;
    std::chrono::steady_clock::time_point prevNetTime_;
};

}  // namespace

std::unique_ptr<PerfSource> CreatePerfSource() {
#ifdef HIBOU_TEST_PERF  // test builds only: a folder imitating /proc and /sys
    if (const char* root = std::getenv("HIBOU_SYSROOT")) return std::make_unique<LinuxPerfSource>(root);
#endif
    return std::make_unique<LinuxPerfSource>("/");
}

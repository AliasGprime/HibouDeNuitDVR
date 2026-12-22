#include "perf.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cwchar>
#include <sstream>

std::vector<int> DefaultPerfOrder() {
    std::vector<int> v;
    for (int i = 0; i < PERF_ITEM_COUNT; i++) v.push_back(i);
    return v;
}

std::string PerfOrderText(const std::vector<int>& order) {
    std::string s;
    for (int i : order) s += (s.empty() ? "" : ",") + std::to_string(i);
    return s;
}

std::vector<int> ParsePerfOrder(const std::string& text) {
    std::vector<int> v;
    auto add = [&](int i) {
        if (i >= 0 && i < PERF_ITEM_COUNT && std::find(v.begin(), v.end(), i) == v.end()) v.push_back(i);
    };
    std::stringstream ss(text);
    for (std::string item; std::getline(ss, item, ',');) {
        try { add(std::stoi(item)); } catch (...) {}
    }
    for (int i : DefaultPerfOrder()) add(i);
    return v;
}

const wchar_t* PerfItemName(int item) {
    switch (item) {
    case PERF_CPU: return L"Utilisation du CPU";
    case PERF_CPU_TEMP: return L"Température du CPU";
    case PERF_CPU_FREQ: return L"Fréquence du CPU";
    case PERF_RAM: return L"Mémoire RAM";
    case PERF_GPU: return L"Utilisation de la carte graphique";
    case PERF_VRAM: return L"Mémoire de la carte graphique";
    case PERF_GPU_TEMP: return L"Température de la carte graphique";
    case PERF_GPU_POWER: return L"Consommation de la carte graphique";
    case PERF_NETWORK: return L"Débit réseau";
    case PERF_DISK: return L"Espace du disque système";
    }
    return L"";
}

namespace {

// Fixed decimals with a French decimal comma, whatever the locale.
std::wstring Num(double v, int decimals) {
    wchar_t buf[64];
    std::swprintf(buf, 64, L"%.*f", decimals, v);
    for (wchar_t* p = buf; *p; p++) if (*p == L'.') *p = L',';
    return buf;
}

int Level(double v, double high, double veryHigh) { return v >= veryHigh ? 2 : v >= high ? 1 : 0; }

PerfRow Percent(const wchar_t* label, double pct) {
    if (std::isnan(pct)) return {label, L"n/d", -1, -1};
    pct = std::clamp(pct, 0.0, 100.0);
    return {label, Num(pct, 0) + L" %", pct / 100, Level(pct, 80, 95)};
}

PerfRow Bytes(const wchar_t* label, double used, double total) {
    if (std::isnan(used) || std::isnan(total) || total <= 0) return {label, L"n/d", -1, -1};
    const double go = 1024.0 * 1024 * 1024;
    double f = std::clamp(used / total, 0.0, 1.0);
    int dec = total / go >= 100 ? 0 : 1;
    return {label, Num(f * 100, 0) + L" %  (" + Num(used / go, dec) + L" / " + Num(total / go, dec) + L" Go)", f,
            Level(f * 100, 80, 95)};
}

PerfRow Temp(const wchar_t* label, double c, double high, double veryHigh) {
    if (std::isnan(c)) return {label, L"n/d", -1, -1};
    return {label, Num(c, 0) + L" °C", -1, Level(c, high, veryHigh)};
}

std::wstring Rate(double bytes) {
    if (bytes >= 1024 * 1024) return Num(bytes / (1024 * 1024), 1) + L" Mo/s";
    return Num(bytes / 1024, 0) + L" Ko/s";
}

}  // namespace

std::vector<PerfRow> PerfRows(const PerfSample& s, const PerfConfig& config) {
    std::vector<PerfRow> rows;
    for (int i : config.order) {
        if (!(config.items & (1u << i))) continue;
        switch (i) {
        case PERF_CPU: rows.push_back(Percent(L"CPU", s.cpuLoad)); break;
        case PERF_CPU_TEMP: rows.push_back(Temp(L"Temp. CPU", s.cpuTemp, 80, 90)); break;
        case PERF_CPU_FREQ:
            if (std::isnan(s.cpuMhz)) rows.push_back({L"Fréq. CPU", L"n/d", -1, -1});
            else rows.push_back({L"Fréq. CPU", Num(s.cpuMhz / 1000, 2) + L" GHz", -1, 0});
            break;
        case PERF_RAM: rows.push_back(Bytes(L"RAM", s.ramUsed, s.ramTotal)); break;
        case PERF_GPU: rows.push_back(Percent(L"GPU", s.gpuLoad)); break;
        case PERF_VRAM: rows.push_back(Bytes(L"RAM GPU", s.vramUsed, s.vramTotal)); break;
        case PERF_GPU_TEMP: rows.push_back(Temp(L"Temp. GPU", s.gpuTemp, 80, 90)); break;
        case PERF_GPU_POWER:
            if (std::isnan(s.gpuWatts)) rows.push_back({L"Conso. GPU", L"n/d", -1, -1});
            else rows.push_back({L"Conso. GPU", Num(s.gpuWatts, 0) + L" W", -1, 0});
            break;
        case PERF_NETWORK:
            if (std::isnan(s.netDown) || std::isnan(s.netUp)) rows.push_back({L"Réseau", L"n/d", -1, -1});
            else rows.push_back({L"Réseau", L"↓ " + Rate(s.netDown) + L"   ↑ " + Rate(s.netUp), -1, 0});
            break;
        case PERF_DISK: rows.push_back(Bytes(L"Disque", s.diskUsed, s.diskTotal)); break;
        }
    }
    if (!config.bars) for (auto& r : rows) r.fraction = -1;
    return rows;
}

PerfColors PerfPalette(unsigned background) {
    double luma = 0.299 * (background >> 16 & 255) + 0.587 * (background >> 8 & 255) + 0.114 * (background & 255);
    if (luma < 128) return {0xFFFFFFFF, 0x8CFFFFFF, 0x38FFFFFF, {0xFFA0FFA0, 0xFFFFB84D, 0xFFFF7373}};
    return {0xFF101010, 0x99000000, 0x30000000, {0xFF0A5C14, 0xFF7A3D00, 0xFFA00000}};
}

PerfFit FitPerfRows(const std::vector<PerfRow>& rows, float w, float h, float maxFont) {
    const float kBarRow = 0.45f;   // in text lines
    float units = 0;
    for (const auto& r : rows) units += r.fraction >= 0 ? 1 + kBarRow : 1;
    PerfFit f;
    if (units <= 0) return f;
    // w / 17: the longest row ("RAM GPU  45 %  (12,3 / 31,9 Go)") stays on one line.
    f.font = std::max(1.f, std::min({h / units * 0.72f, w / 17, maxFont}));
    f.line = f.font / 0.72f;
    f.bar = std::max(2.f, f.line * 0.22f);
    f.barRow = f.line * kBarRow;
    f.top = std::max(0.f, (h - units * f.line) / 2);
    return f;
}

void PerfMonitor::Start() {
    if (thread_.joinable()) return;
    stop_ = false;
    latest_ = PerfSample();
    thread_ = std::thread([this] {
        std::unique_ptr<PerfSource> source = CreatePerfSource();
        PerfSample s;
        source->Read(s);   // first reading: starting point of the rates
        auto wait = std::chrono::milliseconds(300);
        for (;;) {
            {
                std::unique_lock<std::mutex> lk(lock_);
                if (cv_.wait_for(lk, wait, [this] { return stop_; })) return;
            }
            wait = std::chrono::milliseconds(1000);
            PerfSample fresh;
            source->Read(fresh);
            std::lock_guard<std::mutex> g(lock_);
            latest_ = fresh;
        }
    });
}

void PerfMonitor::Stop() {
    {
        std::lock_guard<std::mutex> g(lock_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

PerfSample PerfMonitor::Latest() {
    std::lock_guard<std::mutex> g(lock_);
    return latest_;
}

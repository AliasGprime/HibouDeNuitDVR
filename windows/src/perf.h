// "Performances" widget: computer statistics shown in a layout cell, like a camera.
// Shared by the Windows and Linux apps; each platform provides its own PerfSource (perf_source.cpp).
#pragma once
#include <condition_variable>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Items the user can show or hide (bit numbers of the saved mask: never renumber).
enum PerfItem { PERF_CPU = 0, PERF_CPU_TEMP, PERF_CPU_FREQ, PERF_RAM, PERF_GPU, PERF_VRAM, PERF_GPU_TEMP,
                PERF_GPU_POWER, PERF_NETWORK, PERF_DISK, PERF_ITEM_COUNT };

constexpr unsigned kPerfDefaultItems = 1u << PERF_CPU | 1u << PERF_CPU_TEMP | 1u << PERF_RAM | 1u << PERF_GPU |
                                       1u << PERF_VRAM | 1u << PERF_GPU_TEMP;

// All items, in their original order.
std::vector<int> DefaultPerfOrder();

// What the user chose for the widget ([Performances] section of the settings).
struct PerfConfig {
    bool enabled = false;
    unsigned items = kPerfDefaultItems;
    std::vector<int> order = DefaultPerfOrder();   // every item once, top to bottom
    bool bars = true;       // progress bars under the percentages
    unsigned background = 0;   // 0xRRGGBB, black like the rest of the window
};

// Order as saved in the settings: "0,3,1,...". Parsing always gives every item once: unknown
// numbers and duplicates are dropped, missing items (added by a newer version) go at the end.
std::string PerfOrderText(const std::vector<int>& order);
std::vector<int> ParsePerfOrder(const std::string& text);

// Full name of an item, for the settings dialog.
const wchar_t* PerfItemName(int item);

// One measurement. NaN = not available on this computer.
struct PerfSample {
    static constexpr double kNone = std::numeric_limits<double>::quiet_NaN();
    double cpuLoad = kNone, cpuTemp = kNone, cpuMhz = kNone;                  // %, °C, MHz
    double ramUsed = kNone, ramTotal = kNone;                                 // bytes
    double gpuLoad = kNone, gpuTemp = kNone, gpuWatts = kNone;                // %, °C, W
    double vramUsed = kNone, vramTotal = kNone;                               // bytes
    double netDown = kNone, netUp = kNone;                                    // bytes/s
    double diskUsed = kNone, diskTotal = kNone;                               // bytes, system disk
};

struct PerfRow {
    std::wstring label, value;
    double fraction = -1;   // progress bar 0..1, -1 = no bar
    int level = 0;          // 0 = normal, 1 = high, 2 = very high, -1 = not available
};

// Lines to draw for the selected items.
std::vector<PerfRow> PerfRows(const PerfSample& s, const PerfConfig& config);

// Colors (0xAARRGGBB) that stay readable on the chosen background, light or dark.
struct PerfColors {
    unsigned text, dim, track;
    unsigned level[3];      // normal, high, very high
};
PerfColors PerfPalette(unsigned background);

// Sizes that make the rows fit in a w x h area.
struct PerfFit {
    float font = 0;      // text size
    float line = 0;      // height of a text line
    float bar = 0;       // bar thickness (drawn right under the line)
    float barRow = 0;    // extra height of a row that has a bar
    float top = 0;       // offset of the first row (rows are centered vertically)
};
PerfFit FitPerfRows(const std::vector<PerfRow>& rows, float w, float h, float maxFont);

// Reads the sensors. Used from the monitor's thread only.
struct PerfSource {
    virtual ~PerfSource() = default;
    virtual void Read(PerfSample& s) = 0;   // called about once per second
};
std::unique_ptr<PerfSource> CreatePerfSource();

// Measures in the background while the widget is displayed.
class PerfMonitor {
public:
    ~PerfMonitor() { Stop(); }
    void Start();
    void Stop();
    PerfSample Latest();

private:
    std::thread thread_;
    std::mutex lock_;
    std::condition_variable cv_;
    bool stop_ = false;
    PerfSample latest_;
};

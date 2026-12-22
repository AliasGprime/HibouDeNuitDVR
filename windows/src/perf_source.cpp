// Computer statistics on Windows. GPU: NVML (NVIDIA), otherwise the same counters as the Task
// Manager. Windows gives no access to the CPU temperature without a kernel driver, so it is read
// from HWiNFO (shared memory support enabled) or Core Temp when one of them is running.
#include <winsock2.h>
#include <windows.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <dxgi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <wrl/client.h>

#include "nvml.h"
#include "perf.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

using Microsoft::WRL::ComPtr;

namespace {

double FromFileTime(const FILETIME& f) { return double((ULONGLONG(f.dwHighDateTime) << 32) | f.dwLowDateTime); }

// Read-only view of another program's shared memory.
class SharedView {
public:
    explicit SharedView(const wchar_t* name) {
        map_ = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
        if (map_) data_ = static_cast<const BYTE*>(MapViewOfFile(map_, FILE_MAP_READ, 0, 0, 0));
        MEMORY_BASIC_INFORMATION mbi = {};
        if (data_ && VirtualQuery(data_, &mbi, sizeof(mbi))) size_ = mbi.RegionSize;
    }
    ~SharedView() {
        if (data_) UnmapViewOfFile(data_);
        if (map_) CloseHandle(map_);
    }
    SharedView(const SharedView&) = delete;
    SharedView& operator=(const SharedView&) = delete;
    const BYTE* At(size_t offset, size_t len) const {
        return data_ && offset <= size_ && len <= size_ - offset ? data_ + offset : nullptr;
    }
private:
    HANDLE map_ = nullptr;
    const BYTE* data_ = nullptr;
    size_t size_ = 0;
};

double CoreTempTemperature() {
#pragma pack(push, 4)
    struct Data {
        UINT load[256], tjMax[128], coreCount, cpuCount;
        float temp[256], vid, cpuSpeed, fsbSpeed, multiplier;
        char cpuName[100];
        BYTE fahrenheit, deltaToTjMax;
    };
#pragma pack(pop)
    SharedView v(L"CoreTempMappingObject");
    auto* d = reinterpret_cast<const Data*>(v.At(0, sizeof(Data)));
    if (!d) return PerfSample::kNone;
    double best = PerfSample::kNone;
    UINT n = std::min<UINT>(d->coreCount * std::max<UINT>(d->cpuCount, 1), 256);
    for (UINT i = 0; i < n; i++) {
        double t = d->temp[i];
        if (d->deltaToTjMax) t = d->tjMax[d->coreCount ? std::min<UINT>(i / d->coreCount, 127) : 0] - t;
        if (d->fahrenheit) t = (t - 32) * 5 / 9;
        if (t > 0 && t < 150 && !(best >= t)) best = t;
    }
    return best;
}

double HwinfoTemperature() {
#pragma pack(push, 1)
    struct Header {
        DWORD signature, version, revision;
        LONGLONG pollTime;
        DWORD sensorOffset, sensorSize, sensorCount, readingOffset, readingSize, readingCount;
    };
    struct Reading {
        DWORD type, sensorIndex, id;
        char label[128], userLabel[128], unit[16];
        double value;
    };
#pragma pack(pop)
#ifdef HIBOU_TEST_PERF
    SharedView v(L"HWiNFO_TEST");
#else
    SharedView v(L"Global\\HWiNFO_SENS_SM2");
#endif
    auto* h = reinterpret_cast<const Header*>(v.At(0, sizeof(Header)));
    if (!h || (h->signature != 0x53695748 && h->signature != 0x48576953) /* "HWiS" */ || h->readingSize < sizeof(Reading)) return PerfSample::kNone;
    // Whole-CPU sensors, best first (AMD, then Intel, then motherboard).
    static const char* const names[] = {"CPU (Tctl/Tdie)", "CPU Die (average)", "CPU Package", "Core Max", "CPU"};
    int bestRank = int(std::size(names));
    double best = PerfSample::kNone;
    for (DWORD i = 0; i < h->readingCount && i < 10000; i++) {
        auto* r = reinterpret_cast<const Reading*>(v.At(h->readingOffset + size_t(i) * h->readingSize, sizeof(Reading)));
        if (!r) break;
        if (r->type != 1 || !(r->value > 0 && r->value < 150)) continue;  // 1 = temperature
        for (int k = 0; k < bestRank; k++)
            if (std::strncmp(r->label, names[k], sizeof(r->label)) == 0) {
                bestRank = k;
                best = std::strchr(r->unit, 'F') ? (r->value - 32) * 5 / 9 : r->value;
            }
    }
    return best;
}

// Any vendor (WDDM 2.4+): what the Task Manager shows.
class GenericGpu {
public:
    GenericGpu() {
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return;
        // The card with the most memory of its own.
        ComPtr<IDXGIAdapter1> a;
        for (UINT i = 0; factory->EnumAdapters1(i, a.ReleaseAndGetAddressOf()) == S_OK; i++) {
            DXGI_ADAPTER_DESC1 d = {};
            if (FAILED(a->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
            if (found_ && d.DedicatedVideoMemory <= total_) continue;
            found_ = true;
            total_ = d.DedicatedVideoMemory;
            luid_ = d.AdapterLuid;
        }
        if (!found_) return;
        wchar_t luid[64], path[160];
        swprintf_s(luid, L"luid_0x%08X_0x%08X", unsigned(luid_.HighPart), unsigned(luid_.LowPart));
        if (PdhOpenQueryW(nullptr, 0, &query_) != ERROR_SUCCESS) { query_ = nullptr; return; }
        swprintf_s(path, L"\\GPU Engine(*%s*)\\Utilization Percentage", luid);
        if (PdhAddEnglishCounterW(query_, path, 0, &engines_) != ERROR_SUCCESS) engines_ = nullptr;
        swprintf_s(path, L"\\GPU Adapter Memory(%s*)\\Dedicated Usage", luid);
        if (PdhAddEnglishCounterW(query_, path, 0, &memory_) != ERROR_SUCCESS) memory_ = nullptr;
        if (HMODULE gdi = GetModuleHandleW(L"gdi32.dll")) {
            open_ = reinterpret_cast<KmtFn>(reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid")));
            query2_ = reinterpret_cast<KmtFn>(reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTQueryAdapterInfo")));
            close_ = reinterpret_cast<KmtFn>(reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTCloseAdapter")));
        }
    }
    ~GenericGpu() { if (query_) PdhCloseQuery(query_); }

    void Read(PerfSample& s) {
        if (!found_) return;
        if (query_ && PdhCollectQueryData(query_) == ERROR_SUCCESS) {
            // Processes add up on each engine; the busiest engine is the card's usage.
            std::map<std::wstring, double> perEngine;
            if (ForEach(engines_, [&](const std::wstring& name, double v) {
                    size_t p = name.find(L"_eng_");
                    perEngine[p == std::wstring::npos ? name : name.substr(p)] += v;
                })) {
                double load = 0;
                for (const auto& e : perEngine) load = std::max(load, e.second);
                s.gpuLoad = std::min(load, 100.0);
            }
            double used = 0;
            if (ForEach(memory_, [&](const std::wstring&, double v) { used += v; }) && total_ > 0) {
                s.vramUsed = used;
                s.vramTotal = double(total_);
            }
        }
        ReadTemperature(s);
    }

private:
    using KmtFn = LONG(WINAPI*)(void*);

    template <typename Fn>
    bool ForEach(PDH_HCOUNTER counter, Fn fn) {
        if (!counter) return false;
        DWORD size = 0, count = 0;
        if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &count, nullptr) != LONG(PDH_MORE_DATA)) return false;
        buf_.resize(size);
        auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf_.data());
        if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &count, items) != ERROR_SUCCESS) return false;
        for (DWORD i = 0; i < count; i++)
            if (items[i].FmtValue.CStatus == PDH_CSTATUS_VALID_DATA || items[i].FmtValue.CStatus == PDH_CSTATUS_NEW_DATA)
                fn(items[i].szName, items[i].FmtValue.doubleValue);
        return count > 0;
    }

    void ReadTemperature(PerfSample& s) {
        if (!open_ || !query2_ || !close_) return;
        struct { LUID luid; UINT adapter; } o = {luid_, 0};
        if (open_(&o) != 0) return;
        // D3DKMT_ADAPTER_PERFDATA, query type KMTQAITYPE_ADAPTERPERFDATA.
        struct {
            ULONG physicalAdapter;
            ULONGLONG memoryFrequency, maxMemoryFrequency, maxMemoryFrequencyOC, memoryBandwidth, pcieBandwidth;
            ULONG fanRpm, power, temperature;   // temperature in tenths of a degree
            UCHAR powerStateOverride;
        } perf = {};
        struct { UINT adapter; UINT type; void* data; UINT size; } q = {o.adapter, 62, &perf, sizeof(perf)};
        if (query2_(&q) == 0 && perf.temperature > 0) s.gpuTemp = perf.temperature / 10.0;
        UINT c = o.adapter;
        close_(&c);
    }

    bool found_ = false;
    SIZE_T total_ = 0;
    LUID luid_ = {};
    PDH_HQUERY query_ = nullptr;
    PDH_HCOUNTER engines_ = nullptr, memory_ = nullptr;
    std::vector<BYTE> buf_;
    KmtFn open_ = nullptr, query2_ = nullptr, close_ = nullptr;
};

class WindowsPerfSource : public PerfSource {
public:
    WindowsPerfSource() {
        DWORD len = sizeof(baseMhz_);
        RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"~MHz", RRF_RT_REG_DWORD,
                     nullptr, &baseMhz_, &len);
        if (PdhOpenQueryW(nullptr, 0, &query_) != ERROR_SUCCESS) { query_ = nullptr; return; }
        // Same definitions as the Task Manager (they take the current frequency into account).
        if (PdhAddEnglishCounterW(query_, L"\\Processor Information(_Total)\\% Processor Utility", 0, &utility_) != ERROR_SUCCESS)
            utility_ = nullptr;
        if (PdhAddEnglishCounterW(query_, L"\\Processor Information(_Total)\\% Processor Performance", 0, &speed_) != ERROR_SUCCESS)
            speed_ = nullptr;
    }
    ~WindowsPerfSource() override { if (query_) PdhCloseQuery(query_); }

    void Read(PerfSample& s) override {
        ReadCpu(s);
        s.cpuTemp = HwinfoTemperature();
        if (std::isnan(s.cpuTemp)) s.cpuTemp = CoreTempTemperature();

        MEMORYSTATUSEX mem = {sizeof(mem)};
        if (GlobalMemoryStatusEx(&mem)) {
            s.ramTotal = double(mem.ullTotalPhys);
            s.ramUsed = double(mem.ullTotalPhys - mem.ullAvailPhys);
        }
        if (!nvml_.Read(s)) {
            if (!generic_) generic_ = std::make_unique<GenericGpu>();
            generic_->Read(s);
        }
        ReadNetwork(s);
        wchar_t windir[MAX_PATH] = {};
        if (GetWindowsDirectoryW(windir, MAX_PATH) >= 3) {
            windir[3] = 0;
            ULARGE_INTEGER total = {}, free = {};
            if (GetDiskFreeSpaceExW(windir, nullptr, &total, &free)) {
                s.diskTotal = double(total.QuadPart);
                s.diskUsed = double(total.QuadPart - free.QuadPart);
            }
        }
    }

private:
    static bool Value(PDH_HCOUNTER c, double& v) {
        PDH_FMT_COUNTERVALUE f = {};
        if (!c || PdhGetFormattedCounterValue(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, nullptr, &f) != ERROR_SUCCESS) return false;
        v = f.doubleValue;
        return true;
    }

    void ReadCpu(PerfSample& s) {
        FILETIME idle, kernel, user;
        if (GetSystemTimes(&idle, &kernel, &user)) {
            double i = FromFileTime(idle), t = FromFileTime(kernel) + FromFileTime(user);  // kernel includes idle
            if (prevTotal_ > 0 && t > prevTotal_) s.cpuLoad = 100 * (1 - (i - prevIdle_) / (t - prevTotal_));
            prevIdle_ = i;
            prevTotal_ = t;
        }
        if (!query_ || PdhCollectQueryData(query_) != ERROR_SUCCESS) return;
        double v;
        if (Value(utility_, v)) s.cpuLoad = std::min(v, 100.0);
        if (Value(speed_, v) && baseMhz_) s.cpuMhz = baseMhz_ * v / 100;
    }

    void ReadNetwork(PerfSample& s) {
        MIB_IF_TABLE2* t = nullptr;
        if (GetIfTable2(&t) != NO_ERROR) return;
        double in = 0, out = 0;
        for (ULONG i = 0; i < t->NumEntries; i++) {
            const MIB_IF_ROW2& r = t->Table[i];
            if (!r.InterfaceAndOperStatusFlags.HardwareInterface || r.InterfaceAndOperStatusFlags.FilterInterface ||
                r.OperStatus != IfOperStatusUp) continue;
            in += double(r.InOctets);
            out += double(r.OutOctets);
        }
        FreeMibTable(t);
        ULONGLONG now = GetTickCount64();
        if (prevNetTime_ && now > prevNetTime_) {
            double sec = double(now - prevNetTime_) / 1000;
            s.netDown = std::max(0.0, in - prevIn_) / sec;   // counters restart when an adapter is reconnected
            s.netUp = std::max(0.0, out - prevOut_) / sec;
        }
        prevNetTime_ = now;
        prevIn_ = in;
        prevOut_ = out;
    }

    Nvml nvml_;
    std::unique_ptr<GenericGpu> generic_;
    PDH_HQUERY query_ = nullptr;
    PDH_HCOUNTER utility_ = nullptr, speed_ = nullptr;
    DWORD baseMhz_ = 0;
    double prevIdle_ = 0, prevTotal_ = 0;
    ULONGLONG prevNetTime_ = 0;
    double prevIn_ = 0, prevOut_ = 0;
};

}  // namespace

std::unique_ptr<PerfSource> CreatePerfSource() { return std::make_unique<WindowsPerfSource>(); }

#ifdef HIBOU_TEST_PERF  // test builds only: the path used on computers without an NVIDIA card
void TestGenericGpu(PerfSample& s) {
    static GenericGpu g;
    g.Read(s);
}
#endif

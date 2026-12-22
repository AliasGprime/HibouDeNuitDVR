// NVIDIA cards: statistics from NVML, the library installed with the driver (nvml.dll /
// libnvidia-ml.so.1). Loaded at run time, so nothing is needed on other computers.
#pragma once
#include "perf.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#define __cdecl
#endif

class Nvml {
public:
    Nvml() {
#ifdef _WIN32
        lib_ = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
#else
        lib_ = dlopen("libnvidia-ml.so.1", RTLD_LAZY);
#endif
        if (!lib_) return;
        Load(init_, "nvmlInit_v2");
        Load(shutdown_, "nvmlShutdown");
        Load(handle_, "nvmlDeviceGetHandleByIndex_v2");
        Load(utilization_, "nvmlDeviceGetUtilizationRates");
        Load(memory_, "nvmlDeviceGetMemoryInfo");
        Load(temperature_, "nvmlDeviceGetTemperature");
        Load(power_, "nvmlDeviceGetPowerUsage");
        if (!init_ || !shutdown_ || !handle_ || init_() != 0) return;
        initialized_ = true;
        if (handle_(0, &device_) != 0) device_ = nullptr;
    }
    ~Nvml() {
        if (initialized_) shutdown_();
#ifdef _WIN32
        if (lib_) FreeLibrary(lib_);
#else
        if (lib_) dlclose(lib_);
#endif
    }
    Nvml(const Nvml&) = delete;
    Nvml& operator=(const Nvml&) = delete;

    // Fills the GPU fields; false when there is no NVIDIA card.
    bool Read(PerfSample& s) {
        if (!device_) return false;
        struct { unsigned gpu, memory; } u = {};
        struct { unsigned long long total, free, used; } m = {};
        unsigned v = 0;
        if (utilization_ && utilization_(device_, &u) == 0) s.gpuLoad = u.gpu;
        if (memory_ && memory_(device_, &m) == 0) { s.vramUsed = double(m.used); s.vramTotal = double(m.total); }
        if (temperature_ && temperature_(device_, 0, &v) == 0) s.gpuTemp = v;
        if (power_ && power_(device_, &v) == 0) s.gpuWatts = v / 1000.0;
        return true;
    }

private:
    template <typename Fn>
    void Load(Fn& fn, const char* name) {
#ifdef _WIN32
        fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(lib_, name)));
#else
        fn = reinterpret_cast<Fn>(dlsym(lib_, name));
#endif
    }
#ifdef _WIN32
    HMODULE lib_ = nullptr;
#else
    void* lib_ = nullptr;
#endif
    int(__cdecl* init_)() = nullptr;
    int(__cdecl* shutdown_)() = nullptr;
    int(__cdecl* handle_)(unsigned, void**) = nullptr;
    int(__cdecl* utilization_)(void*, void*) = nullptr;
    int(__cdecl* memory_)(void*, void*) = nullptr;
    int(__cdecl* temperature_)(void*, int, unsigned*) = nullptr;
    int(__cdecl* power_)(void*, unsigned*) = nullptr;
    void* device_ = nullptr;
    bool initialized_ = false;
};
#ifndef _WIN32
#undef __cdecl
#endif

#pragma once
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>

#define APP_NAME "HibouDeNuitDVR"
#ifndef APP_VERSION
#define APP_VERSION "0.0.0"
#endif

// Debug log on stderr when the HIBOU_DEBUG environment variable is set.
inline bool DebugEnabled() {
    static const bool enabled = std::getenv("HIBOU_DEBUG") != nullptr;
    return enabled;
}

inline void DebugLog(const char* fmt, ...) {
    if (!DebugEnabled()) return;
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now().time_since_epoch()).count();
    std::fprintf(stderr, "[%lld] %s\n", (long long)ms, line);  // one call: stdio locks the stream per call
}

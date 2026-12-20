#pragma once
#include <windows.h>
#include <string>

inline std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

inline std::wstring FromUtf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

inline std::wstring ExePath() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
    return std::wstring(buf, n);
}

inline std::wstring ExeDir() {
    std::wstring p = ExePath();
    size_t i = p.find_last_of(L"\\/");
    return i == std::wstring::npos ? L"." : p.substr(0, i);
}

#include <cstdio>
#include <cstdarg>

// Debug log (HibouDeNuitDVR.log next to the exe) when the HIBOU_DEBUG environment variable is set.
inline void DebugLog(const char* fmt, ...) {
    static int enabled = -1;
    if (enabled < 0) enabled = GetEnvironmentVariableW(L"HIBOU_DEBUG", nullptr, 0) > 0;
    if (!enabled) return;
    static FILE* f = nullptr;
    if (!f) {
        wchar_t buf[MAX_PATH * 2];
        DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
        std::wstring p(buf, n);
        p = p.substr(0, p.find_last_of(L"\\/")) + L"\\HibouDeNuitDVR.log";
        if (_wfopen_s(&f, p.c_str(), L"a") != 0 || !f) return;
    }
    va_list ap; va_start(ap, fmt);
    fprintf(f, "[%lu] ", GetTickCount());
    vfprintf(f, fmt, ap);
    fputc('\n', f); fflush(f);
    va_end(ap);
}

#define APP_NAME L"HibouDeNuitDVR"
#define WM_APP_REDRAW   (WM_APP + 1)
#define WM_APP_STATE    (WM_APP + 2)
#define WM_APP_UPDATE   (WM_APP + 3)

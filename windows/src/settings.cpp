#include "settings.h"
#include "util.h"

#include <shlobj.h>
#include <wincrypt.h>
#include <algorithm>
#include <sstream>
#include <vector>

namespace {

const wchar_t* kSection = L"DVR";
const wchar_t* kApp = L"Application";
const wchar_t* kLayouts = L"Layouts";
const wchar_t* kPerf = L"Performances";
const wchar_t* kIpCam = L"CameraIP";      // first camera; the others have their number behind (CameraIP2…)
std::wstring IpSection(int slot) { return slot ? kIpCam + std::to_wstring(slot + 1) : kIpCam; }
const wchar_t* kRelay = L"MonDVR";
const wchar_t* kStreams = L"Streams";
const wchar_t* kNames = L"NomsDVR";       // C1=…: names of the cameras of the Swann DVR

bool CanWriteIn(const std::wstring& dir) {
    std::wstring probe = dir + L"\\.hibou_write_test";
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

// The profile API does not understand a UTF-8 BOM (added by some editors): the first section would be lost.
void StripUtf8Bom(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER size = {};
    GetFileSizeEx(f, &size);
    std::string data;
    if (size.QuadPart >= 3 && size.QuadPart < 1 << 20) {
        data.resize(size_t(size.QuadPart));
        DWORD read = 0;
        if (!ReadFile(f, data.data(), DWORD(data.size()), &read, nullptr) || read != data.size()) data.clear();
    }
    CloseHandle(f);
    if (data.size() < 3 || data.compare(0, 3, "\xEF\xBB\xBF") != 0) return;
    f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(f, data.data() + 3, DWORD(data.size() - 3), &written, nullptr);
    CloseHandle(f);
}

std::wstring ReadStr(const std::wstring& path, const wchar_t* sec, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[2048];
    GetPrivateProfileStringW(sec, key, def, buf, DWORD(std::size(buf)), path.c_str());
    return buf;
}

int ReadInt(const std::wstring& path, const wchar_t* sec, const wchar_t* key, int def) {
    return int(GetPrivateProfileIntW(sec, key, def, path.c_str()));
}

void WriteStr(const std::wstring& path, const wchar_t* sec, const wchar_t* key, const std::wstring& v) {
    WritePrivateProfileStringW(sec, key, v.c_str(), path.c_str());
}

std::wstring Protect(const std::wstring& plain) {
    if (plain.empty()) return L"";
    DATA_BLOB in{DWORD(plain.size() * sizeof(wchar_t)), (BYTE*)plain.data()}, out{};
    if (!CryptProtectData(&in, APP_NAME, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return L"";
    static const wchar_t* hex = L"0123456789abcdef";
    std::wstring s;
    for (DWORD i = 0; i < out.cbData; i++) { s += hex[out.pbData[i] >> 4]; s += hex[out.pbData[i] & 15]; }
    LocalFree(out.pbData);
    return s;
}

std::wstring Unprotect(const std::wstring& hexStr) {
    if (hexStr.size() < 2 || hexStr.size() % 2) return L"";
    std::vector<BYTE> bytes(hexStr.size() / 2);
    for (size_t i = 0; i < bytes.size(); i++) bytes[i] = BYTE(std::stoi(hexStr.substr(i * 2, 2), nullptr, 16));
    DATA_BLOB in{DWORD(bytes.size()), bytes.data()}, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return L"";
    std::wstring s((wchar_t*)out.pbData, out.cbData / sizeof(wchar_t));
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return s;
}

}  // namespace

std::wstring SettingsPath() {
    static std::wstring cached;
    if (!cached.empty()) return cached;
    std::wstring dir = ExeDir();
    if (!CanWriteIn(dir)) {
        PWSTR appData = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData))) {
            dir = std::wstring(appData) + L"\\" APP_NAME;
            CoTaskMemFree(appData);
            CreateDirectoryW(dir.c_str(), nullptr);
        }
    }
    cached = dir + L"\\" APP_NAME L".ini";
    return cached;
}

AppSettings LoadSettings() {
    std::wstring p = SettingsPath();
    StripUtf8Bom(p);
    AppSettings s;
    const bool dvr = ReadInt(p, kSection, L"Configured", 0) != 0;
    s.dvr.host = ReadStr(p, kSection, L"Host", s.dvr.host.c_str());
    s.dvr.port = ReadInt(p, kSection, L"Port", 9000);
    s.dvr.user = ReadStr(p, kSection, L"User", L"admin");
    s.dvr.password = Unprotect(ReadStr(p, kSection, L"Password", L""));
    s.dvr.channels = dvr ? std::clamp(ReadInt(p, kSection, L"Channels", 8), 0, 16) : 0;
    s.dvrFromRelay = ReadInt(p, kSection, L"FromRelay", 0) != 0;
    std::wstringstream ss(ReadStr(p, kSection, L"Disabled", L""));
    std::wstring item;
    while (std::getline(ss, item, L',')) {
        try { s.dvr.disabled.insert(std::stoi(item)); } catch (...) {}
    }
    std::wstringstream gone(ReadStr(p, kSection, L"Removed", L""));
    while (std::getline(gone, item, L',')) {
        try { const int ch = std::stoi(item); if (s.dvr.disabled.count(ch)) s.dvrRemoved.insert(ch); } catch (...) {}
    }
    s.checkUpdates = ReadInt(p, kApp, L"CheckUpdates", 1) != 0;
    s.skippedVersion = ReadStr(p, kApp, L"SkippedVersion", L"");
    s.window.left = ReadInt(p, kApp, L"WindowLeft", 0);
    s.window.top = ReadInt(p, kApp, L"WindowTop", 0);
    s.window.right = ReadInt(p, kApp, L"WindowRight", 0);
    s.window.bottom = ReadInt(p, kApp, L"WindowBottom", 0);
    s.maximized = ReadInt(p, kApp, L"Maximized", 0) != 0;
    s.hideText = ReadInt(p, kApp, L"HideText", 0) != 0;
    auto readAscii = [&](const wchar_t* key) {
        std::string ascii;
        for (wchar_t c : ReadStr(p, kApp, key, L"")) ascii += c < 128 ? char(c) : ' ';
        return ascii;
    };
    s.formats = ParsePictureFormats(readAscii(L"PictureFormats"));
    s.turns = ParsePictureFormats(readAscii(L"PictureTurns"), kPictureTurns);
    s.lights = ParsePictureFormats(readAscii(L"PictureLight"), 102);
    s.zooms = ParseViewZooms(readAscii(L"PictureZooms"));
    s.focusDoubleClick = ReadInt(p, kApp, L"FocusDoubleClick", 0) != 0;
    s.perf.enabled = ReadInt(p, kPerf, L"Enabled", 0) != 0;
    s.perf.items = unsigned(ReadInt(p, kPerf, L"Items", int(kPerfDefaultItems)));
    std::wstring order = ReadStr(p, kPerf, L"Order", L"");
    std::string digits;
    for (wchar_t c : order) digits += c < 128 ? char(c) : ' ';
    s.perf.order = ParsePerfOrder(digits);
    s.perf.background = unsigned(ReadInt(p, kPerf, L"Background", 0)) & 0xFFFFFF;
    s.perf.bars = ReadInt(p, kPerf, L"Bars", 1) != 0;
    for (int slot = 0; slot < kMaxIpCameras; slot++) {
        const std::wstring section = IpSection(slot);
        const wchar_t* sec = section.c_str();
        IpCamConfig c;
        c.channel = kIpCamera + slot;
        c.host = ToUtf8(ReadStr(p, sec, L"Host", L""));
        if (c.host.empty()) continue;
        c.name = ToUtf8(ReadStr(p, sec, L"Name", L""));
        c.enabled = ReadInt(p, sec, L"Enabled", 0) != 0;
        c.port = ReadInt(p, sec, L"Port", 554);
        if (c.port <= 0 || c.port > 65535) c.port = 554;
        c.user = ToUtf8(ReadStr(p, sec, L"User", L"admin"));
        c.password = ToUtf8(Unprotect(ReadStr(p, sec, L"Password", L"")));
        c.fromRelay = ReadInt(p, sec, L"FromRelay", 0) != 0;
        c.lowRes = ReadInt(p, sec, L"LowRes", 0) != 0;
        c.path = ToUtf8(ReadStr(p, sec, L"Path", L""));
        c.lens = std::clamp(int(ReadInt(p, sec, L"Lens", 0)), 0, 2);
        s.ipCams.push_back(c);
    }
    s.relay.enabled = ReadInt(p, kRelay, L"Enabled", 0) != 0;
    s.relay.host = ToUtf8(ReadStr(p, kRelay, L"Host", L""));
    s.relay.port = ReadInt(p, kRelay, L"Port", 8554);
    if (s.relay.port <= 0 || s.relay.port > 65535) s.relay.port = 8554;
    s.relay.user = ToUtf8(ReadStr(p, kRelay, L"User", L""));
    s.relay.password = ToUtf8(Unprotect(ReadStr(p, kRelay, L"Password", L"")));
    std::stringstream removed(ToUtf8(ReadStr(p, kRelay, L"Removed", L"")));
    for (std::string host; std::getline(removed, host, ',');) if (!host.empty()) s.relayRemoved.insert(host);
    for (int ch = 0; ch < s.dvr.channels; ch++)
        if (const std::wstring name = ReadStr(p, kNames, (L"C" + std::to_wstring(ch + 1)).c_str(), L""); !name.empty()) s.dvrNames[ch] = ToUtf8(name);
    s.ptzSpeed = std::clamp(int(ReadInt(p, kIpCam, L"Speed", 2)), 0, 2);
    // Streams: "slot|video id|title".
    const int streams = std::min(ReadInt(p, kStreams, L"Count", 0), kMaxStreams);
    for (int i = 0; i < streams; i++) {
        const std::wstring line = ReadStr(p, kStreams, (L"S" + std::to_wstring(i)).c_str(), L"");
        const size_t a = line.find(L'|'), b = a == std::wstring::npos ? a : line.find(L'|', a + 1);
        if (b == std::wstring::npos) continue;
        StreamConfig c{kStreamBase + _wtoi(line.c_str()), line.substr(a + 1, b - a - 1), line.substr(b + 1)};
        const bool known = std::any_of(s.streams.begin(), s.streams.end(), [&](const StreamConfig& o) { return o.channel == c.channel; });
        c.name = ReadStr(p, kStreams, (L"N" + std::to_wstring(i)).c_str(), L"");
        c.hidden = ReadInt(p, kStreams, (L"H" + std::to_wstring(i)).c_str(), 0) != 0;
        if (IsStream(c.channel) && IsStreamId(c.video) && !known) s.streams.push_back(c);
    }
    // Camera layouts.
    std::vector<int> enabled = PlacedChannels(s);
    int count = ReadInt(p, kLayouts, L"Count", 0);
    for (int i = 0; i < count && i < 64; i++) {
        CameraLayout l;
        if (CameraLayout::Parse(ReadStr(p, kLayouts, (L"L" + std::to_wstring(i)).c_str(), L""), l)) {
            l.Prune(enabled);
            if (!s.perf.enabled) l.Remove(kPerfWidget);
            s.layouts.layouts.push_back(l);
        }
    }
    if (s.layouts.layouts.empty()) {
        s.layouts = LayoutSet::Defaults(enabled);
    } else {
        int n = int(s.layouts.layouts.size());
        auto idx = [&](const wchar_t* key, int def) { int v = ReadInt(p, kLayouts, key, def); return v < n ? v : def; };
        s.layouts.current = std::max(0, idx(L"Current", 0));
        s.layouts.lastLandscape = idx(L"LastLandscape", -1);
        s.layouts.lastPortrait = idx(L"LastPortrait", -1);
    }
    s.lostPassword = (s.dvr.channels > 0 && s.dvr.password.empty() && !ReadStr(p, kSection, L"Password", L"").empty()) ||
                     (s.relay.Used() && s.relay.password.empty() && !ReadStr(p, kRelay, L"Password", L"").empty());
    return s;
}

void SaveSettings(const AppSettings& s) {
    std::wstring p = SettingsPath();
    WriteStr(p, kSection, L"Configured", s.dvr.channels > 0 ? L"1" : L"0");
    WriteStr(p, kSection, L"Host", s.dvr.host);
    WriteStr(p, kSection, L"Port", std::to_wstring(s.dvr.port));
    WriteStr(p, kSection, L"User", s.dvr.user);
    WriteStr(p, kSection, L"Password", Protect(s.dvr.password));
    WriteStr(p, kSection, L"Channels", std::to_wstring(s.dvr.channels));
    WriteStr(p, kSection, L"FromRelay", s.dvrFromRelay ? L"1" : L"0");
    std::wstring dis;
    for (int ch : s.dvr.disabled) {
        if (ch >= s.dvr.channels) continue;
        if (!dis.empty()) dis += L",";
        dis += std::to_wstring(ch);
    }
    WriteStr(p, kSection, L"Disabled", dis);
    std::wstring gone;
    for (int ch : s.dvrRemoved) gone += (gone.empty() ? L"" : L",") + std::to_wstring(ch);
    WriteStr(p, kSection, L"Removed", gone);
    WriteStr(p, kApp, L"CheckUpdates", s.checkUpdates ? L"1" : L"0");
    WriteStr(p, kApp, L"SkippedVersion", s.skippedVersion);
    WriteStr(p, kApp, L"WindowLeft", std::to_wstring(s.window.left));
    WriteStr(p, kApp, L"WindowTop", std::to_wstring(s.window.top));
    WriteStr(p, kApp, L"WindowRight", std::to_wstring(s.window.right));
    WriteStr(p, kApp, L"WindowBottom", std::to_wstring(s.window.bottom));
    WriteStr(p, kApp, L"Maximized", s.maximized ? L"1" : L"0");
    WriteStr(p, kApp, L"HideText", s.hideText ? L"1" : L"0");
    const std::string formats = PictureFormatsText(s.formats), turns = PictureFormatsText(s.turns), lights = PictureFormatsText(s.lights), zooms = ViewZoomsText(s.zooms);
    WriteStr(p, kApp, L"PictureFormats", std::wstring(formats.begin(), formats.end()));
    WriteStr(p, kApp, L"PictureTurns", std::wstring(turns.begin(), turns.end()));
    WriteStr(p, kApp, L"PictureLight", std::wstring(lights.begin(), lights.end()));
    WriteStr(p, kApp, L"PictureZooms", std::wstring(zooms.begin(), zooms.end()));
    WriteStr(p, kApp, L"FocusDoubleClick", s.focusDoubleClick ? L"1" : L"0");
    WriteStr(p, kPerf, L"Enabled", s.perf.enabled ? L"1" : L"0");
    WriteStr(p, kPerf, L"Items", std::to_wstring(s.perf.items));
    std::string order = PerfOrderText(s.perf.order);
    WriteStr(p, kPerf, L"Order", std::wstring(order.begin(), order.end()));
    WriteStr(p, kPerf, L"Background", std::to_wstring(s.perf.background));
    WriteStr(p, kPerf, L"Bars", s.perf.bars ? L"1" : L"0");
    for (int slot = 0; slot < kMaxIpCameras; slot++) {
        const std::wstring section = IpSection(slot);
        const wchar_t* sec = section.c_str();
        const IpCamConfig* c = FindIpCam(s, kIpCamera + slot);
        if (!c) { WritePrivateProfileStringW(sec, nullptr, nullptr, p.c_str()); continue; }
        WriteStr(p, sec, L"Name", FromUtf8(c->name));
        WriteStr(p, sec, L"Enabled", c->enabled ? L"1" : L"0");
        WriteStr(p, sec, L"Host", FromUtf8(c->host));
        WriteStr(p, sec, L"Port", std::to_wstring(c->port));
        WriteStr(p, sec, L"User", FromUtf8(c->user));
        WriteStr(p, sec, L"Password", Protect(FromUtf8(c->password)));
        WriteStr(p, sec, L"FromRelay", c->fromRelay ? L"1" : L"0");
        WriteStr(p, sec, L"LowRes", c->lowRes ? L"1" : L"0");
        WriteStr(p, sec, L"Path", FromUtf8(c->path));
        WriteStr(p, sec, L"Lens", std::to_wstring(c->lens));
    }
    WriteStr(p, kRelay, L"Enabled", s.relay.enabled ? L"1" : L"0");
    WriteStr(p, kRelay, L"Host", FromUtf8(s.relay.host));
    WriteStr(p, kRelay, L"Port", std::to_wstring(s.relay.port));
    WriteStr(p, kRelay, L"User", FromUtf8(s.relay.user));
    WriteStr(p, kRelay, L"Password", Protect(FromUtf8(s.relay.password)));
    std::string removed;
    for (const auto& host : s.relayRemoved) removed += (removed.empty() ? "" : ",") + host;
    WriteStr(p, kRelay, L"Removed", FromUtf8(removed));
    WritePrivateProfileStringW(kNames, nullptr, nullptr, p.c_str());
    for (const auto& n : s.dvrNames) WriteStr(p, kNames, (L"C" + std::to_wstring(n.first + 1)).c_str(), FromUtf8(n.second));
    WriteStr(p, kIpCam, L"Speed", std::to_wstring(s.ptzSpeed));
    WritePrivateProfileStringW(kStreams, nullptr, nullptr, p.c_str());
    if (!s.streams.empty()) WriteStr(p, kStreams, L"Count", std::to_wstring(s.streams.size()));
    for (size_t i = 0; i < s.streams.size(); i++) {
        WriteStr(p, kStreams, (L"S" + std::to_wstring(i)).c_str(),
                 std::to_wstring(s.streams[i].channel - kStreamBase) + L"|" + s.streams[i].video + L"|" + s.streams[i].title);
        if (!s.streams[i].name.empty()) WriteStr(p, kStreams, (L"N" + std::to_wstring(i)).c_str(), s.streams[i].name);
        if (s.streams[i].hidden) WriteStr(p, kStreams, (L"H" + std::to_wstring(i)).c_str(), L"1");
    }
    WritePrivateProfileStringW(kLayouts, nullptr, nullptr, p.c_str());  // rewrite the whole section
    const auto& ls = s.layouts.layouts;
    WriteStr(p, kLayouts, L"Count", std::to_wstring(ls.size()));
    WriteStr(p, kLayouts, L"Current", std::to_wstring(s.layouts.current));
    WriteStr(p, kLayouts, L"LastLandscape", std::to_wstring(s.layouts.lastLandscape));
    WriteStr(p, kLayouts, L"LastPortrait", std::to_wstring(s.layouts.lastPortrait));
    for (size_t i = 0; i < ls.size(); i++) WriteStr(p, kLayouts, (L"L" + std::to_wstring(i)).c_str(), ls[i].Serialize());
}

void UpdateLayouts(const AppSettings& before, AppSettings& edited) {
    edited.layouts.UpdateChannels(PlacedChannels(before), PlacedChannels(edited));
    if (edited.perf.enabled != before.perf.enabled) edited.layouts.EnablePerfWidget(edited.perf.enabled);
}

std::vector<int> PlacedChannels(const AppSettings& s) {
    std::vector<int> v = EnabledChannels(s);
    for (const auto& c : s.streams) if (!c.hidden) v.push_back(c.channel);
    return v;
}

bool IsEmpty(const AppSettings& s) { return s.dvr.channels == 0 && s.ipCams.empty() && s.streams.empty(); }

IpCamConfig* FindIpCam(AppSettings& s, int channel) {
    for (auto& c : s.ipCams) if (c.channel == channel) return &c;
    return nullptr;
}

const IpCamConfig* FindIpCam(const AppSettings& s, int channel) { return FindIpCam(const_cast<AppSettings&>(s), channel); }

std::vector<int> EnabledChannels(const AppSettings& s) {
    std::vector<int> v;
    for (int ch = 0; ch < s.dvr.channels; ch++) if (!s.dvr.disabled.count(ch)) v.push_back(ch);
    for (const auto& c : s.ipCams) if (c.Shown()) v.push_back(c.channel);
    return v;
}

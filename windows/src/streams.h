// Videos from the Internet shown as tiles next to the cameras (YouTube for now).
#pragma once
#include <string>
#include <vector>

// Channel numbers of the streams in the layouts: kStreamBase + slot.
constexpr int kStreamBase = 200;
constexpr int kMaxStreams = 32;

inline bool IsStream(int channel) { return channel >= kStreamBase && channel < kStreamBase + kMaxStreams; }

struct StreamConfig {
    int channel = 0;
    std::wstring video;   // YouTube video id (11 characters)
    std::wstring title;   // as given by YouTube, empty until known
};

inline bool IsYouTubeId(const std::wstring& s) {
    if (s.size() != 11) return false;
    for (wchar_t c : s)
        if (!(c >= L'0' && c <= L'9') && !(c >= L'a' && c <= L'z') && !(c >= L'A' && c <= L'Z') && c != L'-' && c != L'_') return false;
    return true;
}

// Video id of a YouTube link (watch?v=, youtu.be/, /live/, /shorts/, /embed/) or a bare id; empty when there is none.
inline std::wstring YouTubeId(std::wstring s) {
    const wchar_t* blank = L" \t\r\n\"<>";
    const size_t first = s.find_first_not_of(blank);
    if (first == std::wstring::npos) return L"";
    s = s.substr(first, s.find_last_not_of(blank) - first + 1);
    if (IsYouTubeId(s)) return s;
    if (const size_t scheme = s.find(L"://"); scheme != std::wstring::npos) s = s.substr(scheme + 3);
    const size_t slash = s.find_first_of(L"/?#");
    if (slash == std::wstring::npos) return L"";
    std::wstring host = s.substr(0, slash), rest = s.substr(slash);
    for (wchar_t& c : host) if (c >= L'A' && c <= L'Z') c += 32;
    for (const wchar_t* prefix : {L"www.", L"m.", L"music."})
        if (host.rfind(prefix, 0) == 0) { host = host.substr(std::wstring(prefix).size()); break; }
    auto idAt = [&](size_t pos) {
        const std::wstring id = rest.substr(pos, 11);
        const wchar_t after = pos + 11 < rest.size() ? rest[pos + 11] : L'/';
        return IsYouTubeId(id) && (after == L'/' || after == L'?' || after == L'&' || after == L'#') ? id : std::wstring();
    };
    if (host == L"youtu.be") return idAt(1);
    if (host != L"youtube.com" && host != L"youtube-nocookie.com") return L"";
    for (const wchar_t* path : {L"/live/", L"/shorts/", L"/embed/", L"/v/"})
        if (rest.rfind(path, 0) == 0) return idAt(std::wstring(path).size());
    if (rest.rfind(L"/watch", 0) != 0) return L"";
    for (const wchar_t* key : {L"?v=", L"&v="})
        if (const size_t v = rest.find(key); v != std::wstring::npos) return idAt(v + 3);
    return L"";
}

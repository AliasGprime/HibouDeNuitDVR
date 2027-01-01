// Videos from the Internet shown as tiles next to the cameras (YouTube, Angelcam).
#pragma once
#include <string>
#include <vector>

// Channel numbers of the streams in the layouts: kStreamBase + slot.
constexpr int kStreamBase = 200;
constexpr int kMaxStreams = 32;

inline bool IsStream(int channel) { return channel >= kStreamBase && channel < kStreamBase + kMaxStreams; }

struct StreamConfig {
    int channel = 0;
    std::wstring video;   // YouTube video id (11 characters), or "angelcam:<camera id>"
    std::wstring title;   // as given by the site, empty until known
    std::wstring name;    // given by the user instead of the title
    bool hidden = false;  // in the list of the cameras, but in no layout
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

// Runs in every page of a player, the site's own included. A web engine keeps the screens on while at least three
// quarters of a playing video are visible: an empty margin, out of the page, makes the video count as less than that.
// The picture does not change, and the screens can go to sleep.
#define STREAM_FRAME_SCRIPT \
    "(() => { const s = new CSSStyleSheet();" \
    " s.replaceSync('video { box-sizing: content-box !important; padding-bottom: 500vh !important; }');" \
    " document.adoptedStyleSheets = [...document.adoptedStyleSheets, s]; })();"

inline bool IsAngelcam(const std::wstring& video) { return video.rfind(L"angelcam:", 0) == 0; }

// "angelcam:<id>" for the link of an Angelcam camera (v.angelcam.com/iframe?v=…), also inside the code given to put
// it on a site; empty when there is none.
inline std::wstring AngelcamId(const std::wstring& s) {
    const std::wstring host = L"v.angelcam.com/";
    size_t at = s.find(host);
    if (at == std::wstring::npos || (at > 0 && s[at - 1] != L'/' && s[at - 1] != L' ')) return L"";
    const size_t end = s.find_first_of(L"\"'<> #", at);
    const std::wstring link = s.substr(at, end == std::wstring::npos ? end : end - at);
    for (const wchar_t* key : {L"?v=", L"&v=", L"&amp;v="}) {
        const size_t v = link.find(key);
        if (v == std::wstring::npos) continue;
        std::wstring id = link.substr(v + std::wstring(key).size());
        id = id.substr(0, id.find(L'&'));
        for (wchar_t c : id)
            if (!(c >= L'0' && c <= L'9') && !(c >= L'a' && c <= L'z') && !(c >= L'A' && c <= L'Z')) return L"";
        return id.size() >= 4 && id.size() <= 32 ? L"angelcam:" + id : L"";
    }
    return L"";
}

// A link that gives this video again.
inline std::wstring StreamLink(const std::wstring& video) {
    return IsAngelcam(video) ? L"https://v.angelcam.com/iframe?v=" + video.substr(9) : video.empty() ? L"" : L"https://www.youtube.com/watch?v=" + video;
}

// What StreamConfig::video holds for a link; empty when the site is not known.
inline std::wstring StreamId(const std::wstring& link) {
    const std::wstring id = AngelcamId(link);
    return id.empty() ? YouTubeId(link) : id;
}
inline bool IsStreamId(const std::wstring& video) {
    return IsYouTubeId(video) || (IsAngelcam(video) && AngelcamId(L"v.angelcam.com/iframe?v=" + video.substr(9)) == video);
}

// Display format chosen for each camera. Only the drawing changes: the DVR and the cameras are left alone.
// Shared by the Windows and Linux versions; same numbers as PictureFormat.kt on Android.
#pragma once
#include "layout.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <string>

// 0 = original; then 4:3, 16:9 and the whole cell, each stretched (odd) or filled with the edges cut off (even).
constexpr int kPictureFormats = 7;
using PictureFormats = std::array<int, kMaxChannels>;

inline const wchar_t* PictureFormatName(int format) {
    static const wchar_t* names[kPictureFormats] = {
        L"Format d'origine", L"4:3, étirer", L"4:3, remplir (coupe les bords)", L"16:9, étirer",
        L"16:9, remplir (coupe les bords)", L"Toute la case, étirer", L"Toute la case, remplir (coupe les bords)"};
    return names[format];
}

struct PictureSize {
    double boxW, boxH;       // visible area, centred in the cell
    double imageW, imageH;   // whole picture, centred on the same point: larger than the box when the edges are cut
};

// `native`: width/height of the picture as the camera sees it.
inline PictureSize FitPicture(int format, double native, double cellW, double cellH) {
    const double ratio = format == 0 ? native : format <= 2 ? 4.0 / 3 : format <= 4 ? 16.0 / 9 : cellW / cellH;
    PictureSize s;
    s.boxW = std::min(cellW, cellH * ratio);
    s.boxH = s.boxW / ratio;
    s.imageW = s.boxW;
    s.imageH = s.boxH;
    if (format != 0 && format % 2 == 0) {
        s.imageW = std::max(s.boxW, s.boxH * native);
        s.imageH = s.imageW / native;
    }
    return s;
}

// "0:3;16:5": cameras that are not in their original format.
inline std::string PictureFormatsText(const PictureFormats& f) {
    std::string t;
    for (int ch = 0; ch < kMaxChannels; ch++)
        if (f[ch]) t += (t.empty() ? "" : ";") + std::to_string(ch) + ":" + std::to_string(f[ch]);
    return t;
}

inline PictureFormats ParsePictureFormats(const std::string& t) {
    PictureFormats f = {};
    for (size_t at = 0; at < t.size();) {
        size_t end = std::min(t.find(';', at), t.size()), colon = t.find(':', at);
        if (colon < end) {
            int ch = std::atoi(t.c_str() + at), v = std::atoi(t.c_str() + colon + 1);
            if (ch >= 0 && ch < kMaxChannels && v > 0 && v < kPictureFormats) f[ch] = v;
        }
        at = end + 1;
    }
    return f;
}

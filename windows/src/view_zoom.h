// Digital zoom on a camera: only the drawing changes, the camera does not move. Changed while the camera is shown alone,
// and kept in the layout: the small picture shows the same part.
// Shared by the Windows and Linux versions; same rules as CameraTile.kt on Android.
#pragma once
#include <algorithm>
#include <cstdlib>
#include <map>
#include <string>

#include "picture_format.h"

struct ViewZoom {
    static constexpr double kMax = 10;
    double scale = 1;
    double x = 0, y = 0;     // centre of the picture from the centre of the cell, in fractions of the unzoomed box

    bool On() const { return scale > 1; }

    // Around a point given from the centre of the cell: what is under it stays there.
    void Zoom(double factor, double px, double py, const PictureSize& s, double cellW, double cellH) {
        Clamp(s, cellW, cellH);  // from what is seen: the size may have changed since
        double to = std::clamp(scale * factor, 1.0, kMax);
        if (to < 1.02) to = 1;
        const double k = to / scale;
        x = (px - (px - x * s.boxW) * k) / s.boxW;
        y = (py - (py - y * s.boxH) * k) / s.boxH;
        scale = to;
        if (!On()) x = y = 0;    // whole picture: centred again, also when its edges are cut
        Clamp(s, cellW, cellH);
    }
    void Move(double dx, double dy, const PictureSize& s, double cellW, double cellH) {
        Clamp(s, cellW, cellH);
        x += dx / s.boxW;
        y += dy / s.boxH;
        Clamp(s, cellW, cellH);
    }
    // The enlarged picture may use the black bands around the box, and never leaves an empty edge.
    void Clamp(const PictureSize& s, double cellW, double cellH) {
        const double mx = std::max(0.0, (s.imageW * scale - ViewW(s, cellW)) / 2) / s.boxW;
        const double my = std::max(0.0, (s.imageH * scale - ViewH(s, cellH)) / 2) / s.boxH;
        x = std::clamp(x, -mx, mx);
        y = std::clamp(y, -my, my);
    }
    double ViewW(const PictureSize& s, double cellW) const { return std::min(cellW, s.boxW * scale); }
    double ViewH(const PictureSize& s, double cellH) const { return std::min(cellH, s.boxH * scale); }

    // "×2,5"
    std::wstring Text() const {
        const int tenths = int(scale * 10 + 0.5);
        return L"×" + std::to_wstring(tenths / 10) + (tenths % 10 ? L"," + std::to_wstring(tenths % 10) : L"");
    }
};

// By channel, cameras and streams; those shown whole may be absent.
using ViewZooms = std::map<int, ViewZoom>;

inline ViewZoom ZoomOf(const ViewZooms& zooms, int channel) {
    const auto z = zooms.find(channel);
    return z == zooms.end() ? ViewZoom() : z->second;
}

// "16:2500,-1200,300": thousandths for the scale, ten thousandths for the place.
inline std::string ViewZoomsText(const ViewZooms& zooms) {
    std::string t;
    for (const auto& [ch, z] : zooms)
        if (z.On())
            t += (t.empty() ? "" : ";") + std::to_string(ch) + ":" + std::to_string(int(z.scale * 1000)) + "," +
                 std::to_string(int(z.x * 10000)) + "," + std::to_string(int(z.y * 10000));
    return t;
}

inline ViewZooms ParseViewZooms(const std::string& t) {
    ViewZooms zooms;
    for (size_t at = 0; at < t.size();) {
        const size_t end = std::min(t.find(';', at), t.size());
        int v[4] = {};
        size_t p = at;
        for (int i = 0; i < 4 && p < end; i++) {
            v[i] = std::atoi(t.c_str() + p);
            p = t.find_first_of(":,;", p);
            p = p == std::string::npos ? end : p + 1;
        }
        if (v[0] >= 0 && v[1] > 1000 && v[1] <= int(ViewZoom::kMax * 1000))
            zooms[v[0]] = {v[1] / 1000.0, std::clamp(v[2] / 10000.0, -ViewZoom::kMax, ViewZoom::kMax),
                           std::clamp(v[3] / 10000.0, -ViewZoom::kMax, ViewZoom::kMax)};
        at = end + 1;
    }
    return zooms;
}

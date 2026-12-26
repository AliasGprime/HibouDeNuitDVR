// Digital zoom on a camera shown alone: only the drawing changes, the camera does not move.
// Shared by the Windows and Linux versions; same rules as CameraTile.kt on Android.
#pragma once
#include <algorithm>
#include <string>

#include "picture_format.h"

struct ViewZoom {
    static constexpr double kMax = 10;
    double scale = 1;
    double x = 0, y = 0;     // centre of the picture from the centre of the cell, in fractions of the unzoomed box

    bool On() const { return scale > 1; }

    // Around a point given from the centre of the cell: what is under it stays there.
    void Zoom(double factor, double px, double py, const PictureSize& s, double cellW, double cellH) {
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

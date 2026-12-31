// Brightness of a picture, made by the app: the cameras' own setting does nothing on some of them. Shared by the Windows
// and Linux apps. 50 = as received; it lights the dark parts more than the bright ones, and adds no detail.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

class PictureLight {
public:
    // The luma plane to show instead of this one (the same one at 50). Decoder thread.
    const uint8_t* Apply(const uint8_t* y, int& pitch, int w, int h, bool full, int light) {
        if (light == 50) return y;
        if (light != light_ || full != full_) {
            light_ = light;
            full_ = full;
            const double lo = full ? 0 : 16, range = full ? 255 : 219, power = std::pow(2.0, (50 - light) / 40.0);
            for (int i = 0; i < 256; i++)
                table_[size_t(i)] = uint8_t(std::lround(lo + range * std::pow(std::clamp((i - lo) / range, 0.0, 1.0), power)));
        }
        out_.resize(size_t(w) * size_t(h));
        for (int j = 0; j < h; j++) {
            const uint8_t* from = y + ptrdiff_t(j) * pitch;
            uint8_t* to = out_.data() + size_t(j) * size_t(w);
            for (int i = 0; i < w; i++) to[i] = table_[from[i]];
        }
        pitch = w;
        return out_.data();
    }

private:
    int light_ = 50;
    bool full_ = false;
    std::array<uint8_t, 256> table_ = {};
    std::vector<uint8_t> out_;
};

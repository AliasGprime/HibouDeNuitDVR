// Plays the streams with YouTube's own player, in WebView2 (Microsoft Edge, part of Windows 11). The pictures are
// composed over the window (DirectComposition) and never take the mouse or the keyboard: the application handles
// clicks on them as on a camera.
#pragma once
#include <windows.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class StreamViews {
public:
    struct Place {
        int channel;
        std::wstring video;
        RECT rect;        // in the window, pixels
        bool active;      // false: paused, not shown (another camera is shown alone, window minimized)
        bool covered;     // keeps playing but hidden (a tile is being dragged)
        double scale = 1, x = 0, y = 0;   // digital zoom, moved by fractions of `rect`
        bool operator==(const Place& o) const {
            return channel == o.channel && video == o.video && EqualRect(&rect, &o.rect) && active == o.active && covered == o.covered &&
                   scale == o.scale && x == o.x && y == o.y;
        }
    };

    // `changed`: a status or title changed (called on the window's thread).
    StreamViews(HWND hwnd, std::function<void()> changed);
    ~StreamViews();

    // Makes, moves and closes the players. Not from WM_PAINT: WebView2 may run messages.
    void Show(const std::vector<Place>& places);
    // Closes one player: the next Show() starts it from scratch.
    void Refresh(int channel);
    // Text for the tile while there is no picture; empty = playing.
    std::wstring Status(int channel) const;
    std::wstring Title(int channel) const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;   // shared with callbacks that may come after the end
};

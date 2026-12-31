// Camera layouts: a grid of cols x rows cells; each camera occupies a rectangle of cells
// (a camera can be large). Several named layouts; each can be tied to an orientation so the
// app switches to it when the window/screen becomes horizontal or vertical.
// Same model and text format as the Android app (CameraLayout.kt).
#pragma once
#include <string>
#include <vector>

// Cell occupied by the "Performances" widget instead of a camera (Windows and Linux only).
constexpr int kPerfWidget = 100;
// Channel numbers of the IP cameras: kIpCamera + slot, after the 16 possible DVR channels. Same on Android.
constexpr int kIpCamera = 16;
constexpr int kMaxIpCameras = 16;
constexpr int kMaxChannels = kIpCamera + kMaxIpCameras;
inline bool IsIpCamera(int channel) { return channel >= kIpCamera && channel < kMaxChannels; }

enum class Orientation { None = 0, Landscape = 1, Portrait = 2 };

struct CameraCell {
    int channel;     // 0-based DVR channel, an IP camera, a stream or kPerfWidget
    int col, row;    // top-left cell
    int w, h;        // size in cells
};

struct CameraLayout {
    static constexpr int kMaxGrid = 8;

    std::wstring name;
    Orientation orientation = Orientation::None;
    int cols = 2, rows = 2;
    std::vector<CameraCell> cells;

    const CameraCell* Find(int channel) const;
    CameraCell* Find(int channel);
    // Index in `cells` of the camera covering grid cell (col,row), or -1.
    int IndexAt(int col, int row) const;
    // True if `c` is inside the grid and overlaps no other camera (except `ignoreChannel`).
    bool Fits(const CameraCell& c, int ignoreChannel = -1) const;
    // Puts camera `c.channel` at `c`, moving the cameras it covers to free 1x1 cells (reading order).
    // Returns false (and changes nothing) if there is not enough room.
    bool Place(const CameraCell& c);
    // Places a camera 1x1 in the first free cell, adding a row (or column) when the grid is full.
    void Add(int channel);
    void Remove(int channel);
    // Changes the grid size; cameras that no longer fit are shrunk, or removed when they start outside.
    void Resize(int cols, int rows);
    // Drops cameras that are not in `enabled` (and duplicates/invalid cells). Keeps the widget.
    void Prune(const std::vector<int>& enabled);

    // "orientation|cols|rows|ch:col,row,w,h;...|name" (name last: it may contain anything but a newline).
    std::wstring Serialize() const;
    static bool Parse(const std::wstring& s, CameraLayout& out);
    // Automatic grid (the previous fixed layout): 4 columns in landscape, 2 in portrait.
    static CameraLayout Auto(const std::wstring& name, Orientation o, const std::vector<int>& channels);
};

struct LayoutSet {
    std::vector<CameraLayout> layouts;
    int current = 0;
    // Layout last used for each orientation (index into layouts, -1 = none).
    int lastLandscape = -1, lastPortrait = -1;

    CameraLayout& Current() { return layouts[size_t(current)]; }
    const CameraLayout& Current() const { return layouts[size_t(current)]; }
    // Called when the window/screen orientation is known or changes: returns true if `current` changed.
    bool SelectForOrientation(bool landscape);
    // Manual choice from the menu.
    void Select(int index);
    void Erase(int index);
    // Default set: one horizontal and one vertical automatic layout.
    static LayoutSet Defaults(const std::vector<int>& channels);
    // After the camera settings changed: removes disabled cameras, adds newly enabled ones.
    void UpdateChannels(const std::vector<int>& before, const std::vector<int>& after);
    // Widget turned on: placed in the current layout unless one already has it. Off: removed from all.
    void EnablePerfWidget(bool on);
};

#include "layout.h"

#include <algorithm>
#include <cwchar>
#include <sstream>

const CameraCell* CameraLayout::Find(int channel) const {
    for (const auto& c : cells) if (c.channel == channel) return &c;
    return nullptr;
}

CameraCell* CameraLayout::Find(int channel) {
    for (auto& c : cells) if (c.channel == channel) return &c;
    return nullptr;
}

int CameraLayout::IndexAt(int col, int row) const {
    for (size_t i = 0; i < cells.size(); i++) {
        const auto& c = cells[i];
        if (col >= c.col && col < c.col + c.w && row >= c.row && row < c.row + c.h) return int(i);
    }
    return -1;
}

bool CameraLayout::Fits(const CameraCell& n, int ignoreChannel) const {
    if (n.w < 1 || n.h < 1 || n.col < 0 || n.row < 0 || n.col + n.w > cols || n.row + n.h > rows) return false;
    for (const auto& c : cells) {
        if (c.channel == ignoreChannel) continue;
        bool apart = n.col + n.w <= c.col || c.col + c.w <= n.col || n.row + n.h <= c.row || c.row + c.h <= n.row;
        if (!apart) return false;
    }
    return true;
}

bool CameraLayout::Place(const CameraCell& n) {
    if (n.w < 1 || n.h < 1 || n.col < 0 || n.row < 0 || n.col + n.w > cols || n.row + n.h > rows) return false;
    CameraLayout t = *this;
    t.Remove(n.channel);
    std::vector<CameraCell> displaced, kept;
    for (const auto& c : t.cells) {
        bool apart = n.col + n.w <= c.col || c.col + c.w <= n.col || n.row + n.h <= c.row || c.row + c.h <= n.row;
        (apart ? kept : displaced).push_back(c);
    }
    t.cells = kept;
    t.cells.push_back(n);
    for (const auto& d : displaced) {
        bool placed = false;
        for (int r = 0; r < rows && !placed; r++)
            for (int c = 0; c < cols && !placed; c++)
                if (t.IndexAt(c, r) < 0) {
                    t.cells.push_back({d.channel, c, r, 1, 1});
                    placed = true;
                }
        if (!placed) return false;
    }
    // Keep the order of `cells` stable-ish: the moved camera stays where it was in the list.
    *this = t;
    return true;
}

void CameraLayout::Add(int channel) {
    if (Find(channel)) return;
    for (int attempt = 0; attempt < 2 * kMaxGrid; attempt++) {
        for (int r = 0; r < rows; r++)
            for (int c = 0; c < cols; c++)
                if (IndexAt(c, r) < 0) {
                    cells.push_back({channel, c, r, 1, 1});
                    return;
                }
        // Grid full: grow along the shorter side first (keeps cells close to square).
        if ((cols <= rows || rows >= kMaxGrid) && cols < kMaxGrid) cols++;
        else if (rows < kMaxGrid) rows++;
        else return;
    }
}

void CameraLayout::Remove(int channel) {
    cells.erase(std::remove_if(cells.begin(), cells.end(), [&](const CameraCell& c) { return c.channel == channel; }),
                cells.end());
}

void CameraLayout::Resize(int newCols, int newRows) {
    cols = std::clamp(newCols, 1, kMaxGrid);
    rows = std::clamp(newRows, 1, kMaxGrid);
    std::vector<CameraCell> kept;
    for (auto c : cells) {
        if (c.col >= cols || c.row >= rows) continue;
        c.w = std::min(c.w, cols - c.col);
        c.h = std::min(c.h, rows - c.row);
        kept.push_back(c);
    }
    cells = kept;
}

void CameraLayout::Prune(const std::vector<int>& enabled) {
    std::vector<CameraCell> kept;
    cols = std::clamp(cols, 1, kMaxGrid);
    rows = std::clamp(rows, 1, kMaxGrid);
    for (auto c : cells) {
        if (c.channel != kPerfWidget && std::find(enabled.begin(), enabled.end(), c.channel) == enabled.end()) continue;
        bool dup = false;
        for (const auto& k : kept) if (k.channel == c.channel) dup = true;
        if (dup) continue;
        CameraLayout probe = *this;
        probe.cells = kept;
        if (!probe.Fits(c)) continue;  // invalid or overlapping cell from a damaged file
        kept.push_back(c);
    }
    cells = kept;
}

std::wstring CameraLayout::Serialize() const {
    std::wstringstream s;
    s << int(orientation) << L'|' << cols << L'|' << rows << L'|';
    for (size_t i = 0; i < cells.size(); i++) {
        const auto& c = cells[i];
        if (i) s << L';';
        s << c.channel << L':' << c.col << L',' << c.row << L',' << c.w << L',' << c.h;
    }
    s << L'|' << name;
    return s.str();
}

bool CameraLayout::Parse(const std::wstring& s, CameraLayout& out) {
    // Split the first four fields; the rest is the name.
    std::vector<std::wstring> f;
    size_t pos = 0;
    for (int i = 0; i < 4; i++) {
        size_t bar = s.find(L'|', pos);
        if (bar == std::wstring::npos) return false;
        f.push_back(s.substr(pos, bar - pos));
        pos = bar + 1;
    }
    CameraLayout l;
    l.name = s.substr(pos);
    try {
        int o = std::stoi(f[0]);
        l.orientation = o == 1 ? Orientation::Landscape : o == 2 ? Orientation::Portrait : Orientation::None;
        l.cols = std::clamp(std::stoi(f[1]), 1, kMaxGrid);
        l.rows = std::clamp(std::stoi(f[2]), 1, kMaxGrid);
        std::wstringstream cs(f[3]);
        std::wstring item;
        while (std::getline(cs, item, L';')) {
            CameraCell c{};
#ifndef _WIN32
#define swscanf_s swscanf  // also compiled by the Linux app
#endif
            if (swscanf_s(item.c_str(), L"%d:%d,%d,%d,%d", &c.channel, &c.col, &c.row, &c.w, &c.h) == 5)
                l.cells.push_back(c);
        }
    } catch (...) {
        return false;
    }
    if (l.name.empty()) l.name = L"Disposition";
    out = l;
    return true;
}

CameraLayout CameraLayout::Auto(const std::wstring& name, Orientation o, const std::vector<int>& channels) {
    CameraLayout l;
    l.name = name;
    l.orientation = o;
    int n = std::max(1, int(channels.size()));
    bool landscape = o != Orientation::Portrait;
    l.cols = n <= 1 ? 1 : landscape ? (n > 4 ? 4 : 2) : (n <= 8 ? 2 : 3);
    l.rows = std::min(kMaxGrid, (n + l.cols - 1) / l.cols);
    for (size_t i = 0; i < channels.size(); i++) {
        int c = int(i) % l.cols, r = int(i) / l.cols;
        if (r < l.rows) l.cells.push_back({channels[i], c, r, 1, 1});
    }
    return l;
}

bool LayoutSet::SelectForOrientation(bool landscape) {
    Orientation want = landscape ? Orientation::Landscape : Orientation::Portrait;
    if (layouts[size_t(current)].orientation == want) return false;
    int last = landscape ? lastLandscape : lastPortrait;
    int pick = -1;
    if (last >= 0 && last < int(layouts.size()) && layouts[size_t(last)].orientation == want) pick = last;
    for (size_t i = 0; pick < 0 && i < layouts.size(); i++)
        if (layouts[i].orientation == want) pick = int(i);
    if (pick < 0 || pick == current) return false;  // no layout for this orientation: keep the current one
    current = pick;
    return true;
}

void LayoutSet::Select(int index) {
    if (index < 0 || index >= int(layouts.size())) return;
    current = index;
    if (layouts[size_t(index)].orientation == Orientation::Landscape) lastLandscape = index;
    if (layouts[size_t(index)].orientation == Orientation::Portrait) lastPortrait = index;
}

void LayoutSet::Erase(int index) {
    if (layouts.size() <= 1 || index < 0 || index >= int(layouts.size())) return;
    layouts.erase(layouts.begin() + index);
    auto fix = [&](int& i) { if (i == index) i = -1; else if (i > index) i--; };
    fix(lastLandscape);
    fix(lastPortrait);
    if (current >= index && current > 0) current--;
}

LayoutSet LayoutSet::Defaults(const std::vector<int>& channels) {
    LayoutSet s;
    s.layouts.push_back(CameraLayout::Auto(L"Horizontal", Orientation::Landscape, channels));
    s.layouts.push_back(CameraLayout::Auto(L"Vertical", Orientation::Portrait, channels));
    s.current = 0;
    s.lastLandscape = 0;
    s.lastPortrait = 1;
    return s;
}

void LayoutSet::EnablePerfWidget(bool on) {
    bool placed = false;
    for (auto& l : layouts) {
        if (!on) l.Remove(kPerfWidget);
        else if (l.Find(kPerfWidget)) placed = true;
    }
    if (on && !placed) Current().Add(kPerfWidget);
}

void LayoutSet::UpdateChannels(const std::vector<int>& before, const std::vector<int>& after) {
    for (auto& l : layouts) {
        if (before.empty() && l.cells.empty()) {   // the first cameras: a grid of the right size, in order
            const CameraLayout fresh = CameraLayout::Auto(l.name, l.orientation, after);
            l.cols = fresh.cols;
            l.rows = fresh.rows;
            l.cells = fresh.cells;
            continue;
        }
        l.Prune(after);
        for (int ch : after)
            if (std::find(before.begin(), before.end(), ch) == before.end()) l.Add(ch);
    }
}

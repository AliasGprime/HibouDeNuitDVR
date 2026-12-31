// Panel with the settings of a Tapo camera, beside its picture when it is shown alone: only where things go and what a
// press does, the app draws it. Shared by the Windows and Linux apps.
#pragma once
#include <string>
#include <vector>

#include "tapo_client.h"

struct TapoItem {
    enum Kind { Title, Status, Group, Label, Value, Button, Track, Close, Restore, Reboot };
    Kind kind;
    float x, y, w, h;
    std::string text;               // UTF-8
    std::string key, value;         // Button: what a press asks for; Track: key only
    bool on = false;                // Button: in place; Label, Status: in red
    float fill = 0;                 // Track: 0 to 1
    bool Has(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    bool Pressable() const { return kind == Button || kind == Track || kind >= Close; }
};

struct TapoPanel {
    float x = 0, w = 0, h = 0;      // from the top of the window
    float listTop = 0;              // the items after `fixed` scroll below this line
    float overflow = 0;             // furthest scroll
    size_t fixed = 0;
    std::vector<TapoItem> items;
    const TapoItem* At(float px, float py) const;
};

float TapoPanelWidth(float windowW, float unit);
TapoPanel LayoutTapoPanel(const TapoState& state, float windowW, float windowH, float unit, float scroll);
// What the setting becomes with the mouse there on its track.
std::string TapoTrackValue(const TapoState& state, const TapoItem& track, float px);

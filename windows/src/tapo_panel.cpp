#include "tapo_panel.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

const TapoItem* TapoPanel::At(float px, float py) const {
    for (size_t i = 0; i < items.size(); i++)
        if (items[i].Pressable() && items[i].Has(px, py) && (i < fixed || py >= listTop)) return &items[i];
    return nullptr;
}

float TapoPanelWidth(float windowW, float unit) { return std::min(windowW, 390 * unit); }

namespace {
const TapoSetting* Setting(const std::string& key) {
    for (const auto& s : TapoSettings()) if (key == s.key) return &s;
    return nullptr;
}
// Where a value stands in the choices; one that is not there, a fraction, goes to the nearest.
int Index(const TapoValue& v) {
    auto number = [](const std::string& s) { const size_t i = s.find('/'); return i == std::string::npos ? std::atof(s.c_str()) : std::atof(s.c_str()) / std::max(1.0, std::atof(s.c_str() + i + 1)); };
    int best = 0;
    for (size_t i = 0; i < v.choices.size(); i++)
        if (std::abs(number(v.choices[i].value) - number(v.value)) < std::abs(number(v.choices[size_t(best)].value) - number(v.value))) best = int(i);
    return best;
}
}

TapoPanel LayoutTapoPanel(const TapoState& state, float windowW, float windowH, float unit, float scroll) {
    TapoPanel p;
    p.w = TapoPanelWidth(windowW, unit);
    p.x = windowW - p.w;
    p.h = windowH;
    const float pad = 12 * unit, left = p.x + pad, right = windowW - pad, gap = 4 * unit;
    auto add = [&](TapoItem::Kind kind, float x, float y, float w, float h, std::string text, std::string key = "", std::string value = "", bool on = false, float fill = 0) {
        p.items.push_back({kind, x, y, w, h, std::move(text), std::move(key), std::move(value), on, fill});
    };
    add(TapoItem::Title, left, 6 * unit, right - left - 40 * unit, 32 * unit, "Réglages de la caméra");
    add(TapoItem::Close, right - 32 * unit, 6 * unit, 32 * unit, 32 * unit, "×");
    bool refused = false;
    for (const auto& v : state.values) refused = refused || v.second.refused;
    const std::string status = !state.error.empty() ? state.error : !state.ready ? "Lecture des réglages…"
                             : refused ? "En rouge : la caméra n'a pas gardé ce réglage." : "Chaque changement est envoyé tout de suite.";
    add(TapoItem::Status, left, 38 * unit, right - left, 24 * unit, status, "", "", !state.error.empty() || refused);
    p.fixed = p.items.size();
    p.listTop = 66 * unit;
    if (!state.ready) return p;

    float y = p.listTop - scroll;
    const char* group = "";
    const float labelW = 134 * unit, row = 32 * unit, box = 26 * unit;
    for (const auto& s : TapoSettings()) {
        const auto it = state.values.find(s.key);
        if (it == state.values.end()) continue;
        const TapoValue& v = it->second;
        if (std::string(group) != s.group) {
            group = s.group;
            add(TapoItem::Group, left, y, right - left, 30 * unit, group);
            y += 32 * unit;
        }
        const float top = y + (row - box) / 2;
        const bool wide = s.look == TapoSetting::Buttons && v.choices.size() > 3;    // the buttons take a line of their own
        add(TapoItem::Label, left, y, wide ? right - left : labelW, row, s.label, "", "", v.refused);
        if (s.look == TapoSetting::Buttons) {
            const float x0 = wide ? left : left + labelW, n = float(std::max<size_t>(1, v.choices.size()));
            const float w = (right - x0 - gap * (n - 1)) / n;
            if (wide) y += row - 4 * unit;
            for (size_t i = 0; i < v.choices.size(); i++)
                add(TapoItem::Button, x0 + float(i) * (w + gap), wide ? y : top, w, box, v.choices[i].label, s.key, v.choices[i].value, v.choices[i].value == v.value);
        } else {
            const bool steps = s.look == TapoSetting::Steps && !v.choices.empty();
            const int now = steps ? Index(v) : std::clamp(std::atoi(v.value.c_str()), 0, 100), last = steps ? int(v.choices.size()) - 1 : 100;
            auto to = [&](int d) { const int i = std::clamp(now + d, 0, last); return steps ? v.choices[size_t(i)].value : std::to_string(i); };
            const float valueW = 50 * unit, trackX = left + labelW + box + gap, plusX = right - valueW - box;
            add(TapoItem::Button, left + labelW, top, box, box, "−", s.key, to(steps ? -1 : -5));
            add(TapoItem::Track, trackX, top, plusX - gap - trackX, box, "", s.key, "", false, last ? float(now) / float(last) : 0);
            add(TapoItem::Button, plusX, top, box, box, "+", s.key, to(steps ? 1 : 5));
            add(TapoItem::Value, right - valueW, y, valueW, row, v.value);
        }
        y += row;
    }
    y += 10 * unit;
    add(TapoItem::Restore, left, y, right - left, 32 * unit, "Remettre l'image d'origine");
    y += 38 * unit;
    add(TapoItem::Reboot, left, y, right - left, 32 * unit, "Redémarrer la caméra");
    y += 44 * unit;
    p.overflow = std::max(0.f, y + scroll - windowH);
    return p;
}

std::string TapoTrackValue(const TapoState& state, const TapoItem& track, float px) {
    const auto it = state.values.find(track.key);
    const TapoSetting* s = Setting(track.key);
    if (it == state.values.end() || !s || track.w <= 0) return "";
    const float at = std::clamp((px - track.x) / track.w, 0.f, 1.f);
    if (s->look != TapoSetting::Steps || it->second.choices.empty()) return std::to_string(int(std::lround(at * 100)));
    return it->second.choices[size_t(std::lround(at * float(it->second.choices.size() - 1)))].value;
}

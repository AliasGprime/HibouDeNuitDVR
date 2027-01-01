// Puts the cameras of the relay among those of the application. One that is already there is not doubled: it keeps its
// name, its place and its display choices, and follows the relay for the rest.
// Shared by the Windows and Linux apps: include the settings.h of the application before it.
#pragma once
#include "relay_cameras.h"
#ifdef _WIN32
#include "util.h"
#endif

#include <algorithm>

// The display choices of a camera that leaves.
inline void ForgetCamera(AppSettings& s, int channel) {
    s.formats[size_t(channel)] = s.turns[size_t(channel)] = s.lights[size_t(channel)] = 0;
    s.zooms.erase(channel);
    s.dvrNames.erase(channel);
}


inline void RemoveDvr(AppSettings& s) {
    for (int ch = 0; ch < 16; ch++) ForgetCamera(s, ch);
    s.dvr = {};
    s.dvrRemoved.clear();
    s.dvr.channels = 0;
    s.dvrFromRelay = false;
}

// One camera leaves. If the relay has it, it is not to come back by itself.
inline void RemoveCamera(AppSettings& s, int channel) {
    ForgetCamera(s, channel);
    if (channel < 16) {
        s.dvr.disabled.insert(channel);
        s.dvrRemoved.insert(channel);
        for (int ch = 0; ch < s.dvr.channels; ch++) if (!s.dvrRemoved.count(ch)) return;
#ifdef _WIN32
        if (s.dvrFromRelay) s.relayRemoved.insert(ToUtf8(s.dvr.host));
#else
        if (s.dvrFromRelay) s.relayRemoved.insert(s.dvr.host);
#endif
        RemoveDvr(s);                  // that was its last one
        return;
    }
    for (size_t i = 0; i < s.ipCams.size(); i++) {
        if (s.ipCams[i].channel != channel) continue;
        if (s.ipCams[i].fromRelay) s.relayRemoved.insert(s.ipCams[i].host);
        s.ipCams.erase(s.ipCams.begin() + long(i));
        return;
    }
}

// A hidden camera stays in the list and keeps its settings, but is in no layout.
inline void HideCamera(AppSettings& s, int channel, bool hide) {
    if (IpCamConfig* c = FindIpCam(s, channel)) c->enabled = !hide;
    else if (hide) s.dvr.disabled.insert(channel);
    else s.dvr.disabled.erase(channel);
}

// Returns true if something changed in `s`.
inline bool MergeRelayCameras(AppSettings& s, std::vector<RelayCamera> list) {
    list.erase(std::remove_if(list.begin(), list.end(), [&](const RelayCamera& c) { return s.relayRemoved.count(c.host) > 0; }), list.end());
#ifdef _WIN32
    auto native = [](const std::string& t) { return FromUtf8(t); };
#else
    auto native = [](const std::string& t) { return t; };
#endif
    bool changed = false;

    // The application has room for one DVR.
    const auto dvr = std::find_if(list.begin(), list.end(), [](const RelayCamera& c) { return c.IsDvr(); });
    if (dvr == list.end()) {
        if (s.dvrFromRelay) { RemoveDvr(s); changed = true; }
    } else if (const auto host = native(dvr->host); s.dvr.channels == 0 || s.dvrFromRelay || s.dvr.host == host) {
        const auto user = native(dvr->user), password = native(dvr->password);
        if (s.dvr.channels == 0 || s.dvr.host != host) RemoveDvr(s);      // another one: nothing of the old one stays
        if (s.dvr.channels != dvr->channels || s.dvr.host != host || s.dvr.port != dvr->port || s.dvr.user != user || s.dvr.password != password || !s.dvrFromRelay) {
            s.dvr.host = host;
            s.dvr.port = dvr->port;
            s.dvr.user = user;
            s.dvr.password = password;
            s.dvr.channels = dvr->channels;
            s.dvr.disabled.erase(s.dvr.disabled.lower_bound(dvr->channels), s.dvr.disabled.end());
            s.dvrFromRelay = true;
            changed = true;
        }
    }

    for (size_t i = 0; i < s.ipCams.size();) {
        const IpCamConfig& c = s.ipCams[i];
        const bool still = !c.fromRelay || std::any_of(list.begin(), list.end(), [&](const RelayCamera& r) { return !r.IsDvr() && r.host == c.host; });
        if (still) { i++; continue; }
        ForgetCamera(s, c.channel);
        s.ipCams.erase(s.ipCams.begin() + long(i));
        changed = true;
    }
    for (const RelayCamera& r : list) {
        if (r.IsDvr()) continue;
        const std::string path = r.brand == "tapo" ? IpCamConfig::kTapoPath : r.brand == "xiongmai" ? "" : r.path;
        const auto known = std::find_if(s.ipCams.begin(), s.ipCams.end(), [&](const IpCamConfig& c) { return c.host == r.host; });
        if (known != s.ipCams.end()) {
            if (known->fromRelay && known->port == r.port && known->user == r.user && known->password == r.password && known->path == path) continue;
            known->fromRelay = true;
            if (known->name.empty()) known->name = r.name;
            known->port = r.port;
            known->user = r.user;
            known->password = r.password;
            known->path = path;
            changed = true;
            continue;
        }
        IpCamConfig c;
        c.channel = kIpCamera;
        while (FindIpCam(s, c.channel)) c.channel++;
        if (!IsIpCamera(c.channel)) break;
        c.fromRelay = c.enabled = true;
        c.name = r.name;
        c.host = r.host;
        c.port = r.port;
        c.user = r.user;
        c.password = r.password;
        c.path = path;
        s.ipCams.push_back(c);
        std::sort(s.ipCams.begin(), s.ipCams.end(), [](const IpCamConfig& a, const IpCamConfig& b) { return a.channel < b.channel; });
        changed = true;
    }
    return changed;
}

// The relay goes: its cameras too, or they stay and are reached directly.
inline void RemoveRelay(AppSettings& s, bool keepCameras) {
    if (!keepCameras) MergeRelayCameras(s, {});
    s.relayRemoved.clear();
    for (auto& c : s.ipCams) c.fromRelay = false;
    s.dvrFromRelay = false;
    s.relay = {};
}

// Portable settings: HibouDeNuitDVR.ini next to the .exe (or in %APPDATA% if that folder is
// read-only). The password is encrypted with Windows DPAPI for the current user: on another
// PC or another account it cannot be decrypted and the app simply asks for it again.
#pragma once
#include "dvr_client.h"
#include "layout.h"

struct AppSettings {
    DvrConfig dvr;
    bool configured = false;
    bool checkUpdates = true;
    std::wstring skippedVersion;   // "ignore this version" from the update prompt
    RECT window = {0, 0, 0, 0};    // last window position (empty = default)
    bool maximized = false;
    bool focusDoubleClick = false; // show a camera alone on double-click instead of a single click
    LayoutSet layouts;             // camera layouts ([Layouts] section)
};

// Enabled cameras (0-based), in order.
std::vector<int> EnabledChannels(const DvrConfig& c);

std::wstring SettingsPath();
AppSettings LoadSettings();
void SaveSettings(const AppSettings& s);

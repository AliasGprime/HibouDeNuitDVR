// Settings: ~/.config/HibouDeNuitDVR/HibouDeNuitDVR.ini (or $XDG_CONFIG_HOME), readable by the
// current user only. Same keys as the Windows .ini. The password is stored encoded, not encrypted:
// the file permissions (0600) are what protect it, as for most Linux applications.
#pragma once
#include "dvr_client.h"
#include "layout.h"

#include <QByteArray>
#include <QString>

struct AppSettings {
    DvrConfig dvr;
    bool configured = false;
    bool checkUpdates = true;
    QString skippedVersion;        // "ignore this version" from the update prompt
    QByteArray geometry;           // QWidget::saveGeometry()
    bool focusDoubleClick = false; // show a camera alone on double-click instead of a single click
    LayoutSet layouts;             // camera layouts ([Layouts] section)
};

// Enabled cameras (0-based), in order.
std::vector<int> EnabledChannels(const DvrConfig& c);

QString SettingsPath();
AppSettings LoadSettings();
void SaveSettings(const AppSettings& s);

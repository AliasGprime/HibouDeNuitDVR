// Settings: ~/.config/HibouDeNuitDVR/HibouDeNuitDVR.ini (or $XDG_CONFIG_HOME), readable by the
// current user only. Same keys as the Windows .ini. The password is stored encoded, not encrypted:
// the file permissions (0600) are what protect it, as for most Linux applications.
#pragma once
#include "dvr_client.h"
#include "layout.h"
#include "perf.h"
#include "picture_format.h"
#include "view_zoom.h"
#include "rtsp_client.h"
#include "streams.h"

#include <QByteArray>
#include <QString>

struct AppSettings {
    DvrConfig dvr;
    IpCamConfig ipCam;             // camera outside the DVR ([CameraIP] section)
    std::vector<StreamConfig> streams;   // videos from the Internet ([Streams] section)
    bool configured = false;
    bool checkUpdates = true;
    QString skippedVersion;        // "ignore this version" from the update prompt
    QByteArray geometry;           // QWidget::saveGeometry()
    bool focusDoubleClick = false; // show a camera alone on double-click instead of a single click
    int ptzSpeed = 2;              // PtzSpeed: how the arrows turn the IP camera
    int ipLens = 0;                // lens of the IP camera when last seen: 1 wide, 2 near, 0 not known
    bool hideText = false;         // no camera names nor frame rates on the pictures
    PictureFormats formats = {};   // display format of each camera (4:3, 16:9, stretched…)
    LayoutSet layouts;             // camera layouts ([Layouts] section)
    PerfConfig perf;               // "Performances" widget ([Performances] section)
};

// Enabled cameras (0-based, kIpCamera last), in order.
std::vector<int> EnabledChannels(const AppSettings& s);

// What a layout can hold: the enabled cameras, then the streams.
std::vector<int> PlacedChannels(const AppSettings& s);

// Forgets the streams that are in no layout any more.
void PruneStreams(AppSettings& s);

// After the settings dialog: brings `edited.layouts` in line with the cameras and widget now enabled.
void UpdateLayouts(const AppSettings& before, AppSettings& edited);

QString SettingsPath();
AppSettings LoadSettings();
void SaveSettings(const AppSettings& s);

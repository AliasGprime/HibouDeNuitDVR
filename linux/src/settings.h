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
#include <map>
#include <set>
#include <string>

struct AppSettings {
    DvrConfig dvr;                     // 0 channels: no Swann DVR in the application
    bool dvrFromRelay = false;         // added with the relay, and kept as the relay says
    std::map<int, std::string> dvrNames;   // given by the user to its cameras (UTF-8), by channel
    std::set<int> dvrRemoved;          // its cameras the user removed; the others in dvr.disabled are only hidden
    std::set<std::string> relayRemoved;    // addresses the relay has, but that the user removed from the application
    std::vector<IpCamConfig> ipCams;   // cameras outside the DVR, by channel ([CameraIP], [CameraIP2]… sections)
    RelayConfig relay;                 // the user's own relay, between the cameras and this app ([MonDVR] section)
    std::vector<StreamConfig> streams;   // videos from the Internet ([Streams] section)
    bool checkUpdates = true;
    QString skippedVersion;        // "ignore this version" from the update prompt
    QByteArray geometry;           // QWidget::saveGeometry()
    bool focusDoubleClick = false; // show a camera alone on double-click instead of a single click
    int ptzSpeed = 2;              // PtzSpeed: how the arrows turn an IP camera
    bool hideText = false;         // no camera names nor frame rates on the pictures
    PictureFormats formats = {};   // display format of each camera (4:3, 16:9, stretched…)
    PictureFormats turns = {};     // quarter turns of each camera on screen
    PictureFormats lights = {};    // brightness added by the app: 1 + 0 to 100, 0 = none (50)
    ViewZooms zooms;               // part of the picture shown, by camera or stream
    int Light(int channel) const { return lights[channel] ? lights[channel] - 1 : 50; }
    LayoutSet layouts;             // camera layouts ([Layouts] section)
    PerfConfig perf;               // "Performances" widget ([Performances] section)
};

// The IP camera with this channel, nullptr if there is none.
IpCamConfig* FindIpCam(AppSettings& s, int channel);
const IpCamConfig* FindIpCam(const AppSettings& s, int channel);

// Enabled cameras (0-based, the IP cameras last), in order.
std::vector<int> EnabledChannels(const AppSettings& s);

// What a layout can hold: the enabled cameras, then the streams.
std::vector<int> PlacedChannels(const AppSettings& s);

// Nothing was added yet, hidden cameras and streams included.
bool IsEmpty(const AppSettings& s);

// After the settings dialog: brings `edited.layouts` in line with the cameras and widget now enabled.
void UpdateLayouts(const AppSettings& before, AppSettings& edited);

QString SettingsPath();
AppSettings LoadSettings();
void SaveSettings(const AppSettings& s);

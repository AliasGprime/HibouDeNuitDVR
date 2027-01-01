// The one window where everything is added: an IP camera, the Swann DVR, a relay with all its cameras, or a stream.
// It also shows the settings of what was added. CameraManager is the window that lists the cameras and leads to this one.
#pragma once
#include "settings.h"

#include <functional>
#include <string>
#include <vector>

enum class Source { None, IpCamera, Swann, Relay, Stream };

struct SourceForm {
    Source source = Source::None;  // None: the window first asks what to add
    bool isNew = true;
    bool hasDvr = false, hasRelay = false;   // already in the application, which has room for one of each: `dvr` and `relay` hold them
    bool dvrFromRelay = false;     // the relay takes care of its address and account
    IpCamConfig cam;
    DvrConfig dvr;
    RelayConfig relay;
    StreamConfig stream;
    bool answered = false;         // `cameras` is what the relay has
    std::vector<RelayCamera> cameras;
};

// Returns true if the user saved.
bool ShowSourceDialog(HWND owner, SourceForm& form);

constexpr int kRelayRow = -1;

struct CameraRow {
    int id;                        // channel of a camera or stream, or kRelayRow
    std::wstring name, origin;
    bool hidden = false;
};

// What the buttons of the list do. Each one gets the window to put its own windows over.
struct CameraActions {
    std::function<std::vector<CameraRow>()> rows;
    std::function<void(HWND)> add;
    std::function<void(HWND, const std::vector<int>&)> remove;
    std::function<void(HWND, int)> rename, settings;
    std::function<void(const std::vector<int>&, bool)> hide;     // false: shown again
};

// "Gestion des caméras": every camera in a list, with Ajouter, Éditer, Supprimer, Renommer and Cacher.
void ShowCameraManager(HWND owner, const CameraActions& actions);

// The one window where everything is added: an IP camera, the Swann DVR, a relay with all its cameras, or a stream.
// It also shows the settings of what was added. ShowCameraManager is the window that lists the cameras and leads to this one.
// Same as windows/src/add_dialog.h.
#pragma once
#include "settings.h"

#include <QString>
#include <functional>
#include <future>
#include <vector>

class QWidget;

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
bool ShowSourceDialog(QWidget* parent, SourceForm& form);

constexpr int kRelayRow = -1;

struct CameraRow {
    int id;                        // channel of a camera or stream, or kRelayRow
    QString name, origin;
    bool hidden = false;
    bool operator==(const CameraRow& o) const { return id == o.id && name == o.name && origin == o.origin && hidden == o.hidden; }
};

// What the buttons of the list do. Each one gets the window to put its own windows over.
struct CameraActions {
    std::function<std::vector<CameraRow>()> rows;
    std::function<void(QWidget*)> add;
    std::function<void(QWidget*, const std::vector<int>&)> remove;
    std::function<void(QWidget*, int)> rename, settings;
    std::function<void(const std::vector<int>&, bool)> hide;     // false: shown again
};

// "Gestion des caméras": every camera in a list, with Ajouter, Éditer, Supprimer, Renommer and Cacher.
void ShowCameraManager(QWidget* parent, const CameraActions& actions);

// AskRelay without waiting for it: the result is looked at from a timer, and may be dropped at any time.
std::future<RelayAnswer> AskRelayLater(const RelayConfig& relay);
template <class T> bool IsReady(const std::future<T>& f) { return f.valid() && f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }

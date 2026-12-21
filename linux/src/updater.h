// Update check against the GitHub releases of the project. The program replaces itself: the new
// file is written next to it and renamed over it (Linux allows replacing a running program), then
// the app restarts. The download is checked against the SHA-256 digest GitHub publishes.
#pragma once
#include <QString>
#include <functional>

class QNetworkAccessManager;

struct UpdateInfo {
    bool ok = false;           // the check itself succeeded
    bool available = false;    // a newer version exists
    QString version;           // e.g. "0.3.1"
    QString url;               // download URL of the Linux program
    QString sha256;            // lowercase hex, may be empty if GitHub gave none
    QString error;
};

inline constexpr const char* kLinuxAssetName = "HibouDeNuitDVR-linux-x86_64";

void CheckForUpdate(QNetworkAccessManager* net, std::function<void(const UpdateInfo&)> done);
// Downloads, verifies and swaps the program. Calls `done` with the path to launch, or empty + error.
void InstallUpdate(QNetworkAccessManager* net, const UpdateInfo& info,
                   std::function<void(const QString& exe, const QString& error)> done);
int CompareVersions(const QString& a, const QString& b);

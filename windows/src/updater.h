// Update check against the GitHub releases of the project. The portable .exe replaces itself:
// the running file is renamed to .old (Windows allows renaming a running executable), the new
// one takes its name, and the app restarts. The download is checked against the SHA-256
// digest GitHub publishes for the release asset.
#pragma once
#include <string>

struct UpdateInfo {
    bool ok = false;           // the check itself succeeded
    bool available = false;    // a newer version exists
    std::wstring version;      // e.g. "0.3.0"
    std::wstring url;          // download URL of HibouDeNuitDVR.exe
    std::string sha256;        // lowercase hex, may be empty if GitHub gave none
    std::wstring error;
};

UpdateInfo CheckForUpdate();
// Downloads, verifies and swaps the executable. Returns the path to launch, or empty + error.
std::wstring InstallUpdate(const UpdateInfo& info, std::wstring& error);
// Removes the .old file left by a previous update.
void CleanupAfterUpdate();
int CompareVersions(const std::wstring& a, const std::wstring& b);

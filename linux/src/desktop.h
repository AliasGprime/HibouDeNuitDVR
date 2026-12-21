// Menu entry and icon for the current user (~/.local/share), so the app shows up in the
// applications menu like any installed program. No administrator rights needed.
#pragma once

inline constexpr const char* kDesktopId = "hiboudenuitdvr";

// Writes hiboudenuitdvr.desktop (pointing to this program) and its icon. Prints what it did.
bool InstallDesktopEntry();
// Removes the menu entry, the icon and this program; the settings are kept.
bool Uninstall();

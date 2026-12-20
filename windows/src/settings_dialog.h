#pragma once
#include "settings.h"

// Modal settings window (same fields as the Android app). Returns true if the user saved.
bool ShowSettingsDialog(HWND owner, AppSettings& settings);

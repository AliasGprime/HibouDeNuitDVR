#pragma once
#include "settings.h"

// Modal settings window (same fields as the Android app). Returns true if the user saved.
bool ShowSettingsDialog(HWND owner, AppSettings& settings);

// Modal window: what the "Performances" widget shows. Returns true on "Enregistrer".
bool ShowPerfDialog(HWND owner, PerfConfig& config);

// Modal window: address and account of the IP camera. Returns true on "Enregistrer".
bool ShowIpCamDialog(HWND owner, IpCamConfig& config);

// Small modal window asking for one line of text (layout name). Returns true on OK with a non-empty text.
bool PromptText(HWND owner, const wchar_t* title, const wchar_t* label, std::wstring& text);

#pragma once
#include "settings.h"

// Modal settings window (same fields as the Android app). Returns true if the user saved.
bool ShowSettingsDialog(HWND owner, AppSettings& settings);

// Modal window: what the "Performances" widget shows. Returns true on "Enregistrer".
bool ShowPerfDialog(HWND owner, PerfConfig& config);

// What the user did in the window of an IP camera.
enum class IpCamAnswer { Cancel, Save, Remove };

// Modal window: name, kind, address and account of an IP camera.
IpCamAnswer ShowIpCamDialog(HWND owner, IpCamConfig& config, bool isNew);

// Modal window: address and account of the user's own DVR. Returns true on "Enregistrer".
bool ShowRelayDialog(HWND owner, RelayConfig& config);

// Small modal window asking for one line of text (layout name). Returns true on OK with a non-empty text.
bool PromptText(HWND owner, const wchar_t* title, const wchar_t* label, std::wstring& text);

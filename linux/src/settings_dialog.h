#pragma once
#include "settings.h"

class QWidget;

// DVR access, active cameras and options. Returns true (and updates `settings`) on "Enregistrer".
bool ShowSettingsDialog(QWidget* parent, AppSettings& settings);
// What the "Performances" widget shows. Returns true (and updates `config`) on "Enregistrer".
bool ShowPerfDialog(QWidget* parent, PerfConfig& config);
// Address and account of the IP camera. Returns true (and updates `config`) on "Enregistrer".
bool ShowIpCamDialog(QWidget* parent, IpCamConfig& config);
// One-line text prompt; returns false on cancel or empty text. `text` is the initial value and the result.
bool PromptText(QWidget* parent, const QString& title, const QString& label, QString& text);

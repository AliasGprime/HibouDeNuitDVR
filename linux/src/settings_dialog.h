#pragma once
#include "settings.h"

class QWidget;

// Options of the application. Returns true (and updates `settings`) on "Enregistrer".
bool ShowSettingsDialog(QWidget* parent, AppSettings& settings);
// What the "Performances" widget shows. Returns true (and updates `config`) on "Enregistrer".
bool ShowPerfDialog(QWidget* parent, PerfConfig& config);
// One-line text prompt; returns false on cancel or empty text. `text` is the initial value and the result.
bool PromptText(QWidget* parent, const QString& title, const QString& label, QString& text);

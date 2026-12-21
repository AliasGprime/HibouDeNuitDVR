#include "settings_dialog.h"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>
#include <vector>

bool ShowSettingsDialog(QWidget* parent, AppSettings& settings) {
    QDialog dlg(parent);
    dlg.setWindowTitle("Réglages du DVR");
    auto* root = new QVBoxLayout(&dlg);
    auto* form = new QFormLayout;
    root->addLayout(form);

    auto* host = new QLineEdit(QString::fromStdString(settings.dvr.host));
    auto* port = new QSpinBox;
    port->setRange(1, 65535);
    port->setValue(settings.dvr.port);
    auto* user = new QLineEdit(QString::fromStdString(settings.dvr.user));
    auto* pass = new QLineEdit(QString::fromStdString(settings.dvr.password));
    pass->setEchoMode(QLineEdit::Password);
    auto* channels = new QSpinBox;
    channels->setRange(1, 16);
    channels->setValue(settings.dvr.channels);
    form->addRow("Adresse IP ou nom", host);
    form->addRow("Port", port);
    form->addRow("Identifiant", user);
    form->addRow("Mot de passe", pass);
    form->addRow("Nombre de caméras", channels);

    root->addWidget(new QLabel("Caméras actives (décocher pour ne rien recevoir)"));
    auto* grid = new QGridLayout;
    root->addLayout(grid);
    bool enabled[16];
    for (int i = 0; i < 16; i++) enabled[i] = settings.dvr.disabled.count(i) == 0;
    std::vector<QCheckBox*> checks;
    auto rebuild = [&] {
        for (QCheckBox* c : checks) delete c;
        checks.clear();
        for (int ch = 0; ch < channels->value(); ch++) {
            auto* c = new QCheckBox(QString::number(ch + 1));
            c->setChecked(enabled[ch]);
            QObject::connect(c, &QCheckBox::toggled, [&enabled, ch](bool on) { enabled[ch] = on; });
            grid->addWidget(c, ch / 4, ch % 4);
            checks.push_back(c);
        }
        dlg.adjustSize();
    };
    rebuild();
    QObject::connect(channels, &QSpinBox::valueChanged, &dlg, [&] { rebuild(); });

    auto* doubleClick = new QCheckBox("Double-clic pour afficher une caméra seule (sinon un seul clic)");
    doubleClick->setChecked(settings.focusDoubleClick);
    auto* updates = new QCheckBox("Vérifier les mises à jour au démarrage");
    updates->setChecked(settings.checkUpdates);
    root->addSpacing(6);
    root->addWidget(doubleClick);
    root->addWidget(updates);

    auto* buttons = new QDialogButtonBox;
    buttons->addButton("Enregistrer", QDialogButtonBox::AcceptRole)->setDefault(true);
    buttons->addButton("Annuler", QDialogButtonBox::RejectRole);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    root->addSpacing(6);
    root->addWidget(buttons);

    (settings.configured ? host : pass)->setFocus();
    if (dlg.exec() != QDialog::Accepted) return false;

    AppSettings e = settings;
    e.dvr.host = host->text().trimmed().toStdString();
    e.dvr.port = port->value();
    e.dvr.user = user->text().toStdString();
    e.dvr.password = pass->text().toStdString();
    e.dvr.channels = channels->value();
    e.dvr.disabled.clear();
    for (int ch = 0; ch < e.dvr.channels; ch++) if (!enabled[ch]) e.dvr.disabled.insert(ch);
    e.checkUpdates = updates->isChecked();
    e.focusDoubleClick = doubleClick->isChecked();
    e.configured = true;
    settings = e;
    return true;
}

bool PromptText(QWidget* parent, const QString& title, const QString& label, QString& text) {
    bool ok = false;
    QString t = QInputDialog::getText(parent, title, label, QLineEdit::Normal, text, &ok).trimmed();
    if (!ok || t.isEmpty()) return false;
    text = t;
    return true;
}

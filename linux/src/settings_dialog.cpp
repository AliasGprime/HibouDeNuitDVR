#include "settings_dialog.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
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

    auto* perf = new QCheckBox("Widget « Performances » (état de l'ordinateur)");
    perf->setChecked(settings.perf.enabled);
    auto* hideText = new QCheckBox("Masquer les textes sur les images (nom, images/s)");
    hideText->setChecked(settings.hideText);
    auto* doubleClick = new QCheckBox("Double-clic pour afficher une caméra seule (sinon un seul clic)");
    doubleClick->setChecked(settings.focusDoubleClick);
    auto* updates = new QCheckBox("Vérifier les mises à jour au démarrage");
    updates->setChecked(settings.checkUpdates);
    root->addSpacing(6);
    root->addWidget(perf);
    root->addWidget(hideText);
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
    e.hideText = hideText->isChecked();
    e.focusDoubleClick = doubleClick->isChecked();
    e.perf.enabled = perf->isChecked();
    e.configured = true;
    settings = e;
    return true;
}

bool ShowPerfDialog(QWidget* parent, PerfConfig& config) {
    QDialog dlg(parent);
    dlg.setWindowTitle("Widget Performances");
    auto* root = new QVBoxLayout(&dlg);
    root->addWidget(new QLabel("Informations à afficher (glisser une ligne pour changer l'ordre) :"));
    auto* list = new QListWidget;
    list->setDragDropMode(QAbstractItemView::InternalMove);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    for (int i : config.order) {
        auto* item = new QListWidgetItem(QString::fromWCharArray(PerfItemName(i)), list);
        item->setData(Qt::UserRole, i);
        // Not a drop target itself: a dragged line goes between two lines, never onto one.
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable | Qt::ItemIsDragEnabled);
        item->setCheckState((config.items >> i) & 1 ? Qt::Checked : Qt::Unchecked);
    }
    list->setCurrentRow(0);
    list->setMinimumSize(list->sizeHintForColumn(0) + 40, list->sizeHintForRow(0) * PERF_ITEM_COUNT + 2 * list->frameWidth() + 2);
    root->addWidget(list);
    auto* moves = new QHBoxLayout;
    auto* up = new QPushButton("▲ Monter");
    auto* down = new QPushButton("▼ Descendre");
    up->setAutoDefault(false);
    down->setAutoDefault(false);
    moves->addWidget(up);
    moves->addWidget(down);
    moves->addStretch();
    root->addLayout(moves);
    auto move = [list](int step) {
        int row = list->currentRow(), to = row + step;
        if (row < 0 || to < 0 || to >= list->count()) return;
        list->insertItem(to, list->takeItem(row));
        list->setCurrentRow(to);
    };
    QObject::connect(up, &QPushButton::clicked, &dlg, [move] { move(-1); });
    QObject::connect(down, &QPushButton::clicked, &dlg, [move] { move(1); });
    root->addSpacing(8);
    auto* bars = new QCheckBox("Barres de progression (0 à 100 %)");
    bars->setChecked(config.bars);
    root->addWidget(bars);
    QColor background = QColor::fromRgb(QRgb(config.background));
    auto* colors = new QHBoxLayout;
    auto* choose = new QPushButton("Couleur du fond…");
    auto* swatch = new QLabel;
    auto* black = new QPushButton("Noir");
    choose->setAutoDefault(false);
    black->setAutoDefault(false);
    swatch->setFixedWidth(40);
    colors->addWidget(choose);
    colors->addWidget(swatch);
    colors->addWidget(black);
    colors->addStretch();
    root->addLayout(colors);
    auto setBackground = [&background, swatch](const QColor& c) {
        background = c;
        swatch->setStyleSheet("background-color: " + c.name() + "; border: 1px solid gray;");
    };
    setBackground(background);
    QObject::connect(choose, &QPushButton::clicked, &dlg, [&] {
        QColor c = QColorDialog::getColor(background, &dlg, "Couleur du fond du widget");
        if (c.isValid()) setBackground(c);
    });
    QObject::connect(black, &QPushButton::clicked, &dlg, [&] { setBackground(Qt::black); });
    auto* buttons = new QDialogButtonBox;
    buttons->addButton("Enregistrer", QDialogButtonBox::AcceptRole)->setDefault(true);
    buttons->addButton("Annuler", QDialogButtonBox::RejectRole);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    root->addSpacing(6);
    root->addWidget(buttons);
    if (dlg.exec() != QDialog::Accepted) return false;
    config.items = 0;
    config.order.clear();
    for (int row = 0; row < list->count(); row++) {
        int i = list->item(row)->data(Qt::UserRole).toInt();
        config.order.push_back(i);
        if (list->item(row)->checkState() == Qt::Checked) config.items |= 1u << i;
    }
    config.bars = bars->isChecked();
    config.background = background.rgb() & 0xFFFFFF;
    return true;
}

bool ShowIpCamDialog(QWidget* parent, IpCamConfig& config) {
    QDialog dlg(parent);
    dlg.setWindowTitle("Caméra IP");
    auto* root = new QVBoxLayout(&dlg);
    // First opening: ticked already, since filling the form is meant to show the camera.
    auto* enabled = new QCheckBox("Afficher une caméra IP du réseau local");
    enabled->setChecked(config.enabled || config.host.empty());
    root->addWidget(enabled);
    auto* form = new QFormLayout;
    root->addLayout(form);
    auto* host = new QLineEdit(QString::fromStdString(config.host));
    auto* port = new QSpinBox;
    port->setRange(1, 65535);
    port->setValue(config.port);
    auto* user = new QLineEdit(QString::fromStdString(config.user));
    auto* pass = new QLineEdit(QString::fromStdString(config.password));
    pass->setEchoMode(QLineEdit::Password);
    auto* path = new QLineEdit(QString::fromStdString(config.path));
    path->setPlaceholderText("autres marques ; sinon laisser vide");
    form->addRow("Adresse IP ou nom", host);
    form->addRow("Port RTSP", port);
    form->addRow("Identifiant", user);
    form->addRow("Mot de passe", pass);
    form->addRow("Chemin RTSP", path);
    auto* low = new QCheckBox("Image réduite (moins de travail pour l'ordinateur)");
    low->setChecked(config.lowRes);
    root->addWidget(low);
    auto* note = new QLabel("Le mot de passe est celui de la caméra elle-même, pas forcément celui du compte de l'application du fabricant.");
    note->setWordWrap(true);
    root->addWidget(note);
    auto* buttons = new QDialogButtonBox;
    buttons->addButton("Enregistrer", QDialogButtonBox::AcceptRole)->setDefault(true);
    buttons->addButton("Annuler", QDialogButtonBox::RejectRole);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    root->addWidget(buttons);
    host->setFocus();
    if (dlg.exec() != QDialog::Accepted) return false;

    config.host = host->text().trimmed().toStdString();
    config.enabled = enabled->isChecked() && !config.host.empty();
    config.port = port->value();
    config.user = user->text().trimmed().toStdString();
    config.password = pass->text().toStdString();
    config.path = path->text().trimmed().toStdString();
    config.lowRes = low->isChecked();
    return true;
}

bool PromptText(QWidget* parent, const QString& title, const QString& label, QString& text) {
    bool ok = false;
    QString t = QInputDialog::getText(parent, title, label, QLineEdit::Normal, text, &ok).trimmed();
    if (!ok || t.isEmpty()) return false;
    text = t;
    return true;
}

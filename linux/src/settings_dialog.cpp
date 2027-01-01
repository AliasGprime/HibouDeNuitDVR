#include "settings_dialog.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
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

IpCamAnswer ShowIpCamDialog(QWidget* parent, IpCamConfig& config, bool isNew) {
    QDialog dlg(parent);
    dlg.setWindowTitle(isNew ? "Ajouter une caméra IP" : "Caméra IP");
    auto* root = new QVBoxLayout(&dlg);
    auto* form = new QFormLayout;
    root->addLayout(form);
    auto* name = new QLineEdit(QString::fromStdString(config.name));
    name->setPlaceholderText("Par exemple : Salon");
    name->setMaxLength(40);
    auto* kind = new QComboBox;
    kind->addItems({"Tapo (TP-Link)", "iCSee, XMEye", "Autre marque"});   // in the order of IpCamKind
    kind->setCurrentIndex(int(config.Kind()));
    auto* host = new QLineEdit(QString::fromStdString(config.host));
    auto* port = new QSpinBox;
    port->setRange(1, 65535);
    port->setValue(config.port);
    auto* user = new QLineEdit(QString::fromStdString(config.user));
    auto* pass = new QLineEdit(QString::fromStdString(config.password));
    pass->setEchoMode(QLineEdit::Password);
    auto* path = new QLineEdit(config.Kind() == IpCamKind::Other ? QString::fromStdString(config.path) : QString());
    path->setPlaceholderText("autre marque");
    form->addRow("Nom", name);
    form->addRow("Marque", kind);
    form->addRow("Adresse IP ou nom", host);
    form->addRow("Port RTSP", port);
    form->addRow("Identifiant", user);
    form->addRow("Mot de passe", pass);
    form->addRow("Chemin RTSP", path);
    auto* low = new QCheckBox("Image réduite (moins de travail pour l'ordinateur)");
    low->setChecked(config.lowRes);
    root->addWidget(low);
    auto* enabled = new QCheckBox("Afficher cette caméra");
    enabled->setChecked(config.enabled);
    root->addWidget(enabled);
    auto* note = new QLabel;
    note->setWordWrap(true);
    note->setMinimumSize(360, 3 * note->fontMetrics().lineSpacing());
    note->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    root->addWidget(note);
    auto onKind = [=] {
        const auto k = IpCamKind(kind->currentIndex());
        path->setEnabled(k == IpCamKind::Other);
        note->setText(k == IpCamKind::Tapo ? "Tape le compte créé dans la caméra elle-même, pas celui de TP-Link."
                      : k == IpCamKind::XiongMai ? "Le mot de passe est celui de la caméra elle-même, pas forcément celui du compte de l'application du fabricant."
                      : "Le chemin RTSP est donné par le fabricant. Par exemple : /live/ch0");
        // The account every iCSee camera comes with.
        if (k == IpCamKind::XiongMai && user->text().isEmpty()) user->setText("admin");
        else if (k == IpCamKind::Tapo && user->text() == "admin") user->clear();
    };
    QObject::connect(kind, &QComboBox::currentIndexChanged, &dlg, onKind);
    onKind();
    auto* buttons = new QDialogButtonBox;
    buttons->addButton("Enregistrer", QDialogButtonBox::AcceptRole)->setDefault(true);
    buttons->addButton("Annuler", QDialogButtonBox::RejectRole);
    constexpr int kRemove = 2;
    if (!isNew) QObject::connect(buttons->addButton("Retirer…", QDialogButtonBox::DestructiveRole), &QPushButton::clicked, &dlg, [&dlg] { dlg.done(kRemove); });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, [&dlg, host] {
        if (!host->text().trimmed().isEmpty()) { dlg.accept(); return; }
        QMessageBox::warning(&dlg, "Caméra IP", "Il manque l'adresse de la caméra. Par exemple : 192.168.1.50");
        host->setFocus();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    root->addWidget(buttons);
    (isNew ? name : host)->setFocus();
    const int answer = dlg.exec();
    if (answer == kRemove) return IpCamAnswer::Remove;
    if (answer != QDialog::Accepted) return IpCamAnswer::Cancel;

    const auto k = IpCamKind(kind->currentIndex());
    config.name = name->text().trimmed().toStdString();
    config.host = host->text().trimmed().toStdString();
    config.enabled = enabled->isChecked();
    config.port = port->value();
    config.user = user->text().trimmed().toStdString();
    config.password = pass->text().toStdString();
    config.path = k == IpCamKind::Tapo ? IpCamConfig::kTapoPath : k == IpCamKind::XiongMai ? "" : path->text().trimmed().toStdString();
    if (k == IpCamKind::Other && config.path.empty()) config.path = "/";
    config.lowRes = low->isChecked();
    return IpCamAnswer::Save;
}

bool ShowRelayDialog(QWidget* parent, RelayConfig& config) {
    QDialog dlg(parent);
    dlg.setWindowTitle("Mon DVR");
    auto* root = new QVBoxLayout(&dlg);
    auto* enabled = new QCheckBox("Passer par mon DVR pour les caméras IP");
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
    form->addRow("Adresse du DVR", host);
    form->addRow("Port", port);
    form->addRow("Identifiant du DVR", user);
    form->addRow("Mot de passe du DVR", pass);
    auto* note = new QLabel("L'identifiant et le mot de passe choisis sur le DVR, pas ceux d'une caméra. Si le DVR ne répond pas, "
                            "l'application va directement aux caméras, puis revient au DVR dès qu'il répond.");
    note->setWordWrap(true);
    note->setMinimumSize(360, 4 * note->fontMetrics().lineSpacing());
    root->addWidget(note);
    auto* buttons = new QDialogButtonBox;
    buttons->addButton("Enregistrer", QDialogButtonBox::AcceptRole)->setDefault(true);
    buttons->addButton("Annuler", QDialogButtonBox::RejectRole);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, [&dlg, host, enabled] {
        if (!enabled->isChecked() || !host->text().trimmed().isEmpty()) { dlg.accept(); return; }
        QMessageBox::warning(&dlg, "Mon DVR", "Il manque l'adresse de ton DVR. Par exemple : 192.168.1.60");
        host->setFocus();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    root->addWidget(buttons);
    host->setFocus();
    if (dlg.exec() != QDialog::Accepted) return false;
    config.enabled = enabled->isChecked();
    config.host = host->text().trimmed().toStdString();
    config.port = port->value();
    config.user = user->text().trimmed().toStdString();
    config.password = pass->text().toStdString();
    return true;
}

bool PromptText(QWidget* parent, const QString& title, const QString& label, QString& text) {
    bool ok = false;
    QString t = QInputDialog::getText(parent, title, label, QLineEdit::Normal, text, &ok).trimmed();
    if (!ok || t.isEmpty()) return false;
    text = t;
    return true;
}

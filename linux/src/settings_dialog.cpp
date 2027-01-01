#include "settings_dialog.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

bool ShowSettingsDialog(QWidget* parent, AppSettings& settings) {
    QDialog dlg(parent);
    dlg.setWindowTitle("Réglages de l'application");
    auto* root = new QVBoxLayout(&dlg);
    auto* perf = new QCheckBox("Widget « Performances » (état de l'ordinateur)");
    perf->setChecked(settings.perf.enabled);
    auto* hideText = new QCheckBox("Masquer les textes sur les images (nom, images/s)");
    hideText->setChecked(settings.hideText);
    auto* doubleClick = new QCheckBox("Double-clic pour afficher une caméra seule (sinon un seul clic)");
    doubleClick->setChecked(settings.focusDoubleClick);
    auto* updates = new QCheckBox("Vérifier les mises à jour au démarrage");
    updates->setChecked(settings.checkUpdates);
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

    if (dlg.exec() != QDialog::Accepted) return false;

    settings.checkUpdates = updates->isChecked();
    settings.hideText = hideText->isChecked();
    settings.focusDoubleClick = doubleClick->isChecked();
    settings.perf.enabled = perf->isChecked();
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

bool PromptText(QWidget* parent, const QString& title, const QString& label, QString& text) {
    bool ok = false;
    QString t = QInputDialog::getText(parent, title, label, QLineEdit::Normal, text, &ok).trimmed();
    if (!ok || t.isEmpty()) return false;
    text = t;
    return true;
}

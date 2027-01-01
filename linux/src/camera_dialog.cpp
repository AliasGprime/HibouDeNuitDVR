#include "camera_dialog.h"
#include "util.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCommandLinkButton>
#include <QDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QShortcut>
#include <QSpinBox>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <thread>

std::future<RelayAnswer> AskRelayLater(const RelayConfig& relay) {
    std::promise<RelayAnswer> promise;
    std::future<RelayAnswer> answer = promise.get_future();
    std::thread([relay, promise = std::move(promise)]() mutable { promise.set_value(AskRelay(relay)); }).detach();
    return answer;
}

namespace {

QString Str(const std::string& s) { return QString::fromStdString(s); }

class SourceDialog : public QDialog {
public:
    SourceDialog(QWidget* parent, SourceForm& form) : QDialog(parent), form_(form), canGoBack_(form.source == Source::None) {
        for (int i = 0; i < 16; i++) shown_[i] = !form_.dvr.disabled.count(i);
        if (form_.isNew) form_.cam.path = IpCamConfig::kTapoPath;
        kind_ = form_.cam.Kind();
        link_ = QString::fromStdWString(StreamLink(form_.stream.video));
        root_ = new QVBoxLayout(this);
        root_->setSizeConstraint(QLayout::SetFixedSize);     // the window follows its content
        connect(&poll_, &QTimer::timeout, this, [this] {
            if (!IsReady(answer_)) return;
            poll_.stop();
            OnRelay(answer_.get());
        });
        Build();
    }

private:
    bool FromRelay() const { return form_.source == Source::IpCamera ? form_.cam.fromRelay : form_.source == Source::Swann && form_.dvrFromRelay; }

    QLineEdit* Field(const QString& label, const QString& text, const QString& example = {}, bool password = false) {
        auto* e = new QLineEdit(text);
        e->setPlaceholderText(example);
        if (password) e->setEchoMode(QLineEdit::Password);
        rows_->addRow(label, e);
        return e;
    }
    QSpinBox* Number(const QString& label, int value, int max) {
        auto* n = new QSpinBox;
        n->setRange(1, max);
        n->setValue(value);
        rows_->addRow(label, n);
        return n;
    }
    QCheckBox* Check(const QString& text, bool on) {
        auto* c = new QCheckBox(text);
        c->setChecked(on);
        box_->addWidget(c);
        return c;
    }
    QLabel* Note(const QString& text) {
        auto* l = new QLabel(text);
        l->setTextFormat(Qt::PlainText);
        l->setWordWrap(true);
        l->setFixedWidth(kWidth);
        box_->addWidget(l);
        return l;
    }
    void Form() {
        rows_ = new QFormLayout;
        box_->addLayout(rows_);
    }

    void Build() {
        if (page_) {                                       // later: one of its buttons may be what called this
            root_->removeWidget(page_);
            page_->hide();
            page_->deleteLater();
        }
        name_ = host_ = user_ = pass_ = path_ = linkEdit_ = nullptr;
        port_ = channels_ = nullptr;
        kindBox_ = nullptr;
        low_ = visible_ = used_ = nullptr;
        note_ = nullptr;
        ok_ = back_ = nullptr;
        page_ = new QWidget;
        box_ = new QVBoxLayout(page_);
        box_->setContentsMargins(0, 0, 0, 0);
        QWidget* first = nullptr;
        QString title = "Ajouter une caméra, un relais ou un stream";
        switch (form_.source) {
        case Source::None:
            Note("Que veux-tu ajouter ?");
            first = Choice(Source::IpCamera, "Une caméra IP", "Tapo, iCSee ou une autre marque");
            Choice(Source::Swann, "Un DVR Swann", "Toutes ses caméras d'un coup");
            Choice(Source::Relay, "Un relais", "Toutes les caméras qu'il connaît, d'un coup");
            Choice(Source::Stream, "Un stream live", "Un lien YouTube ou Angelcam");
            break;
        case Source::IpCamera:
            title = form_.isNew ? "Ajouter une caméra IP" : "Caméra IP";
            BuildCamera();
            first = form_.isNew ? static_cast<QWidget*>(kindBox_) : name_;
            break;
        case Source::Swann:
            title = form_.isNew ? "Ajouter un DVR Swann" : "DVR Swann";
            BuildSwann();
            first = host_;
            break;
        case Source::Relay:
            title = form_.isNew ? "Ajouter un relais" : "Relais";
            BuildRelay();
            first = host_;
            break;
        case Source::Stream:
            title = form_.isNew ? "Ajouter un stream live" : "Stream live";
            Form();
            linkEdit_ = Field("Lien", link_, "https://www.youtube.com/watch?v=…");
            name_ = Field("Nom", QString::fromStdWString(form_.stream.name), "vide : le titre donné par le site");
            name_->setMaxLength(40);
            Note("Un lien YouTube ou Angelcam. Pour YouTube, ouvre la vidéo ou le direct, puis copie son adresse.");
            first = linkEdit_;
            break;
        }
        setWindowTitle(title);
        auto* buttons = new QHBoxLayout;
        box_->addSpacing(6);
        box_->addLayout(buttons);
        if (form_.source != Source::None && canGoBack_) {
            back_ = new QPushButton("‹ Retour");
            back_->setAutoDefault(false);
            connect(back_, &QPushButton::clicked, this, [this] { Harvest(); form_.source = Source::None; Build(); });
            buttons->addWidget(back_);
        }
        buttons->addStretch();
        if (form_.source != Source::None) {
            ok_ = new QPushButton(form_.isNew ? "Ajouter" : "Enregistrer");
            ok_->setDefault(true);
            connect(ok_, &QPushButton::clicked, this, [this] { Save(); });
            buttons->addWidget(ok_);
        }
        auto* cancel = new QPushButton("Annuler");
        cancel->setAutoDefault(false);
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        buttons->addWidget(cancel);
        root_->addWidget(page_);
        if (first) first->setFocus();
    }

    QWidget* Choice(Source source, const QString& text, const QString& note) {
        auto* b = new QCommandLinkButton(text, note);
        b->setMinimumWidth(kWidth);
        connect(b, &QPushButton::clicked, this, [this, source] { form_.source = source; Build(); });
        box_->addWidget(b);
        return b;
    }

    void BuildCamera() {
        const IpCamConfig& c = form_.cam;
        Form();
        if (!FromRelay()) {
            kindBox_ = new QComboBox;
            kindBox_->addItems({"Tapo (TP-Link)", "iCSee, XMEye", "Autre marque"});   // in the order of IpCamKind
            kindBox_->setCurrentIndex(int(kind_));
            connect(kindBox_, &QComboBox::currentIndexChanged, this, [this](int index) {
                Harvest();
                kind_ = IpCamKind(index);
                // The account every iCSee camera comes with.
                if (kind_ == IpCamKind::XiongMai && form_.cam.user.empty()) form_.cam.user = "admin";
                else if (kind_ == IpCamKind::Tapo && form_.cam.user == "admin") form_.cam.user.clear();
                Build();
                if (kindBox_) kindBox_->setFocus();
            });
            rows_->addRow("Service (marque)", kindBox_);
        }
        name_ = Field("Nom", Str(c.name), "Par exemple : Salon");
        name_->setMaxLength(40);
        if (!FromRelay()) {
            host_ = Field("Adresse IP ou nom", Str(c.host), "Par exemple : 192.168.1.50");
            port_ = Number("Port", c.port, 65535);
            user_ = Field("Identifiant", Str(c.user));
            pass_ = Field("Mot de passe", Str(c.password), {}, true);
            if (kind_ == IpCamKind::Other) path_ = Field("Chemin RTSP", c.Kind() == IpCamKind::Other ? Str(c.path) : QString());
        }
        low_ = Check("Image réduite (moins de travail pour l'ordinateur)", c.lowRes);
        if (!form_.isNew) visible_ = Check("Afficher cette caméra", c.enabled);
        Note(FromRelay() ? "Cette caméra vient du relais : son adresse (" + Str(c.host) + ") et son mot de passe suivent ce qui est réglé sur lui."
             : kind_ == IpCamKind::Tapo ? QString("Le compte créé dans la caméra elle-même (application Tapo → Paramètres avancés → Compte de la caméra), pas celui de TP-Link.")
             : kind_ == IpCamKind::XiongMai ? QString("Le mot de passe est celui de la caméra elle-même, pas forcément celui du compte de l'application du fabricant.")
             : QString("Le chemin RTSP est donné par le fabricant. Par exemple : /live/ch0"));
    }

    void BuildSwann() {
        if (form_.isNew && form_.hasDvr) Note("Ce DVR est déjà dans l'application, qui n'en accepte qu'un. Coche les caméras à remettre.");
        DvrConfig& d = form_.dvr;
        if (!FromRelay()) {
            Form();
            host_ = Field("Adresse IP ou nom", Str(d.host), "Par exemple : 192.168.1.50");
            port_ = Number("Port", d.port, 65535);
            user_ = Field("Identifiant", Str(d.user));
            pass_ = Field("Mot de passe", Str(d.password), {}, true);
            channels_ = Number("Nombre de caméras", std::clamp(d.channels, 1, 16), 16);
        }
        box_->addWidget(new QLabel("Caméras à afficher (les autres sont cachées)"));
        auto* grid = new QGridLayout;
        box_->addLayout(grid);
        std::vector<QCheckBox*> boxes;
        for (int i = 0; i < 16; i++) {
            auto* c = new QCheckBox(QString::number(i + 1));
            c->setChecked(shown_[i]);
            connect(c, &QCheckBox::toggled, this, [this, i](bool on) { shown_[i] = on; });
            grid->addWidget(c, i / 4, i % 4);
            c->setVisible(i < d.channels);
            boxes.push_back(c);
        }
        if (channels_)
            connect(channels_, &QSpinBox::valueChanged, this, [boxes](int n) { for (int i = 0; i < 16; i++) boxes[size_t(i)]->setVisible(i < n); });
        if (FromRelay()) Note("Ce DVR vient du relais : son adresse (" + Str(d.host) + ") et son mot de passe suivent ce qui est réglé sur lui.");
    }

    void BuildRelay() {
        if (form_.isNew && form_.hasRelay) Note("Ce relais est déjà dans l'application, qui n'en accepte qu'un. « Ajouter » remet toutes ses caméras, même celles que tu as supprimées.");
        const RelayConfig& r = form_.relay;
        Form();
        host_ = Field("Adresse IP ou nom", Str(r.host), "Par exemple : 192.168.1.60");
        port_ = Number("Port", r.port, 65535);
        user_ = Field("Identifiant du relais", Str(r.user));
        pass_ = Field("Mot de passe du relais", Str(r.password), {}, true);
        if (!form_.isNew) used_ = Check("Passer par ce relais", r.enabled);
        note_ = Note("Toutes ses caméras s'ajoutent d'un coup, avec leur adresse. Si le relais s'arrête, l'application va directement à elles, puis revient à lui dès qu'il répond.");
    }

    // What is typed, back into form_.
    void Harvest() {
        auto text = [](const QLineEdit* e) { return e->text().trimmed().toStdString(); };
        if (form_.source == Source::Stream) {
            link_ = linkEdit_->text();
            form_.stream.name = name_->text().trimmed().toStdWString();
        } else if (form_.source == Source::IpCamera) {
            IpCamConfig& c = form_.cam;
            c.name = text(name_);
            c.lowRes = low_->isChecked();
            if (visible_) c.enabled = visible_->isChecked();
            if (FromRelay()) return;
            c.host = text(host_);
            c.port = port_->value();
            c.user = text(user_);
            c.password = pass_->text().toStdString();
            c.path = kind_ == IpCamKind::Tapo ? IpCamConfig::kTapoPath : kind_ == IpCamKind::XiongMai ? "" : path_ ? text(path_) : "";
            if (kind_ == IpCamKind::Other && c.path.empty()) c.path = "/";
        } else if (form_.source == Source::Swann) {
            DvrConfig& d = form_.dvr;
            if (!FromRelay()) {
                d.host = text(host_);
                d.port = port_->value();
                d.user = text(user_);
                d.password = pass_->text().toStdString();
                d.channels = channels_->value();
            }
            d.disabled.clear();
            for (int i = 0; i < d.channels; i++) if (!shown_[i]) d.disabled.insert(i);
        } else if (form_.source == Source::Relay) {
            RelayConfig& r = form_.relay;
            r.host = text(host_);
            r.port = port_->value();
            r.user = text(user_);
            r.password = pass_->text().toStdString();
            r.enabled = !used_ || used_->isChecked();
        }
    }

    void Save() {
        Harvest();
        if (form_.source == Source::Stream) {
            const std::wstring video = StreamId(link_.toStdWString());
            if (video.empty()) {
                QMessageBox::warning(this, APP_NAME, "Ce lien n'est ni une vidéo YouTube, ni une caméra Angelcam.\n\nPour YouTube, ouvre la vidéo ou le direct, puis copie son adresse. Par exemple :\n"
                                     "https://www.youtube.com/watch?v=…\nhttps://v.angelcam.com/iframe?v=…");
                linkEdit_->setFocus();
                return;
            }
            if (video != form_.stream.video) form_.stream.title.clear();
            form_.stream.video = video;
            accept();
            return;
        }
        const bool relay = form_.source == Source::Relay;
        if ((relay ? form_.relay.host : form_.source == Source::Swann ? form_.dvr.host : form_.cam.host).empty()) {
            QMessageBox::warning(this, APP_NAME, relay ? "Il manque l'adresse du relais. Par exemple : 192.168.1.60" : "Il manque l'adresse. Par exemple : 192.168.1.50");
            if (host_) host_->setFocus();
            return;
        }
        if (!relay || !form_.relay.enabled) { accept(); return; }
        // The relay is asked for its cameras before anything is kept.
        note_->setText("Connexion au relais…");
        for (QWidget* w : std::initializer_list<QWidget*>{ok_, back_, host_, port_, user_, pass_, used_}) if (w) w->setEnabled(false);
        answer_ = AskRelayLater(form_.relay);
        poll_.start(50);
    }

    void OnRelay(const RelayAnswer& a) {
        QString problem;
        switch (a.result) {
        case RelayAnswer::Ok:
            form_.cameras = a.cameras;
            form_.answered = true;
            accept();
            return;
        case RelayAnswer::Refused: problem = "Le relais refuse cet identifiant ou ce mot de passe. Ce sont ceux choisis sur le relais, pas ceux d'une caméra."; break;
        case RelayAnswer::Absent: problem = "Le relais ne répond pas à cette adresse. Vérifie l'adresse et le port, et que l'ordinateur du relais est allumé."; break;
        case RelayAnswer::TooOld: problem = "Le relais répond, mais sa version est trop ancienne pour donner ses caméras : il faut le mettre à jour."; break;
        default: problem = "Le relais n'a pas répondu comme prévu. Réessaie dans un instant."; break;
        }
        // Already in the application: its settings may be changed while it is off.
        if (!form_.isNew && a.result != RelayAnswer::Refused) {
            if (QMessageBox::question(this, APP_NAME, problem + "\n\nEnregistrer quand même ?", QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes) {
                accept();
                return;
            }
        } else {
            QMessageBox::warning(this, APP_NAME, problem);
        }
        Build();
        (a.result == RelayAnswer::Refused ? pass_ : host_)->setFocus();
    }

    static constexpr int kWidth = 420;

    SourceForm& form_;
    const bool canGoBack_;
    bool shown_[16] = {};
    IpCamKind kind_ = IpCamKind::Tapo;
    QString link_;                     // of the stream, as typed
    QVBoxLayout *root_ = nullptr, *box_ = nullptr;
    QFormLayout* rows_ = nullptr;
    QWidget* page_ = nullptr;
    // The fields of the page shown, nullptr for those it does not have.
    QLineEdit *name_ = nullptr, *host_ = nullptr, *user_ = nullptr, *pass_ = nullptr, *path_ = nullptr, *linkEdit_ = nullptr;
    QSpinBox *port_ = nullptr, *channels_ = nullptr;
    QComboBox* kindBox_ = nullptr;
    QCheckBox *low_ = nullptr, *visible_ = nullptr, *used_ = nullptr;
    QLabel* note_ = nullptr;
    QPushButton *ok_ = nullptr, *back_ = nullptr;
    std::future<RelayAnswer> answer_;
    QTimer poll_;
};

// ---------------------------------------------------------------- the list

class Manager : public QDialog {
public:
    Manager(QWidget* parent, const CameraActions& actions) : QDialog(parent), do_(actions) {
        setWindowTitle("Gestion des caméras");
        auto* root = new QVBoxLayout(this);
        list_ = new QTreeWidget;
        list_->setColumnCount(2);
        list_->setHeaderHidden(true);
        list_->setRootIsDecorated(false);
        list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
        list_->setTextElideMode(Qt::ElideRight);
        list_->header()->setStretchLastSection(true);
        list_->setMinimumSize(620, 330);
        list_->setColumnWidth(0, 270);
        root->addWidget(list_);
        empty_ = new QLabel("Aucune caméra pour l'instant.\nClique sur « Ajouter » pour commencer.", list_);
        empty_->setAlignment(Qt::AlignCenter);
        empty_->setEnabled(false);
        auto* inside = new QVBoxLayout(list_);
        inside->addWidget(empty_);
        auto* buttons = new QHBoxLayout;
        root->addLayout(buttons);
        auto button = [&](const QString& text, auto action) {
            auto* b = new QPushButton(text);
            b->setAutoDefault(false);
            connect(b, &QPushButton::clicked, this, [this, action] { action(); Fill(); });
            buttons->addWidget(b);
            return b;
        };
        add_ = button("Ajouter…", [this] { do_.add(this); });
        edit_ = button("Éditer…", [this] { Edit(); });
        remove_ = button("Supprimer", [this] { Remove(); });
        rename_ = button("Renommer…", [this] { Rename(); });
        hide_ = button("Cacher", [this] { if (const auto s = Selected(); HasCameras(s)) do_.hide(s, AnyShown(s)); });
        auto* last = new QHBoxLayout;
        root->addSpacing(6);
        root->addLayout(last);
        last->addStretch();
        auto* close = new QPushButton("Fermer");
        close->setAutoDefault(false);
        connect(close, &QPushButton::clicked, this, &QDialog::reject);
        last->addWidget(close);
        connect(list_, &QTreeWidget::itemSelectionChanged, this, [this] { Buttons(); });
        connect(list_, &QTreeWidget::itemDoubleClicked, this, [this] { Edit(); Fill(); });
        connect(new QShortcut(Qt::Key_Delete, list_, nullptr, nullptr, Qt::WidgetShortcut), &QShortcut::activated, this, [this] { Remove(); Fill(); });
        connect(new QShortcut(Qt::Key_F2, list_, nullptr, nullptr, Qt::WidgetShortcut), &QShortcut::activated, this, [this] { Rename(); Fill(); });
        connect(&refresh_, &QTimer::timeout, this, [this] { if (!(do_.rows() == rows_)) Fill(); });   // the title of a new stream comes a little later
        refresh_.start(1000);
        Fill();
        (rows_.empty() ? static_cast<QWidget*>(add_) : list_)->setFocus();
    }

private:
    std::vector<int> Selected() const {
        std::vector<int> v;
        for (int i = 0; i < list_->topLevelItemCount(); i++) if (list_->topLevelItem(i)->isSelected()) v.push_back(rows_[size_t(i)].id);
        return v;
    }
    static bool HasCameras(const std::vector<int>& s) { return !s.empty() && s.back() != kRelayRow; }   // the relay is the last line
    bool AnyShown(const std::vector<int>& ids) const {
        return std::any_of(rows_.begin(), rows_.end(), [&](const CameraRow& r) { return !r.hidden && std::find(ids.begin(), ids.end(), r.id) != ids.end(); });
    }

    void Edit() { if (const auto s = Selected(); s.size() == 1) do_.settings(this, s[0]); }
    void Remove() { if (const auto s = Selected(); !s.empty()) do_.remove(this, s); }
    void Rename() { if (const auto s = Selected(); s.size() == 1 && HasCameras(s)) do_.rename(this, s[0]); }

    // The list again, with the same lines selected.
    void Fill() {
        const std::vector<int> selected = Selected();
        rows_ = do_.rows();
        {
            const QSignalBlocker quiet(list_);
            list_->clear();
            QTreeWidgetItem* current = nullptr;
            for (const CameraRow& r : rows_) {
                auto* item = new QTreeWidgetItem(list_, {r.name + (r.hidden ? " (cachée)" : ""), r.origin});
                item->setToolTip(0, r.name);
                item->setSizeHint(0, QSize(0, list_->fontMetrics().height() * 3 / 2));
                if (r.hidden) for (int c : {0, 1}) item->setForeground(c, palette().brush(QPalette::Disabled, QPalette::Text));
                if (std::find(selected.begin(), selected.end(), r.id) == selected.end()) continue;
                item->setSelected(true);
                if (!current) current = item;
            }
            if (current) list_->setCurrentItem(current, 0, QItemSelectionModel::NoUpdate);
        }
        empty_->setVisible(rows_.empty());
        Buttons();
    }

    void Buttons() {
        const std::vector<int> s = Selected();
        hide_->setText(HasCameras(s) && !AnyShown(s) ? "Afficher" : "Cacher");
        edit_->setEnabled(s.size() == 1);
        remove_->setEnabled(!s.empty());
        rename_->setEnabled(s.size() == 1 && HasCameras(s));
        hide_->setEnabled(HasCameras(s));
    }

    const CameraActions& do_;
    std::vector<CameraRow> rows_;
    QTreeWidget* list_ = nullptr;
    QLabel* empty_ = nullptr;
    QPushButton *add_ = nullptr, *edit_ = nullptr, *remove_ = nullptr, *rename_ = nullptr, *hide_ = nullptr;
    QTimer refresh_;
};

}  // namespace

bool ShowSourceDialog(QWidget* parent, SourceForm& form) { return SourceDialog(parent, form).exec() == QDialog::Accepted; }
void ShowCameraManager(QWidget* parent, const CameraActions& actions) { Manager(parent, actions).exec(); }

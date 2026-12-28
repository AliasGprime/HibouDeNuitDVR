#include "stream_view.h"
#include "util.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QLibrary>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTimer>
#include <QWidget>

namespace {

// Loads the player library carried by the program; null when Qt WebEngine is not installed.
CreateStreamPlayer PlayerFactory() {
    static CreateStreamPlayer create = nullptr;
    static bool tried = false;
    if (tried) return create;
    tried = true;
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/" APP_NAME;
    QDir().mkpath(dir);
    QFile in(":/player.so");
    QTemporaryFile file(dir + "/player-XXXXXX.so");   // needed only while it is being loaded
    if (!in.open(QIODevice::ReadOnly) || !file.open()) return nullptr;
    const QByteArray data = in.readAll();
    if (file.write(data) != data.size() || !file.flush()) return nullptr;
    file.close();
    QLibrary lib(file.fileName());
    create = reinterpret_cast<CreateStreamPlayer>(lib.resolve(CREATE_STREAM_PLAYER));
    if (!create) DebugLog("lecteur video : %s", qPrintable(lib.errorString()));
    return create;
}

QString MissingText() {
    const char* command = QFile::exists("/usr/bin/pacman") ? "sudo pacman -S qt6-webengine"
                        : QFile::exists("/usr/bin/apt-get") ? "sudo apt install libqt6webenginewidgets6"
                        : QFile::exists("/usr/bin/dnf") ? "sudo dnf install qt6-qtwebengine"
                        : QFile::exists("/usr/bin/zypper") ? "sudo zypper install libQt6WebEngineWidgets6" : nullptr;
    return QString("Pour lire YouTube, il manque Qt WebEngine.\n") +
           (command ? QString("Dans un terminal : ") + command : QString("Installe le paquet Qt 6 WebEngine de ta distribution")) +
           "\npuis relance l'application.";
}

QString ErrorText(int code) {
    switch (code) {
    case 0: return "YouTube est injoignable — nouvelle tentative…";
    case 2: return "Lien YouTube invalide";
    case 100: return "Vidéo introuvable ou privée";
    case 101: case 150: return "Vidéo introuvable, ou que son propriétaire ne permet pas de lire hors de YouTube";
    default: return "Erreur YouTube " + QString::number(code) + " — nouvelle tentative…";
    }
}

}  // namespace

StreamViews::~StreamViews() = default;

void StreamViews::Show(const std::vector<Place>& places) {
    for (auto it = views_.begin(); it != views_.end();) {
        bool keep = false;
        for (const auto& p : places) keep = keep || (p.channel == it->first && p.video == it->second->place.video);
        it = keep ? std::next(it) : views_.erase(it);
    }
    for (const auto& p : places) {
        auto& v = views_[p.channel];
        if (!v) {
            v = std::make_unique<View>();
            v->place = p;
            Open(*v);
        }
        v->place = p;
        Apply(*v);
    }
}

void StreamViews::Open(View& v) {
    CreateStreamPlayer create = PlayerFactory();
    if (!create) { v.status = MissingText(); return; }
    const int channel = v.place.channel;
    // The page speaks from inside WebEngine: answered later, when the view may already be another one.
    auto self = std::make_shared<StreamPlayer*>(nullptr);
    v.player.reset(create(parent_, [this, channel, self](const QString& m) {
        QMetaObject::invokeMethod(parent_, [this, channel, self, m] { OnMessage(channel, *self, m); }, Qt::QueuedConnection);
    }));
    *self = v.player.get();
    Load(v);
}

void StreamViews::Load(View& v) {
    v.ready = v.failed = false;
    v.zoom.clear();
    v.status = "Chargement…";
    QFile file(":/youtube.html");
    if (!file.open(QIODevice::ReadOnly)) return;
    QByteArray page = file.readAll();
    page.replace("'%VIDEO%'", "'" + QByteArray::fromStdString(std::string(v.place.video.begin(), v.place.video.end())) + "'");
    v.player->Load(page);
}

void StreamViews::Apply(View& v) {
    if (!v.player) return;
    QWidget* w = v.player->Widget();
    if (!w) return;
    if (w->geometry() != v.place.rect) w->setGeometry(v.place.rect);
    const bool show = v.place.active && !v.failed;   // our own message instead of the player's
    if (w->isVisibleTo(parent_) != show) w->setVisible(show);
    if (!v.ready) return;
    const QString zoom = QString("view(%1, %2, %3)").arg(v.place.scale, 0, 'f', 4).arg(v.place.x, 0, 'f', 5).arg(v.place.y, 0, 'f', 5);
    if (v.zoom == zoom) return;
    v.zoom = zoom;
    v.player->Run(zoom);
}

void StreamViews::OnMessage(int channel, const StreamPlayer* from, const QString& m) {
    auto it = views_.find(channel);
    if (it == views_.end() || it->second->player.get() != from) return;
    View& v = *it->second;
    DebugLog("stream %d : %s", channel - 200, qPrintable(m.left(120)));
    if (m == "ready") {
        v.ready = true;
        v.status.clear();
    } else if (m == "reload") {
        Load(v);
    } else if (m == "gone") {
        v.ready = false;
        v.failed = true;
        v.status = "Le lecteur vidéo s'est arrêté — nouvelle tentative…";
        QTimer::singleShot(3000, v.player->Widget(), [this, channel, from] { OnMessage(channel, from, "reload"); });
    } else if (m.startsWith("title:")) {
        static const QRegularExpression control("[\\x00-\\x1F]");
        v.title = m.mid(6).replace(control, " ").trimmed().left(200);
    } else if (m.startsWith("error:")) {
        v.ready = false;
        v.failed = true;
        v.status = ErrorText(m.mid(6).toInt());
    }
    Apply(v);
    changed_();
}

QString StreamViews::Status(int channel) const {
    auto it = views_.find(channel);
    return it == views_.end() ? QString() : it->second->status;
}

QString StreamViews::Title(int channel) const {
    auto it = views_.find(channel);
    return it == views_.end() ? QString() : it->second->title;
}

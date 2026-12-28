#include "stream_view.h"
#include "streams.h"
#include "util.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QLibrary>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryFile>
#include <QTimer>
#include <QWidget>

namespace {

// Loads the player library carried by the program; null when Qt WebEngine is not installed.
CreateStreamPlayer PlayerFactory() {
    static CreateStreamPlayer create = nullptr;
    if (create) return create;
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

// The command that installs Qt WebEngine on this distribution; empty when it is not known.
QStringList InstallCommand() {
    if (QFile::exists("/usr/bin/pacman")) return {"/usr/bin/pacman", "-S", "--needed", "--noconfirm", "qt6-webengine"};
    if (QFile::exists("/usr/bin/apt-get")) return {"/usr/bin/apt-get", "install", "-y", "libqt6webenginewidgets6"};
    if (QFile::exists("/usr/bin/dnf")) return {"/usr/bin/dnf", "install", "-y", "qt6-qtwebengine"};
    if (QFile::exists("/usr/bin/zypper")) return {"/usr/bin/zypper", "--non-interactive", "install", "libQt6WebEngineWidgets6"};
    return {};
}

QString MissingText() {
    const QString text = "Pour lire les streams, il manque Qt WebEngine.\n";
    const QStringList command = InstallCommand();
    if (command.isEmpty()) return text + "Installe le paquet Qt 6 WebEngine de ta distribution, puis relance l'application.";
    if (QStandardPaths::findExecutable("pkexec").isEmpty()) return text + "Dans un terminal : sudo " + command.join(' ') + "\npuis relance l'application.";
    return text + "Clique ici pour l'installer.";
}

QString ErrorText(int code) {
    switch (code) {
    case 0: return "Le site du stream est injoignable — nouvelle tentative…";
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
    if (!create) { missing_ = true; v.status = MissingText(); return; }
    missing_ = false;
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
    QFile file(IsAngelcam(v.place.video) ? ":/angelcam.html" : ":/youtube.html");
    if (!file.open(QIODevice::ReadOnly)) return;
    QByteArray page = file.readAll();
    page.replace("'%VIDEO%'", "'" + QByteArray::fromStdString(std::string(v.place.video.begin(), v.place.video.end())) + "'");
    v.player->Load(page);
}

void StreamViews::Apply(View& v) {
    if (!v.player) return;
    QWidget* w = v.player->Widget();
    if (!w) return;
    // Out of the window rather than hidden: a hidden page pauses.
    const QRect r = v.place.covered ? v.place.rect.translated(-v.place.rect.right() - 100, 0) : v.place.rect;
    if (w->geometry() != r) w->setGeometry(r);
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

bool StreamViews::CanInstall() const {
    return missing_ && !installing_ && !InstallCommand().isEmpty() && !QStandardPaths::findExecutable("pkexec").isEmpty();
}

void StreamViews::Install(std::function<void(const QString&)> done) {
    installing_ = true;
    for (auto& v : views_) v.second->status = "Installation du lecteur vidéo…\nCela peut prendre quelques minutes.";
    // No parent and a file for the output: closing the application must not disturb the package manager.
    auto* process = new QProcess;
    const QString log = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/" APP_NAME "/installation.log";
    process->setStandardInputFile(QProcess::nullDevice());
    process->setProcessChannelMode(QProcess::MergedChannels);
    process->setStandardOutputFile(log);
    auto finish = [this, process, log, done](bool started, int code) {
        process->deleteLater();
        installing_ = false;
        views_.clear();                  // opened again by changed_()
        QString error;
        // 126: password window closed; 127: refused, or no such window on this desktop.
        if (!started || code == 127) error = "Ton système n'a pas donné l'autorisation d'installer.";
        else if (code != 0 && code != 126) {
            QFile f(log);
            if (f.open(QIODevice::ReadOnly)) error = QString::fromUtf8(f.readAll()).trimmed().right(500);
            if (error.isEmpty()) error = "Code " + QString::number(code);
        }
        changed_();
        if (error.isEmpty() && code == 0 && missing_) error = "Le paquet est installé, mais le lecteur ne démarre pas. Relance l'application.";
        done(error);
    };
    QObject::connect(process, &QProcess::finished, parent_, [finish](int code, QProcess::ExitStatus s) { finish(true, s == QProcess::NormalExit ? code : -1); });
    QObject::connect(process, &QProcess::errorOccurred, parent_, [finish](QProcess::ProcessError e) { if (e == QProcess::FailedToStart) finish(false, 0); });
    process->start(QStandardPaths::findExecutable("pkexec"), InstallCommand());
}

QString StreamViews::Status(int channel) const {
    auto it = views_.find(channel);
    return it == views_.end() ? QString() : it->second->status;
}

QString StreamViews::Title(int channel) const {
    auto it = views_.find(channel);
    return it == views_.end() ? QString() : it->second->title;
}

#include "desktop.h"
#include "settings.h"
#include "util.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTextStream>

#include <cstdio>

namespace {

QString ExePath() { return QFileInfo("/proc/self/exe").canonicalFilePath(); }

QString DataHome() { return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation); }
QString DesktopFile() { return DataHome() + "/applications/" + kDesktopId + ".desktop"; }
QString IconFile() { return DataHome() + "/icons/hicolor/256x256/apps/" + kDesktopId + ".png"; }

// Desktop Entry spec: an Exec argument with spaces is quoted, and \ " ` $ are escaped inside quotes.
QString QuoteExec(const QString& path) {
    QString q;
    for (QChar c : path) {
        if (c == '\\' || c == '"' || c == '`' || c == '$') q += "\\\\";  // \ itself is escaped once more in a string value
        q += c;
    }
    return "\"" + q + "\"";
}

void Refresh() {
    // Optional helper (most menus notice the change by themselves); silent, and fine if missing.
    QProcess p;
    p.setStandardOutputFile(QProcess::nullDevice());
    p.setStandardErrorFile(QProcess::nullDevice());
    p.start("update-desktop-database", {DataHome() + "/applications"});
    p.waitForFinished(5000);
}

}  // namespace

bool InstallDesktopEntry() {
    QString exe = ExePath();
    QDir().mkpath(QFileInfo(IconFile()).absolutePath());
    QDir().mkpath(QFileInfo(DesktopFile()).absolutePath());

    QFile::remove(IconFile());
    if (!QFile::copy(":/hiboudenuitdvr.png", IconFile())) {
        std::fprintf(stderr, "Impossible d'écrire l'icône %s\n", qPrintable(IconFile()));
        return false;
    }
    QFile::setPermissions(IconFile(), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther);

    QFile f(DesktopFile());
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        std::fprintf(stderr, "Impossible d'écrire %s\n", qPrintable(DesktopFile()));
        return false;
    }
    QTextStream out(&f);
    out << "[Desktop Entry]\n"
           "Type=Application\n"
           "Name=HibouDeNuitDVR\n"
           "GenericName=Visionneuse de caméras\n"
           "Comment=Caméras du DVR Swann en direct\n"
           "Exec=" << QuoteExec(exe) << "\n"
           "Icon=" << kDesktopId << "\n"
           "Terminal=false\n"
           "Categories=AudioVideo;Video;Player;\n"
           "Keywords=dvr;caméra;camera;surveillance;swann;\n"
           "StartupWMClass=" << kDesktopId << "\n"
           "StartupNotify=true\n";
    out.flush();
    f.close();
    Refresh();
    std::printf("Menu des applications : %s\nIcône : %s\n", qPrintable(DesktopFile()), qPrintable(IconFile()));
    return true;
}

bool Uninstall() {
    QString exe = ExePath();
    bool ok = true;
    for (const QString& p : {DesktopFile(), IconFile()})
        if (QFile::exists(p) && !QFile::remove(p)) { std::fprintf(stderr, "Impossible de supprimer %s\n", qPrintable(p)); ok = false; }
    Refresh();
    if (!QFile::remove(exe)) { std::fprintf(stderr, "Impossible de supprimer %s\n", qPrintable(exe)); ok = false; }
    if (ok) {
        std::printf("HibouDeNuitDVR est désinstallé.\nTes réglages restent dans %s (supprime ce dossier si tu n'en veux plus).\n",
                    qPrintable(QFileInfo(SettingsPath()).absolutePath()));
    }
    return ok;
}

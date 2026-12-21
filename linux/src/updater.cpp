#include "updater.h"
#include "util.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QVector>

#include <cstdio>

namespace {

const char* kApi = "https://api.github.com/repos/AliasGprime/HibouDeNuitDVR/releases/latest";

QNetworkReply* Get(QNetworkAccessManager* net, const QString& url) {
    QNetworkRequest req{QUrl(url)};
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setHeader(QNetworkRequest::UserAgentHeader, APP_NAME "/" APP_VERSION);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(60000);
    return net->get(req);
}

QString ErrorText(QNetworkReply* r) {
    int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 404) return "aucune version publiée";
    if (status > 0) return "réponse HTTP " + QString::number(status);
    return "pas de connexion à GitHub (" + r->errorString() + ")";
}

QVector<int> VersionParts(const QString& v) {
    QVector<int> parts;
    QString cur;
    for (QChar c : v) {
        if (c.isDigit()) cur += c;
        else if (c == '.') { parts.push_back(cur.toInt()); cur.clear(); }
        else if (!parts.isEmpty() || !cur.isEmpty()) break;  // stop at suffixes like "-beta"
    }
    if (!cur.isEmpty()) parts.push_back(cur.toInt());
    while (parts.size() < 3) parts.push_back(0);
    return parts;
}

}  // namespace

int CompareVersions(const QString& a, const QString& b) {
    auto pa = VersionParts(a), pb = VersionParts(b);
    for (int i = 0; i < 3; i++) if (pa[i] != pb[i]) return pa[i] < pb[i] ? -1 : 1;
    return 0;
}

void CheckForUpdate(QNetworkAccessManager* net, std::function<void(const UpdateInfo&)> done) {
    QString api = kApi;
#ifdef HIBOU_TEST_UPDATES
    // Test builds only: read the release description from a local server.
    if (qEnvironmentVariableIsSet("HIBOU_UPDATE_API")) api = qEnvironmentVariable("HIBOU_UPDATE_API");
#endif
    QNetworkReply* r = Get(net, api);
    QObject::connect(r, &QNetworkReply::finished, r, [r, done] {
        r->deleteLater();
        UpdateInfo info;
        if (r->error() != QNetworkReply::NoError) { info.error = ErrorText(r); done(info); return; }
        QJsonObject rel = QJsonDocument::fromJson(r->readAll()).object();
        QString tag = rel.value("tag_name").toString();
        if (tag.isEmpty()) { info.error = "réponse de GitHub illisible"; done(info); return; }
        info.ok = true;
        info.version = tag.startsWith('v', Qt::CaseInsensitive) ? tag.mid(1) : tag;
        for (const QJsonValue& a : rel.value("assets").toArray()) {
            QJsonObject asset = a.toObject();
            if (asset.value("name").toString() != kLinuxAssetName) continue;
            info.url = asset.value("browser_download_url").toString();
            QString digest = asset.value("digest").toString();
            if (digest.startsWith("sha256:")) info.sha256 = digest.mid(7).toLower();
        }
        // A release without a Linux build is not offered.
        info.available = !info.url.isEmpty() && CompareVersions(info.version, APP_VERSION) > 0;
        done(info);
    });
}

void InstallUpdate(QNetworkAccessManager* net, const UpdateInfo& info,
                   std::function<void(const QString&, const QString&)> done) {
    QNetworkReply* r = Get(net, info.url);
    QString sha = info.sha256;
    QObject::connect(r, &QNetworkReply::finished, r, [r, sha, done] {
        r->deleteLater();
        if (r->error() != QNetworkReply::NoError) { done({}, ErrorText(r)); return; }
        QByteArray data = r->readAll();
        if (data.size() < 64 * 1024 || !data.startsWith("\x7f" "ELF")) { done({}, "fichier reçu invalide"); return; }
        if (!sha.isEmpty() && QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex() != sha.toLatin1()) {
            done({}, "empreinte SHA-256 incorrecte");
            return;
        }
        QString exe = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
        QString fresh = exe + ".new";
        QFile f(fresh);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            done({}, "impossible d'écrire dans " + QFileInfo(exe).absolutePath());
            return;
        }
        bool wrote = f.write(data) == data.size();
        f.close();
        f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadGroup | QFile::ExeGroup |
                         QFile::ReadOther | QFile::ExeOther);
        // rename() replaces the running program atomically; this process keeps the old one open.
        if (!wrote || std::rename(QFile::encodeName(fresh).constData(), QFile::encodeName(exe).constData()) != 0) {
            QFile::remove(fresh);
            done({}, "impossible de remplacer " + exe);
            return;
        }
        done(exe, {});
    });
}

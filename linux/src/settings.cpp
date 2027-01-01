#include "settings.h"
#include "util.h"

#include <QDir>
#include <QFile>
#include <QSettings>
#include <QStandardPaths>
#include <QStringList>
#include <algorithm>

namespace {

QString Str(const std::string& s) { return QString::fromStdString(s); }
std::string Std(const QString& s) { return s.toStdString(); }

// Base64 with a fixed prefix: keeps the password from being read at a glance, nothing more.
QString Encode(const std::string& plain) {
    if (plain.empty()) return {};
    return "b64:" + QString::fromLatin1(QByteArray::fromStdString(plain).toBase64());
}

std::string Decode(const QString& stored) {
    if (stored.startsWith("b64:")) return QByteArray::fromBase64(stored.mid(4).toLatin1()).toStdString();
    return Std(stored);
}

// First camera: "CameraIP"; the others have their number behind (CameraIP2…).
QString IpSection(int slot) { return slot ? "CameraIP" + QString::number(slot + 1) : QString("CameraIP"); }

// "1,3": QSettings may also read it back as a list.
QStringList Items(const QVariant& v) {
    return v.typeId() == QMetaType::QStringList ? v.toStringList() : v.toString().split(',', Qt::SkipEmptyParts);
}

}  // namespace

QString SettingsPath() {
    QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/" APP_NAME;
    return dir + "/" APP_NAME ".ini";
}

AppSettings LoadSettings() {
    QSettings q(SettingsPath(), QSettings::IniFormat);
    AppSettings s;
    q.beginGroup("DVR");
    const bool dvr = q.value("Configured", 0).toInt() != 0;
    s.dvr.host = Std(q.value("Host", Str(s.dvr.host)).toString());
    s.dvr.port = q.value("Port", 9000).toInt();
    if (s.dvr.port <= 0 || s.dvr.port > 65535) s.dvr.port = 9000;
    s.dvr.user = Std(q.value("User", "admin").toString());
    s.dvr.password = Decode(q.value("Password", "").toString());
    s.dvr.channels = dvr ? std::clamp(q.value("Channels", 8).toInt(), 0, 16) : 0;
    s.dvrFromRelay = q.value("FromRelay", 0).toInt() != 0;
    for (const QString& item : Items(q.value("Disabled", ""))) {
        bool ok = false;
        int ch = item.trimmed().toInt(&ok);
        if (ok) s.dvr.disabled.insert(ch);
    }
    for (const QString& item : Items(q.value("Removed", ""))) {
        bool ok = false;
        int ch = item.trimmed().toInt(&ok);
        if (ok && s.dvr.disabled.count(ch)) s.dvrRemoved.insert(ch);
    }
    q.endGroup();

    q.beginGroup("Application");
    s.checkUpdates = q.value("CheckUpdates", 1).toInt() != 0;
    s.skippedVersion = q.value("SkippedVersion", "").toString();
    s.geometry = QByteArray::fromBase64(q.value("Geometry", "").toString().toLatin1());
    s.hideText = q.value("HideText", 0).toInt() != 0;
    s.formats = ParsePictureFormats(Std(q.value("PictureFormats", "").toString()));
    s.turns = ParsePictureFormats(Std(q.value("PictureTurns", "").toString()), kPictureTurns);
    s.lights = ParsePictureFormats(Std(q.value("PictureLight", "").toString()), 102);
    s.zooms = ParseViewZooms(Std(q.value("PictureZooms", "").toString()));
    s.focusDoubleClick = q.value("FocusDoubleClick", 0).toInt() != 0;
    q.endGroup();

    q.beginGroup("Performances");
    s.perf.enabled = q.value("Enabled", 0).toInt() != 0;
    s.perf.items = q.value("Items", kPerfDefaultItems).toUInt();
    s.perf.order = ParsePerfOrder(Std(Items(q.value("Order", "")).join(',')));
    s.perf.background = q.value("Background", 0).toUInt() & 0xFFFFFF;
    s.perf.bars = q.value("Bars", 1).toInt() != 0;
    q.endGroup();

    for (int slot = 0; slot < kMaxIpCameras; slot++) {
        q.beginGroup(IpSection(slot));
        IpCamConfig c;
        c.channel = kIpCamera + slot;
        c.host = Std(q.value("Host", "").toString());
        c.name = Std(q.value("Name", "").toString());
        c.enabled = q.value("Enabled", 0).toInt() != 0;
        c.port = q.value("Port", 554).toInt();
        if (c.port <= 0 || c.port > 65535) c.port = 554;
        c.user = Std(q.value("User", "admin").toString());
        c.password = Decode(q.value("Password", "").toString());
        c.fromRelay = q.value("FromRelay", 0).toInt() != 0;
        c.lowRes = q.value("LowRes", 0).toInt() != 0;
        c.path = Std(q.value("Path", "").toString());
        c.lens = std::clamp(q.value("Lens", 0).toInt(), 0, 2);
        if (slot == 0) s.ptzSpeed = std::clamp(q.value("Speed", 2).toInt(), 0, 2);
        q.endGroup();
        if (!c.host.empty()) s.ipCams.push_back(c);
    }

    q.beginGroup("MonDVR");
    s.relay.enabled = q.value("Enabled", 0).toInt() != 0;
    s.relay.host = Std(q.value("Host", "").toString());
    s.relay.port = q.value("Port", 8554).toInt();
    if (s.relay.port <= 0 || s.relay.port > 65535) s.relay.port = 8554;
    s.relay.user = Std(q.value("User", "").toString());
    s.relay.password = Decode(q.value("Password", "").toString());
    for (const QString& host : Items(q.value("Removed", ""))) s.relayRemoved.insert(Std(host.trimmed()));
    q.endGroup();

    q.beginGroup("NomsDVR");           // C1=…: names of the cameras of the Swann DVR
    for (int ch = 0; ch < s.dvr.channels; ch++)
        if (const QString name = q.value("C" + QString::number(ch + 1), "").toString(); !name.isEmpty()) s.dvrNames[ch] = Std(name);
    q.endGroup();

    // Streams: "slot|video id|title".
    q.beginGroup("Streams");
    const int streams = std::min(q.value("Count", 0).toInt(), kMaxStreams);
    for (int i = 0; i < streams; i++) {
        const QString line = q.value("S" + QString::number(i), "").toString();
        bool ok = false;
        StreamConfig c;
        c.channel = kStreamBase + line.section('|', 0, 0).toInt(&ok);
        c.video = line.section('|', 1, 1).toStdWString();
        c.title = line.section('|', 2).toStdWString();
        c.name = q.value("N" + QString::number(i), "").toString().toStdWString();
        c.hidden = q.value("H" + QString::number(i), 0).toInt() != 0;
        const bool known = std::any_of(s.streams.begin(), s.streams.end(), [&](const StreamConfig& o) { return o.channel == c.channel; });
        if (ok && IsStream(c.channel) && IsStreamId(c.video) && !known) s.streams.push_back(c);
    }
    q.endGroup();

    // Camera layouts.
    std::vector<int> enabled = PlacedChannels(s);
    q.beginGroup("Layouts");
    int count = q.value("Count", 0).toInt();
    for (int i = 0; i < count && i < 64; i++) {
        CameraLayout l;
        if (CameraLayout::Parse(q.value("L" + QString::number(i), "").toString().toStdWString(), l)) {
            l.Prune(enabled);
            if (!s.perf.enabled) l.Remove(kPerfWidget);
            s.layouts.layouts.push_back(l);
        }
    }
    if (s.layouts.layouts.empty()) {
        s.layouts = LayoutSet::Defaults(enabled);
    } else {
        int n = int(s.layouts.layouts.size());
        auto idx = [&](const char* key, int def) { int v = q.value(key, def).toInt(); return v < n ? v : def; };
        s.layouts.current = std::max(0, idx("Current", 0));
        s.layouts.lastLandscape = idx("LastLandscape", -1);
        s.layouts.lastPortrait = idx("LastPortrait", -1);
    }
    q.endGroup();
    return s;
}

void SaveSettings(const AppSettings& s) {
    QString path = SettingsPath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    if (!QFile::exists(path)) {
        // Created private before anything is written to it (QSettings keeps the permissions).
        QFile f(path);
        if (f.open(QIODevice::WriteOnly)) f.close();
    }
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    {
        QSettings q(path, QSettings::IniFormat);
        q.beginGroup("DVR");
        q.setValue("Configured", s.dvr.channels > 0 ? 1 : 0);
        q.setValue("Host", Str(s.dvr.host));
        q.setValue("Port", s.dvr.port);
        q.setValue("User", Str(s.dvr.user));
        q.setValue("Password", Encode(s.dvr.password));
        q.setValue("Channels", s.dvr.channels);
        QStringList dis;
        for (int ch : s.dvr.disabled) if (ch < s.dvr.channels) dis << QString::number(ch);
        q.setValue("Disabled", dis.join(','));
        q.setValue("FromRelay", s.dvrFromRelay ? 1 : 0);
        QStringList gone;
        for (int ch : s.dvrRemoved) gone << QString::number(ch);
        q.setValue("Removed", gone.join(','));
        q.endGroup();

        q.beginGroup("Application");
        q.setValue("CheckUpdates", s.checkUpdates ? 1 : 0);
        q.setValue("SkippedVersion", s.skippedVersion);
        q.setValue("Geometry", QString::fromLatin1(s.geometry.toBase64()));
        q.setValue("HideText", s.hideText ? 1 : 0);
        q.setValue("PictureFormats", Str(PictureFormatsText(s.formats)));
        q.setValue("PictureTurns", Str(PictureFormatsText(s.turns)));
        q.setValue("PictureLight", Str(PictureFormatsText(s.lights)));
        q.setValue("PictureZooms", Str(ViewZoomsText(s.zooms)));
        q.setValue("FocusDoubleClick", s.focusDoubleClick ? 1 : 0);
        q.endGroup();

        q.beginGroup("Performances");
        q.setValue("Enabled", s.perf.enabled ? 1 : 0);
        q.setValue("Items", s.perf.items);
        q.setValue("Order", Str(PerfOrderText(s.perf.order)));
        q.setValue("Background", s.perf.background);
        q.setValue("Bars", s.perf.bars ? 1 : 0);
        q.endGroup();

        for (int slot = 0; slot < kMaxIpCameras; slot++) {
            const IpCamConfig* c = FindIpCam(s, kIpCamera + slot);
            q.remove(IpSection(slot));
            q.beginGroup(IpSection(slot));
            if (c) {
                q.setValue("Name", Str(c->name));
                q.setValue("Enabled", c->enabled ? 1 : 0);
                q.setValue("Host", Str(c->host));
                q.setValue("Port", c->port);
                q.setValue("User", Str(c->user));
                q.setValue("Password", Encode(c->password));
                q.setValue("FromRelay", c->fromRelay ? 1 : 0);
                q.setValue("LowRes", c->lowRes ? 1 : 0);
                q.setValue("Path", Str(c->path));
                q.setValue("Lens", c->lens);
            }
            if (slot == 0) q.setValue("Speed", s.ptzSpeed);
            q.endGroup();
        }

        q.beginGroup("MonDVR");
        q.setValue("Enabled", s.relay.enabled ? 1 : 0);
        q.setValue("Host", Str(s.relay.host));
        q.setValue("Port", s.relay.port);
        q.setValue("User", Str(s.relay.user));
        q.setValue("Password", Encode(s.relay.password));
        QStringList removed;
        for (const auto& host : s.relayRemoved) removed << Str(host);
        q.setValue("Removed", removed.join(','));
        q.endGroup();

        q.remove("NomsDVR");
        q.beginGroup("NomsDVR");
        for (const auto& n : s.dvrNames) q.setValue("C" + QString::number(n.first + 1), Str(n.second));
        q.endGroup();

        q.remove("Streams");
        q.beginGroup("Streams");
        q.setValue("Count", int(s.streams.size()));
        for (size_t i = 0; i < s.streams.size(); i++) {
            q.setValue("S" + QString::number(i), QString::number(s.streams[i].channel - kStreamBase) + "|" +
                       QString::fromStdWString(s.streams[i].video) + "|" + QString::fromStdWString(s.streams[i].title));
            if (!s.streams[i].name.empty()) q.setValue("N" + QString::number(i), QString::fromStdWString(s.streams[i].name));
            if (s.streams[i].hidden) q.setValue("H" + QString::number(i), 1);
        }
        q.endGroup();

        q.remove("Layouts");  // rewrite the whole section
        q.beginGroup("Layouts");
        const auto& ls = s.layouts.layouts;
        q.setValue("Count", int(ls.size()));
        q.setValue("Current", s.layouts.current);
        q.setValue("LastLandscape", s.layouts.lastLandscape);
        q.setValue("LastPortrait", s.layouts.lastPortrait);
        for (size_t i = 0; i < ls.size(); i++) q.setValue("L" + QString::number(i), QString::fromStdWString(ls[i].Serialize()));
        q.endGroup();
        q.sync();
    }
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
}

void UpdateLayouts(const AppSettings& before, AppSettings& edited) {
    edited.layouts.UpdateChannels(PlacedChannels(before), PlacedChannels(edited));
    if (edited.perf.enabled != before.perf.enabled) edited.layouts.EnablePerfWidget(edited.perf.enabled);
}

std::vector<int> PlacedChannels(const AppSettings& s) {
    std::vector<int> v = EnabledChannels(s);
    for (const auto& c : s.streams) if (!c.hidden) v.push_back(c.channel);
    return v;
}

bool IsEmpty(const AppSettings& s) { return s.dvr.channels == 0 && s.ipCams.empty() && s.streams.empty(); }

IpCamConfig* FindIpCam(AppSettings& s, int channel) {
    for (auto& c : s.ipCams) if (c.channel == channel) return &c;
    return nullptr;
}

const IpCamConfig* FindIpCam(const AppSettings& s, int channel) { return FindIpCam(const_cast<AppSettings&>(s), channel); }

std::vector<int> EnabledChannels(const AppSettings& s) {
    std::vector<int> v;
    for (int ch = 0; ch < s.dvr.channels; ch++) if (!s.dvr.disabled.count(ch)) v.push_back(ch);
    for (const auto& c : s.ipCams) if (c.Shown()) v.push_back(c.channel);
    return v;
}

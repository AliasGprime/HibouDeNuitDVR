// HibouDeNuitDVR for Linux: live viewer for the Swann SWDVR-81250H DVR (Qt 6).
// Same behaviour as the Windows app: cameras arranged by a layout (grid, order, large cameras),
// several named layouts chosen automatically for horizontal/vertical windows, on-screen layout
// editor, click (or double-click) a camera for full view, only displayed cameras are requested
// from the DVR, automatic reconnection, update check on GitHub.
#include "camera_dialog.h"
#include "desktop.h"
#include "dvr_client.h"
#include "layout.h"
#include "ptz_client.h"
#include "relayed_dvr.h"
#include "settings.h"
#include "relay_merge.h"
#include "settings_dialog.h"
#include "stream_view.h"
#include "tapo_panel.h"
#include "updater.h"
#include "util.h"
#include "video_channel.h"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QElapsedTimer>
#include <QFontMetricsF>
#include <QImage>
#include <QKeyEvent>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QNetworkAccessManager>
#include <QPainter>
#include <QPainterPath>
#include <QProcess>
#include <QPushButton>
#include <QTimer>
#include <QWidget>

#include <unistd.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

namespace {

QLocalServer* g_server = nullptr;  // single-instance server (closed before an update restarts the app)

// Edit-mode toolbar buttons.
enum ToolId { TB_NONE = 0, TB_LAYOUT, TB_COLS_MINUS, TB_COLS_PLUS, TB_ROWS_MINUS, TB_ROWS_PLUS, TB_ORIENT, TB_RESET, TB_DONE };

struct ToolItem {
    ToolId id;
    QString text;
    QRectF rect;
};

struct Tile {
    std::vector<uint8_t> buf;  // BGRA pixels the image points into
    QImage image;
    uint64_t lastDecoded = 0, lastReceived = 0;
    int fps = 0, rxFps = 0;
    uint64_t lastBytes = 0;
    std::array<uint64_t, 5> bytes = {};   // received in each of the last seconds
    int seconds = 0;
    // Over a few seconds: the whole pictures sent now and then weigh much more than the others.
    int Kbits() const {
        uint64_t sum = 0;
        for (uint64_t b : bytes) sum += b;
        return int(sum * 8 / 1000 / uint64_t(std::clamp(seconds, 1, int(bytes.size()))));
    }
};

constexpr float kHintHeight = 28;

QString W(const std::wstring& s) { return QString::fromStdWString(s); }
std::wstring W(const QString& s) { return s.toStdWString(); }
QString TileName(int ch) {
    return ch == kPerfWidget ? QString("Performances") : "Caméra " + QString::number(ch + 1);
}

// A name typed by the user, for a menu: "&" underlines a letter there and a tab starts the shortcut column.
QString MenuText(QString s) { return s.replace('\t', ' ').replace("&", "&&"); }

const QColor kWhite(255, 255, 255), kGreen(160, 255, 160), kShadow(0, 0, 0, 204), kPanel(0, 0, 0, 171),
    kRed(255, 115, 115), kAccent(92, 168, 255), kGhost(255, 255, 255, 56), kOkFill(77, 217, 102, 89),
    kBadFill(255, 77, 77, 89), kButton(56, 61, 74), kDim(255, 255, 255, 115);

// Drawn above the streams, which are widgets of their own: their messages, the layout editor.
class Overlay : public QWidget {
public:
    Overlay(QWidget* parent, std::function<void(QPainter&)> draw) : QWidget(parent), draw_(std::move(draw)) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setFocusPolicy(Qt::NoFocus);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        draw_(p);
    }

private:
    std::function<void(QPainter&)> draw_;
};

void DrawShadowText(QPainter& p, const QRectF& r, int flags, const QString& s, const QColor& fg);

class Viewer : public QWidget, public DvrClient::Listener {
public:
    Viewer();
    ~Viewer() override { StopStreaming(); }

    void Start();

    // Behind a stream that fills the window, Qt no longer paints the window: the texts above it are asked for too.
    using QWidget::update;
    void update() {
        QWidget::update();
        if (overlay_ && !overlay_->isHidden()) overlay_->update();
    }

    // DvrClient::Listener (network thread)
    void OnState(DvrClient::State state, const std::string& message) override {
        QString m = QString::fromStdString(message);
        QMetaObject::invokeMethod(this, [this, state, m] { OnStateChanged(state, m); }, Qt::QueuedConnection);
    }
    void OnFrame(int channel, std::vector<uint8_t>&& data, bool keyFrame) override {
        if (channel >= 0 && channel < kMaxChannels && channels_[channel]) channels_[channel]->Submit(std::move(data), keyFrame);
    }

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void contextMenuEvent(QContextMenuEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void keyReleaseEvent(QKeyEvent* e) override;
    void focusOutEvent(QFocusEvent* e) override;
    void closeEvent(QCloseEvent* e) override;
    void changeEvent(QEvent* e) override;

private:
    // streaming
    void StartStreaming();
    void StopStreaming();
    void ApplyLayout();
    void OpenSettings();
    void OpenPerfSettings();
    void ManageCameras();              // the window where cameras are added, removed, renamed and set up
    std::vector<CameraRow> CameraRows() const;
    void AddSource(QWidget* over);     // IP camera, Swann DVR, relay or stream
    void RemoveRows(QWidget* over, std::vector<int> ids);
    void RenameCamera(QWidget* over, int channel);
    void OpenIpCam(QWidget* over, int channel);   // its settings
    void OpenSwann(QWidget* over);
    static void SetDvr(AppSettings& edited, const DvrConfig& dvr);
    void OpenRelay(QWidget* over);
    void RefreshRelay();                          // what changed on the relay
    void OnRelayCameras(const RelayAnswer& answer);
    void ApplyStreams(const AppSettings& edited);
    static StreamConfig* FindStream(AppSettings& s, int channel);
    void OpenStream(QWidget* over, int channel);
    void ApplySettings(AppSettings edited);
    void ToggleFocus(int channel);
    PictureSize FitTile(int channel, double w, double h) const;
    bool CanZoomView() const;
    void DragView(QPointF pt);
    bool PtzShown() const { return Ptz() && !editing_; }
    PtzMove PtzAt(QPointF pt) const;   // on-screen button under the mouse
    void NextPtzSpeed();
    void SetLens(PtzMove lens);
    void SaveLens();
    void ZoomViewStep(double factor);  // around the middle
    void PtzHold(PtzMove move);        // turns the IP camera until PtzHold(None)
    bool TapoShown() const { return tapoOpen_ && Tapo() && !editing_; }
    void ShowTapo(bool on);
    TapoState TapoNow() const;
    void SetTapo(const std::string& key, const std::string& value);
    TapoPanel TapoLayout();
    QRectF TapoButton() const;         // opens the panel
    bool TapoPress(QPointF pt);        // false: not on the panel nor on its button
    void TapoDrag(QPointF pt);
    void DrawTapo(QPainter& p);
    void Reopen(int channel);
    void OnStateChanged(DvrClient::State state, const QString& message);
    void OnPicture(int channel);
    void UpdateFps();

    // layouts
    CameraLayout& Layout() { return settings_.layouts.Current(); }
    void SelectLayout(int index);
    void CheckOrientation();
    void SetEditing(bool on);
    void LayoutMenu(QPoint globalPos);
    void NewLayout();
    void RenameLayout();
    void DeleteLayout();
    void OnToolbar(ToolId id);
    void OnEditMouseDown(QPointF pt);
    void OnEditMouseUp(QPointF pt);
    void AddCameraMenu(int col, int row, QPoint globalPos);
    void UpdateEditCursor(QPointF pt);

    // streams (YouTube, Angelcam)
    QString NameOf(int channel) const;
    bool AddStream(QWidget* over, AppSettings& edited, StreamConfig stream);
    void UpdateStreams();
    void OfferPlayer(QWidget* over);                // installs what the streams need
    void DrawStream(QPainter& p, int channel, const QRectF& r);
    void DrawAbove(QPainter& p);       // see Overlay

    // window
    void ToggleFullscreen();
    void ShowMenu(QPoint globalPos, int channel = -1);   // channel: camera under the mouse
    void SetFormat(int channel, int format);             // channel -1: all the cameras
    void SetTurns(int channel, int turns);
    void StartUpdateCheck(bool manual);
    void OnUpdateResult(const UpdateInfo& info, bool manual);
    void ShowAbout();

    // geometry
    QRectF View() const;               // room of the camera shown alone: beside the panel if the window is wide enough
    QRectF GridArea() const;
    QRectF CellRect(int col, int row, int w, int h) const;
    bool CellAt(QPointF pt, int& col, int& row) const;
    int ChannelAt(QPointF pt) const;
    static QRectF RemoveButton(const QRectF& tile);
    static QRectF ResizeHandle(const QRectF& tile);
    std::vector<ToolItem> Toolbar(float& height) const;
    QRectF TileRect(int channel) const;

    // rendering
    void DrawTile(QPainter& p, int channel, const QRectF& r);
    void DrawEditOverlay(QPainter& p);
    void DrawPerf(QPainter& p, const QRectF& r);
    void DrawPtz(QPainter& p);

    AppSettings settings_;
    std::unique_ptr<RelayedDvr> client_;
    bool ViaRelay(int ch) { return IsIpCamera(ch) ? Ip(ch).client && Ip(ch).client->ViaRelay() : client_ && client_->ViaRelay(ch); }
    std::array<std::unique_ptr<VideoChannel>, kMaxChannels> channels_;
    struct IpCam {
        std::unique_ptr<RtspClient> client;   // feeds its channel
        std::unique_ptr<PtzClient> ptz;       // turns it and changes its lens (XiongMai only)
        std::unique_ptr<TapoClient> tapo;     // its picture settings (Tapo only)
        QString status;                  // shown in its cell, empty = playing
        QString error;                   // of the last move
    };
    std::array<IpCam, kMaxIpCameras> ipCams_;   // by slot; declared after channels_: stopped first
    IpCam& Ip(int channel) { return ipCams_[size_t(channel - kIpCamera)]; }
    PtzClient* Ptz() const { return IsIpCamera(focused_) ? ipCams_[size_t(focused_ - kIpCamera)].ptz.get() : nullptr; }   // of the camera shown alone
    TapoClient* Tapo() const { return IsIpCamera(focused_) ? ipCams_[size_t(focused_ - kIpCamera)].tapo.get() : nullptr; }
    bool tapoOpen_ = false, tapoReboot_ = false;
    float tapoScroll_ = 0;
    std::string tapoTrack_;            // setting whose slider is held
    PtzClient* turning_ = nullptr;     // camera that PtzHold is turning
    PtzMove ptzHeld_ = PtzMove::None;
    QTimer zoomTimer_;                 // + or - held
    int ptzKey_ = 0;                   // scan code of the key holding the move ("+" may be released as "="), 0 = mouse
    QElapsedTimer ptzMouse_;           // the buttons hide when the mouse rests
    std::array<Tile, kMaxChannels> tiles_;
    std::array<std::atomic<bool>, kMaxChannels> picturePending_{};
    StreamViews streams_{this, [this] { UpdateStreams(); update(); }};
    Overlay* overlay_ = nullptr;       // shown while there are streams
    PerfMonitor perf_;                 // "Performances" widget
    std::set<int> streaming_;          // channels currently requested from the DVR
    int focused_ = -1;                 // channel shown alone, -1 = layout
    ViewZoom Zoom(int channel) const { return ZoomOf(settings_.zooms, channel); }   // digital zoom
    bool viewDown_ = false, viewDrag_ = false;   // button held on the enlarged picture, and moving it
    QPointF viewAt_;
    int landscape_ = -1;               // last known window orientation (1 = landscape)

    // layout editor
    bool editing_ = false;
    bool closing_ = false;
    enum class Drag { None, Move, Resize } drag_ = Drag::None;
    int dragChannel_ = -1;
    QPointF dragStart_, dragNow_;
    bool swallowUp_ = false;           // mouse-down already handled (button, menu): ignore its release

    std::future<RelayAnswer> relayAnswer_;   // on its way from relayAsked_
    RelayConfig relayAsked_;
    QElapsedTimer clock_;
    qint64 relayNext_ = 0;             // when to ask the relay for its cameras again

    QString status_;                   // connection status overlay, empty = hidden
    bool wasMaximized_ = false;        // window state before full screen
    bool updateCheckRunning_ = false;
    QNetworkAccessManager net_;
    QTimer fpsTimer_;

    QFont labelFont_, fpsFont_, statusFont_, toolFont_, hintFont_, bigFont_, headFont_;
};

Viewer::Viewer() {
    setWindowTitle(APP_NAME);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setFocusPolicy(Qt::StrongFocus);
    ptzMouse_.start();
    clock_.start();
    setMinimumSize(320, 240);
    QPalette pal = palette();
    pal.setColor(QPalette::Window, Qt::black);
    setPalette(pal);

    QFont base = font();
    auto make = [&](float px, int weight = QFont::Normal) {
        QFont f = base;
        f.setPixelSize(int(std::lround(px)));
        f.setWeight(QFont::Weight(weight));
        return f;
    };
    labelFont_ = make(14);
    fpsFont_ = make(13);
    statusFont_ = make(16);
    toolFont_ = make(14);
    headFont_ = make(15, QFont::DemiBold);
    hintFont_ = make(12.5f);
    bigFont_ = make(30, QFont::Light);

    overlay_ = new Overlay(this, [this](QPainter& p) { DrawAbove(p); });
    overlay_->hide();
    connect(&zoomTimer_, &QTimer::timeout, this, [this] {
        zoomTimer_.setInterval(30);
        ZoomViewStep(ptzHeld_ == PtzMove::ZoomIn ? 1.03 : 1 / 1.03);
    });
    connect(&fpsTimer_, &QTimer::timeout, this, [this] { UpdateFps(); });
    fpsTimer_.start(1000);
}

void Viewer::Start() {
    settings_ = LoadSettings();
    if (!settings_.geometry.isEmpty()) restoreGeometry(settings_.geometry);
    else resize(1280, 720);
    show();

    landscape_ = -1;
    CheckOrientation();
    StartStreaming();
    if (settings_.checkUpdates) StartUpdateCheck(false);
}

// ---------------------------------------------------------------- streaming

void Viewer::StartStreaming() {
    focused_ = -1;
    for (int ch : EnabledChannels(settings_)) {
        channels_[ch] = std::make_unique<VideoChannel>([this, ch] {
            // Decoder thread: one queued repaint per camera at a time.
            if (!picturePending_[ch].exchange(true))
                QMetaObject::invokeMethod(this, [this, ch] { OnPicture(ch); }, Qt::QueuedConnection);
        });
        channels_[ch]->light = settings_.Light(ch);
    }
    status_.clear();
    streaming_.clear();
    client_ = std::make_unique<RelayedDvr>(settings_.dvr, settings_.relay, this);
    for (const IpCamConfig& config : settings_.ipCams) {
        if (!config.Shown()) continue;
        IpCam& cam = Ip(config.channel);
        cam.client = std::make_unique<RtspClient>(
            config,
            [this, &cam](RtspClient::State state, const std::string& message) {
                QString m = QString::fromStdString(message);
                QMetaObject::invokeMethod(this, [this, &cam, state, m] {
                    if (state == RtspClient::State::Connected) cam.status.clear();
                    else if (state != RtspClient::State::Connecting) cam.status = m;
                    else if (cam.status.isEmpty()) cam.status = "Connexion…";
                    update();
                }, Qt::QueuedConnection);
            },
            [this, ch = config.channel](std::vector<uint8_t>&& data, bool keyFrame, bool h265) {
                channels_[ch]->Submit(std::move(data), keyFrame, h265);
            },
            settings_.relay);
        if (config.Kind() == IpCamKind::Tapo)
            cam.tapo = std::make_unique<TapoClient>(config, [this, ch = config.channel](bool restart) {
                QMetaObject::invokeMethod(this, [this, ch, restart] { if (restart) Reopen(ch); update(); }, Qt::QueuedConnection);
            });
        if (config.Kind() != IpCamKind::XiongMai) continue;
        cam.ptz = std::make_unique<PtzClient>(config, [this, &cam](const std::string& error) {
            QMetaObject::invokeMethod(this, [this, &cam, e = QString::fromStdString(error)] { cam.error = e; update(); }, Qt::QueuedConnection);
        });
        cam.ptz->SetSpeed(settings_.ptzSpeed);
        cam.ptz->Known(config.lens == 1 ? PtzMove::Wide : config.lens == 2 ? PtzMove::Near : PtzMove::None);
    }
    ApplyLayout();
    if (settings_.dvr.channels > 0) client_->Start();
}

void Viewer::StopStreaming() {
    if (client_) client_->Stop();
    client_.reset();
    PtzHold(PtzMove::None);
    SaveLens();
    for (auto& c : ipCams_) {
        c.ptz.reset();
        c.tapo.reset();
        c.client.reset();
        c.status.clear();
        c.error.clear();
    }
    for (auto& c : channels_) c.reset();
    for (auto& t : tiles_) { t.image = QImage(); t.buf.clear(); t.fps = t.rxFps = 0; t.lastDecoded = t.lastReceived = t.lastBytes = 0; t.bytes = {}; t.seconds = 0; }
    for (auto& p : picturePending_) p = false;
    streaming_.clear();
}

void Viewer::OnPicture(int ch) {
    picturePending_[ch] = false;
    VideoChannel* vc = channels_[ch].get();
    Tile& t = tiles_[ch];
    int w = 0, h = 0;
    if (!vc || !vc->TakePicture(t.buf, w, h) || w <= 0 || h <= 0) return;
    t.image = QImage(t.buf.data(), w, h, w * 4, QImage::Format_RGB32);
    if (editing_ && drag_ != Drag::None) { update(); return; }
    QRectF r = TileRect(ch);
    if (!r.isEmpty()) update((ch == focused_ ? View() : r).toAlignedRect());
}

void Viewer::UpdateFps() {
    SaveLens();
    RefreshRelay();
    for (int ch = 0; ch < kMaxChannels; ch++) {
        Tile& t = tiles_[ch];
        VideoChannel* vc = channels_[ch].get();
        if (!vc) continue;
        uint64_t d = vc->decodedFrames, r = vc->receivedFrames;
        t.fps = int(d - t.lastDecoded);
        t.rxFps = int(r - t.lastReceived);
        t.lastDecoded = d;
        t.lastReceived = r;
        const uint64_t bytes = vc->receivedBytes;
        if (streaming_.count(ch)) t.bytes[size_t(t.seconds++) % t.bytes.size()] = bytes - t.lastBytes;
        else { t.bytes = {}; t.seconds = 0; }
        t.lastBytes = bytes;
    }
    UpdateStreams();
    update();
}

// Requests from the DVR exactly the cameras that are visible (the layout's, or the focused one).
void Viewer::ApplyLayout() {
    viewDown_ = viewDrag_ = false;
    if (!PtzShown()) PtzHold(PtzMove::None);
    if (!Tapo()) tapoOpen_ = false;
    else ptzMouse_.restart();                    // shows where the settings are
    std::set<int> want;
    if (focused_ >= 0) want.insert(focused_);
    else for (const auto& c : Layout().cells) want.insert(c.channel);
    want.erase(want.lower_bound(kMaxChannels), want.end());   // cameras only
    for (auto it = want.begin(); it != want.end();) it = channels_[*it] ? std::next(it) : want.erase(it);
    // The widget measures only while it is in the layout (kept running behind a camera shown alone).
    if (Layout().Find(kPerfWidget)) perf_.Start();
    else perf_.Stop();
    if (client_) {
        for (int ch : streaming_) {
            if (want.count(ch)) continue;
            if (IsIpCamera(ch)) Ip(ch).client->Stop();
            else client_->StopChannel(ch);
        }
        for (int ch : want) {
            if (streaming_.count(ch)) continue;
            channels_[ch]->Reset();
            if (IsIpCamera(ch)) Ip(ch).client->Start();
            else client_->StartChannel(ch);  // starts with a key frame right away
        }
        streaming_ = want;
    }
    setMouseTracking(editing_ || PtzShown() || Tapo());
    if (!editing_) unsetCursor();
    UpdateStreams();
    update();
}

void Viewer::OpenSettings() {
    AppSettings edited = settings_;
    if (!ShowSettingsDialog(this, edited)) return;
    UpdateLayouts(settings_, edited);
    ApplySettings(edited);
}

void Viewer::OpenPerfSettings() {
    PerfConfig edited = settings_.perf;
    if (!ShowPerfDialog(this, edited)) return;
    settings_.perf = edited;
    SaveSettings(settings_);
    update();
}

void Viewer::ApplySettings(AppSettings edited) {
    StopStreaming();
    edited.geometry = saveGeometry();
    settings_ = edited;
    SaveSettings(settings_);
    StartStreaming();
}

void Viewer::ManageCameras() {
    CameraActions a;
    a.rows = [this] { return CameraRows(); };
    a.add = [this](QWidget* over) { AddSource(over); };
    a.remove = [this](QWidget* over, const std::vector<int>& ids) { RemoveRows(over, ids); };
    a.rename = [this](QWidget* over, int id) { RenameCamera(over, id); };
    a.settings = [this](QWidget* over, int id) {
        if (id == kRelayRow) OpenRelay(over);
        else if (IsStream(id)) OpenStream(over, id);
        else if (IsIpCamera(id)) OpenIpCam(over, id);
        else OpenSwann(over);
    };
    a.hide = [this](const std::vector<int>& ids, bool hide) {
        AppSettings edited = settings_, before = settings_;
        bool cameras = false;
        for (int ch : ids) {
            if (StreamConfig* s = FindStream(edited, ch)) { s->hidden = hide; FindStream(before, ch)->hidden = false; }
            else { HideCamera(edited, ch, hide); cameras = true; }
        }
        UpdateLayouts(before, edited);
        if (!hide) for (int ch : ids) if (IsStream(ch)) edited.layouts.Current().Add(ch);   // a stream comes back in this layout only
        if (cameras) ApplySettings(edited);
        else ApplyStreams(edited);
    };
    ShowCameraManager(this, a);
}

std::vector<CameraRow> Viewer::CameraRows() const {
    std::vector<CameraRow> rows;
    const QString via = settings_.relay.Used() ? "  ·  relais" : "";
    for (int ch = 0; ch < settings_.dvr.channels; ch++)
        if (!settings_.dvrRemoved.count(ch))
            rows.push_back({ch, NameOf(ch), "DVR Swann, n° " + QString::number(ch + 1) + (settings_.dvrFromRelay ? via : ""), settings_.dvr.disabled.count(ch) > 0});
    for (const auto& c : settings_.ipCams) {
        const QString kind = c.Kind() == IpCamKind::Tapo ? "Tapo" : c.Kind() == IpCamKind::XiongMai ? "iCSee" : "Caméra IP";
        rows.push_back({c.channel, NameOf(c.channel), kind + "  ·  " + QString::fromStdString(c.host) + (c.fromRelay ? via : ""), !c.Shown()});
    }
    for (const auto& c : settings_.streams)
        rows.push_back({c.channel, NameOf(c.channel), IsAngelcam(c.video) ? "Stream live  ·  Angelcam" : "Stream live  ·  YouTube", c.hidden});
    if (!settings_.relay.host.empty())
        rows.push_back({kRelayRow, "[ Relais ]", QString::fromStdString(settings_.relay.host) + (settings_.relay.enabled ? "" : "  ·  non utilisé")});
    return rows;
}

void Viewer::AddSource(QWidget* over) {
    SourceForm form;
    form.hasDvr = settings_.dvr.channels > 0;
    form.hasRelay = !settings_.relay.host.empty();
    form.dvrFromRelay = settings_.dvrFromRelay;
    if (form.hasDvr) form.dvr = settings_.dvr;
    else form.dvr.host.clear();
    form.relay = settings_.relay;
    form.cam.user.clear();
    form.cam.enabled = true;
    form.cam.channel = kIpCamera;
    while (FindIpCam(settings_, form.cam.channel)) form.cam.channel++;
    if (!ShowSourceDialog(over, form)) return;

    AppSettings edited = settings_;
    QString tell;
    if (form.source == Source::IpCamera) {
        if (!IsIpCamera(form.cam.channel)) {
            QMessageBox::warning(over, APP_NAME, "Il n'y a plus de place pour une caméra IP de plus.");
            return;
        }
        if (std::any_of(edited.ipCams.begin(), edited.ipCams.end(), [&](const IpCamConfig& c) { return c.host == form.cam.host && c.port == form.cam.port; }) &&
            QMessageBox::question(over, APP_NAME, "Une caméra avec cette adresse est déjà dans la liste. L'ajouter quand même ?", QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
        edited.ipCams.push_back(form.cam);
        std::sort(edited.ipCams.begin(), edited.ipCams.end(), [](const IpCamConfig& a, const IpCamConfig& b) { return a.channel < b.channel; });
    } else if (form.source == Source::Stream) {
        if (!AddStream(over, edited, form.stream)) return;
        ApplyStreams(edited);
        if (streams_.CanInstall()) OfferPlayer(over);
        return;
    } else if (form.source == Source::Swann) {
        SetDvr(edited, form.dvr);
    } else {
        const int before = int(EnabledChannels(settings_).size());
        edited.relay = form.relay;
        edited.relayRemoved.clear();                       // all of them, also those removed before
        for (const RelayCamera& c : form.cameras)
            if (c.IsDvr() && edited.dvr.host == c.host) {
                for (int ch : edited.dvrRemoved) edited.dvr.disabled.erase(ch);
                edited.dvrRemoved.clear();
            }
        MergeRelayCameras(edited, form.cameras);
        if (form.cameras.empty()) tell = "Le relais est ajouté, mais aucune caméra n'est réglée sur lui pour l'instant. Elles apparaîtront ici toutes seules.";
        else if (int(EnabledChannels(edited).size()) <= before) tell = "Le relais est ajouté. Ses caméras étaient déjà dans la liste : elles passent maintenant par lui.";
        for (const RelayCamera& c : form.cameras)
            if (c.IsDvr() && edited.dvr.host != c.host)
                tell += QString(tell.isEmpty() ? "" : "\n\n") + "Le relais a aussi un DVR Swann (" + QString::fromStdString(c.host) + "), mais l'application en a déjà un à une autre adresse (" +
                        QString::fromStdString(edited.dvr.host) + ") et n'en accepte qu'un. Supprime les caméras de l'ancien, puis ajoute de nouveau le relais.";
        relayNext_ = clock_.elapsed() + 300000;
    }
    UpdateLayouts(settings_, edited);
    ApplySettings(edited);
    if (!tell.isEmpty()) QMessageBox::information(over, APP_NAME, tell);
}

void Viewer::RemoveRows(QWidget* over, std::vector<int> ids) {
    AppSettings edited = settings_;
    const bool relay = !ids.empty() && ids.back() == kRelayRow;
    if (relay) ids.pop_back();
    if (!ids.empty()) {
        QString q = ids.size() == 1 ? "Supprimer « " + NameOf(ids[0]) + " » de l'application ?" : "Supprimer les " + QString::number(ids.size()) + " éléments choisis de l'application ?";
        if (!relay) {
            const bool viaRelay = std::any_of(ids.begin(), ids.end(), [&](int ch) { const IpCamConfig* c = FindIpCam(settings_, ch); return c ? c->fromRelay : ch < kIpCamera && settings_.dvrFromRelay; });
            if (viaRelay) q += "\n\nLe relais, lui, les garde. Pour les remettre ici : Ajouter → Un relais.";
            else if (ids[0] < kIpCamera && int(ids.size()) < settings_.dvr.channels - int(settings_.dvrRemoved.size())) q += "\n\nPour remettre une caméra du DVR : Ajouter → Un DVR Swann.";
        }
        if (QMessageBox::question(over, APP_NAME, q, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
        for (int ch : ids) {
            if (!IsStream(ch)) { RemoveCamera(edited, ch); continue; }
            edited.streams.erase(edited.streams.begin() + (FindStream(edited, ch) - edited.streams.data()));
            edited.zooms.erase(ch);
        }
    }
    if (relay) {
        const bool left = edited.dvrFromRelay || std::any_of(edited.ipCams.begin(), edited.ipCams.end(), [](const IpCamConfig& c) { return c.fromRelay; });
        bool keep = true;
        if (left) {
            const auto a = QMessageBox::question(over, APP_NAME, "Le relais va être supprimé. Garder ses caméras dans l'application ?\n\n"
                                                 "Oui : elles restent, et l'application se connecte directement à elles.\nNon : elles sont supprimées avec lui.",
                                                 QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel, QMessageBox::Yes);
            if (a != QMessageBox::Yes && a != QMessageBox::No) return;
            keep = a == QMessageBox::Yes;
        } else if (ids.empty() && QMessageBox::question(over, APP_NAME, "Supprimer le relais de l'application ?", QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        RemoveRelay(edited, keep);
    }
    UpdateLayouts(settings_, edited);
    if (!relay && std::all_of(ids.begin(), ids.end(), IsStream)) ApplyStreams(edited);
    else ApplySettings(edited);
}

void Viewer::RenameCamera(QWidget* over, int channel) {
    QString name = NameOf(channel);
    if (!PromptText(over, "Renommer la caméra", "Nom de la caméra :", name)) return;
    name = name.left(40);
    if (StreamConfig* s = FindStream(settings_, channel)) s->name = W(name);
    else if (IpCamConfig* c = FindIpCam(settings_, channel)) c->name = name.toStdString();
    else if (name == TileName(channel)) settings_.dvrNames.erase(channel);
    else settings_.dvrNames[channel] = name.toStdString();
    SaveSettings(settings_);
    update();
}

StreamConfig* Viewer::FindStream(AppSettings& s, int channel) {
    for (auto& c : s.streams) if (c.channel == channel) return &c;
    return nullptr;
}

void Viewer::OpenStream(QWidget* over, int channel) {
    const StreamConfig* stream = FindStream(settings_, channel);
    if (!stream) return;
    SourceForm form;
    form.source = Source::Stream;
    form.isNew = false;
    form.stream = *stream;
    if (!ShowSourceDialog(over, form)) return;
    AppSettings edited = settings_;
    if (StreamConfig* now = FindStream(edited, channel)) {
        if (form.stream.video == now->video) form.stream.title = now->title;   // it may have come while the window was open
        else edited.zooms.erase(channel);
        *now = form.stream;
    }
    ApplyStreams(edited);
}

void Viewer::OpenIpCam(QWidget* over, int channel) {
    const IpCamConfig* config = FindIpCam(settings_, channel);
    if (!config) return;
    const std::string host = config->host;
    SourceForm form;
    form.source = Source::IpCamera;
    form.isNew = false;
    form.cam = *config;
    if (!ShowSourceDialog(over, form)) return;
    AppSettings edited = settings_;
    IpCamConfig* now = FindIpCam(edited, channel);
    if (!now) return;
    form.cam.lens = form.cam.host == host ? now->lens : 0;   // it may have been noted while the window was open
    *now = form.cam;
    UpdateLayouts(settings_, edited);
    ApplySettings(edited);
}

// The DVR as the user left it in its window.
void Viewer::SetDvr(AppSettings& edited, const DvrConfig& dvr) {
    edited.dvr = dvr;
    for (int ch = dvr.channels; ch < 16; ch++) ForgetCamera(edited, ch);
    for (auto it = edited.dvrRemoved.begin(); it != edited.dvrRemoved.end();)      // shown again, or beyond the last one
        it = *it < dvr.channels && dvr.disabled.count(*it) ? std::next(it) : edited.dvrRemoved.erase(it);
}

void Viewer::OpenSwann(QWidget* over) {
    SourceForm form;
    form.source = Source::Swann;
    form.isNew = false;
    form.dvrFromRelay = settings_.dvrFromRelay;
    form.dvr = settings_.dvr;
    if (!ShowSourceDialog(over, form)) return;
    AppSettings edited = settings_;
    SetDvr(edited, form.dvr);
    UpdateLayouts(settings_, edited);
    ApplySettings(edited);
}

void Viewer::OpenRelay(QWidget* over) {
    SourceForm form;
    form.source = Source::Relay;
    form.isNew = false;
    form.relay = settings_.relay;
    if (!ShowSourceDialog(over, form)) return;
    AppSettings edited = settings_;
    edited.relay = form.relay;
    if (form.answered) MergeRelayCameras(edited, form.cameras);
    relayNext_ = 0;
    UpdateLayouts(settings_, edited);
    ApplySettings(edited);
}

// Every second: takes the answer that came, or asks when it is time.
void Viewer::RefreshRelay() {
    if (relayAnswer_.valid()) {
        // Not under an open window: it waits until that one is closed.
        if (!IsReady(relayAnswer_) || editing_ || QApplication::activeModalWidget() || QApplication::activePopupWidget()) return;
        OnRelayCameras(relayAnswer_.get());
        return;
    }
    if (!settings_.relay.Used() || clock_.elapsed() < relayNext_) return;
    relayAsked_ = settings_.relay;
    relayAnswer_ = AskRelayLater(relayAsked_);
}

void Viewer::OnRelayCameras(const RelayAnswer& answer) {
    if (!(relayAsked_ == settings_.relay)) { relayNext_ = 0; return; }
    // A relay too old to answer, or a wrong password: no use asking often.
    const bool away = answer.result == RelayAnswer::Absent || answer.result == RelayAnswer::Failed;
    relayNext_ = clock_.elapsed() + (away ? 30000 : answer.result == RelayAnswer::Ok ? 300000 : 3600000);
    AppSettings edited = settings_;
    if (answer.result != RelayAnswer::Ok || !MergeRelayCameras(edited, answer.cameras)) return;
    UpdateLayouts(settings_, edited);
    ApplySettings(edited);
}

void Viewer::ToggleFocus(int channel) {
    if (!client_ || channel < 0) return;
    if (IsStream(channel) && focused_ < 0 && streams_.CanInstall()) { OfferPlayer(this); return; }
    focused_ = focused_ < 0 ? channel : -1;
    if (focused_ < 0) SaveSettings(settings_);   // what is enlarged stays so
    ApplyLayout();
}

void Viewer::OnStateChanged(DvrClient::State state, const QString& m) {
    switch (state) {
    case DvrClient::State::Connected: status_.clear(); break;
    case DvrClient::State::Connecting: status_ = "Connexion au DVR Swann…"; break;
    case DvrClient::State::Disconnected: status_ = "Connexion perdue : " + m + " — nouvelle tentative…"; break;
    case DvrClient::State::AuthFailed: status_ = "DVR Swann : connexion refusée, vérifie l'identifiant et le mot de passe"; break;
    }
    update();
}

// The picture of a camera in a cell of this size.
PictureSize Viewer::FitTile(int channel, double w, double h) const {
    if (IsStream(channel)) return FitPicture(0, 16.0 / 9, w, h);
    const QImage& image = tiles_[channel].image;
    // Analog 4:3 cameras in a CIF frame: display at 4:3, centered.
    // The IP cameras are 16:9, also when their small stream is squeezed into a 4:3 frame (704x480).
    const double ratio = !IsIpCamera(channel) ? 4.0 / 3 : image.width() > 720 ? double(image.width()) / image.height() : 16.0 / 9;
    return FitTurnedPicture(settings_.formats[channel], settings_.turns[channel], ratio, w, h);
}

bool Viewer::CanZoomView() const { return focused_ >= 0 && focused_ != kPerfWidget && !editing_; }

// Mouse moved with the button held on the enlarged picture.
void Viewer::DragView(QPointF pt) {
    const QPointF d = pt - viewAt_;
    if (!viewDrag_ && std::abs(d.x()) < 4 && std::abs(d.y()) < 4) return;   // still a click
    viewDrag_ = true;
    viewAt_ = pt;
    const QRectF v = View();
    if (v.width() < 4 || v.height() < 4) return;
    settings_.zooms[focused_].Move(d.x(), d.y(), FitTile(focused_, v.width(), v.height()), v.width(), v.height());
    UpdateStreams();
    update();
}

void Viewer::wheelEvent(QWheelEvent* e) {
    if (TapoShown()) {
        const TapoPanel p = TapoLayout();
        if (e->position().x() >= p.x) {
            tapoScroll_ = std::clamp(tapoScroll_ - float(e->angleDelta().y()) / 120 * 64, 0.f, p.overflow);
            update();
            return;
        }
    }
    const QRectF v = View();
    if (!CanZoomView() || v.width() < 4 || v.height() < 4) return;
    const QPointF at = e->position() - v.center();
    settings_.zooms[focused_].Zoom(std::pow(1.25, e->angleDelta().y() / 120.0), at.x(), at.y(), FitTile(focused_, v.width(), v.height()), v.width(), v.height());
    UpdateStreams();
    update();
}

void Viewer::ZoomViewStep(double factor) {
    const QRectF v = View();
    if (!CanZoomView() || v.width() < 4 || v.height() < 4) return;
    settings_.zooms[focused_].Zoom(factor, 0, 0, FitTile(focused_, v.width(), v.height()), v.width(), v.height());
    UpdateStreams();
    update();
}

PtzMove Viewer::PtzAt(QPointF pt) const {
    if (PtzShown())
        for (const auto& b : PtzButtons(float(width()), float(height()), 1))
            if (QRectF(b.x, b.y, b.size, b.size).contains(pt)) return b.move;
    return PtzMove::None;
}

// Fast, slow, fine, then fast again.
void Viewer::NextPtzSpeed() {
    settings_.ptzSpeed = (settings_.ptzSpeed + kPtzSpeeds - 1) % kPtzSpeeds;
    for (auto& c : ipCams_) if (c.ptz) c.ptz->SetSpeed(settings_.ptzSpeed);
    SaveSettings(settings_);
    update();
}

void Viewer::PtzHold(PtzMove move) {
    if (move == ptzHeld_) return;
    ptzHeld_ = move;
    if (move == PtzMove::None) ptzKey_ = 0;
    // + and - enlarge the picture here, a little at once and then smoothly; the arrows turn the camera.
    const bool zoom = move == PtzMove::ZoomIn || move == PtzMove::ZoomOut;
    if (zoom) {
        ZoomViewStep(move == PtzMove::ZoomIn ? 1.15 : 1 / 1.15);
        zoomTimer_.start(300);
    } else {
        zoomTimer_.stop();
    }
    // The camera that was turning is the one to stop: another tile may be on screen by now.
    if (turning_) turning_->Move(PtzMove::None);
    turning_ = zoom || move == PtzMove::None ? nullptr : Ptz();
    if (turning_) turning_->Move(TurnMove(move, settings_.turns[focused_]));
    update();
}

// Remembers the lens for the next time, once it is in place (not known while it changes).
void Viewer::SaveLens() {
    bool changed = false;
    for (auto& c : settings_.ipCams) {
        const PtzClient* ptz = Ip(c.channel).ptz.get();
        if (!ptz) continue;
        const PtzMove lens = ptz->Changing() ? PtzMove::None : ptz->Lens();
        const int now = lens == PtzMove::Wide ? 1 : lens == PtzMove::Near ? 2 : 0;
        if (now != c.lens) { c.lens = now; changed = true; }
    }
    if (changed) SaveSettings(settings_);
}

void Viewer::SetLens(PtzMove lens) {
    if (!Ptz()) return;
    Ptz()->Lens(lens);
    SaveLens();
    ptzMouse_.restart();
    settings_.zooms.erase(focused_);             // another picture: start from the whole of it
    update();
}

// ---------------------------------------------------------------- settings of a Tapo camera

QRectF Viewer::View() const {
    const double panel = TapoPanelWidth(float(width()), 1);
    return QRectF(0, 0, TapoShown() && width() > panel * 2 ? width() - panel : width(), height());
}

void Viewer::ShowTapo(bool on) {
    if (on && !Tapo()) return;
    tapoOpen_ = on;
    tapoTrack_.clear();
    ptzMouse_.restart();
    if (on) Tapo()->Open();
    update();
}

// Another size: the video starts again.
void Viewer::Reopen(int ch) {
    if (!streaming_.count(ch) || !Ip(ch).client) return;
    Ip(ch).client->Stop();
    channels_[ch]->Reset();
    Ip(ch).client->Renew();
    Ip(ch).client->Start();
}

// What the camera says, and what the app does by itself.
TapoState Viewer::TapoNow() const {
    TapoState state = Tapo()->State();
    if (state.ready) state.values[kTapoLight].value = std::to_string(settings_.Light(focused_));
    return state;
}

void Viewer::SetTapo(const std::string& key, const std::string& value) {
    if (key != kTapoLight) { Tapo()->Set(key, value); return; }
    const int light = std::clamp(std::atoi(value.c_str()), 0, 100);
    settings_.lights[focused_] = light == 50 ? 0 : light + 1;
    if (channels_[focused_]) channels_[focused_]->light = light;
}

TapoPanel Viewer::TapoLayout() {
    const TapoState state = TapoNow();
    TapoPanel p = LayoutTapoPanel(state, float(width()), float(height()), 1, tapoScroll_);
    if (tapoScroll_ <= p.overflow || !state.ready) return p;
    tapoScroll_ = p.overflow;                    // the window has grown
    return LayoutTapoPanel(state, float(width()), float(height()), 1, tapoScroll_);
}

QRectF Viewer::TapoButton() const {
    return QRectF(View().width() - 188, height() - 48, 180, 40);
}

bool Viewer::TapoPress(QPointF pt) {
    if (!Tapo() || editing_) return false;
    if (!TapoShown()) {
        if (!TapoButton().contains(pt)) return false;
        ShowTapo(true);
        return true;
    }
    const TapoPanel p = TapoLayout();
    if (pt.x() < p.x) return false;
    if (const TapoItem* i = p.At(float(pt.x()), float(pt.y()))) {
        if (i->kind == TapoItem::Close) ShowTapo(false);
        else if (i->kind == TapoItem::Restore) { Tapo()->Restore(); SetTapo(kTapoLight, "50"); }
        else if (i->kind == TapoItem::Reboot) tapoReboot_ = true;      // asked once the button is released
        else if (i->kind == TapoItem::Button) SetTapo(i->key, i->value);
        else { tapoTrack_ = i->key; TapoDrag(pt); }
    }
    update();
    return true;
}

void Viewer::TapoDrag(QPointF pt) {
    if (!TapoShown()) return;
    for (const TapoItem& i : TapoLayout().items)
        if (i.kind == TapoItem::Track && i.key == tapoTrack_) {
            const std::string v = TapoTrackValue(TapoNow(), i, float(pt.x()));
            if (!v.empty()) SetTapo(i.key, v);
        }
    update();
}

void Viewer::DrawTapo(QPainter& p) {
    p.save();
    p.setPen(Qt::NoPen);
    if (!TapoShown()) {
        if (ptzMouse_.elapsed() <= 4000) {
            p.setBrush(kPanel);
            p.drawRoundedRect(TapoButton(), 6, 6);
            p.setFont(toolFont_);
            p.setPen(kWhite);
            p.drawText(TapoButton(), Qt::AlignCenter, "Réglages de la caméra");
        }
        p.restore();
        return;
    }
    const TapoPanel panel = TapoLayout();
    p.fillRect(QRectF(panel.x, 0, panel.w, panel.h), kShadow);
    for (size_t n = 0; n < panel.items.size(); n++) {
        const TapoItem& i = panel.items[n];
        if (n == panel.fixed) p.setClipRect(QRectF(panel.x, panel.listTop, panel.w, panel.h - panel.listTop));
        const QRectF r(i.x, i.y, i.w, i.h);
        int align = Qt::AlignCenter;
        QColor color = kWhite;
        p.setFont(hintFont_);
        p.setPen(Qt::NoPen);
        if (i.kind == TapoItem::Button || i.kind >= TapoItem::Close) {
            p.setBrush(i.on ? kAccent : kButton);
            p.drawRoundedRect(r, 5, 5);
        } else if (i.kind == TapoItem::Track) {
            const QPointF at(r.left() + double(i.fill) * r.width(), r.center().y());
            p.setPen(QPen(kDim, 3));
            p.drawLine(at, QPointF(r.right(), at.y()));
            p.setPen(QPen(kAccent, 3));
            p.drawLine(QPointF(r.left(), at.y()), at);
            p.setPen(Qt::NoPen);
            p.setBrush(kWhite);
            p.drawEllipse(at, 7, 7);
        } else if (i.kind != TapoItem::Value) {
            align = Qt::AlignLeft | Qt::AlignVCenter;
            if (i.kind == TapoItem::Title || i.kind == TapoItem::Group) p.setFont(headFont_);
            if (i.kind == TapoItem::Group) color = kAccent;
            if (i.on) color = kRed;
        }
        p.setPen(color);
        p.drawText(r, align, QString::fromStdString(i.text));
    }
    if (panel.overflow > 0) {                    // where the list stands
        const double room = panel.h - panel.listTop, size = room * room / (room + panel.overflow);
        p.fillRect(QRectF(width() - 5, panel.listTop + (room - size) * tapoScroll_ / panel.overflow, 4, size), kDim);
    }
    p.restore();
}

// ---------------------------------------------------------------- layouts

void Viewer::SelectLayout(int index) {
    if (index < 0 || index >= int(settings_.layouts.layouts.size())) return;
    settings_.layouts.Select(index);
    focused_ = -1;
    SaveSettings(settings_);
    ApplyLayout();
}

// Switches to the layout tied to the window's orientation when it changes (vertical/horizontal screen).
void Viewer::CheckOrientation() {
    if (width() <= 0 || height() <= 0) return;
    int landscape = width() >= height() ? 1 : 0;
    if (landscape == landscape_) return;
    landscape_ = landscape;
    if (editing_ || settings_.layouts.layouts.empty()) return;
    if (settings_.layouts.SelectForOrientation(landscape != 0)) {
        focused_ = -1;
        ApplyLayout();
    }
}

void Viewer::SetEditing(bool on) {
    editing_ = on;
    drag_ = Drag::None;
    if (on) focused_ = -1;
    else SaveSettings(settings_);
    ApplyLayout();
}

void Viewer::LayoutMenu(QPoint pos) {
    QMenu m(this);
    auto& ls = settings_.layouts.layouts;
    for (size_t i = 0; i < ls.size(); i++) {
        QString label = W(ls[i].name);
        if (ls[i].orientation == Orientation::Landscape) label += "\t(horizontal)";
        if (ls[i].orientation == Orientation::Portrait) label += "\t(vertical)";
        QAction* a = m.addAction(label);
        a->setCheckable(true);
        a->setChecked(int(i) == settings_.layouts.current);
        a->setData(int(i));
    }
    m.addSeparator();
    QAction* add = m.addAction("Nouvelle disposition…");
    QAction* rename = m.addAction("Renommer…");
    QAction* del = m.addAction("Supprimer cette disposition");
    del->setEnabled(ls.size() > 1);
    QAction* chosen = m.exec(pos);
    if (!chosen) return;
    if (chosen == add) NewLayout();
    else if (chosen == rename) RenameLayout();
    else if (chosen == del) DeleteLayout();
    else SelectLayout(chosen->data().toInt());
}

void Viewer::NewLayout() {
    QString name = "Disposition " + QString::number(settings_.layouts.layouts.size() + 1);
    if (!PromptText(this, "Nouvelle disposition", "Nom de la nouvelle disposition (copie de l'actuelle) :", name)) return;
    CameraLayout copy = Layout();
    copy.name = W(name);
    settings_.layouts.layouts.push_back(copy);
    SelectLayout(int(settings_.layouts.layouts.size()) - 1);
}

void Viewer::RenameLayout() {
    QString name = W(Layout().name);
    if (!PromptText(this, "Renommer la disposition", "Nom de la disposition :", name)) return;
    Layout().name = W(name);
    SaveSettings(settings_);
    update();
}

void Viewer::DeleteLayout() {
    if (settings_.layouts.layouts.size() <= 1) return;
    QString q = "Supprimer la disposition « " + W(Layout().name) + " » ?";
    if (QMessageBox::question(this, APP_NAME, q, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    settings_.layouts.Erase(settings_.layouts.current);
    SelectLayout(settings_.layouts.current);
}

void Viewer::OnToolbar(ToolId id) {
    CameraLayout& l = Layout();
    switch (id) {
    case TB_LAYOUT: {
        float h;
        for (const auto& t : Toolbar(h))
            if (t.id == TB_LAYOUT) LayoutMenu(mapToGlobal(t.rect.bottomLeft().toPoint()));
        return;
    }
    case TB_COLS_MINUS: l.Resize(l.cols - 1, l.rows); break;
    case TB_COLS_PLUS: l.Resize(l.cols + 1, l.rows); break;
    case TB_ROWS_MINUS: l.Resize(l.cols, l.rows - 1); break;
    case TB_ROWS_PLUS: l.Resize(l.cols, l.rows + 1); break;
    case TB_ORIENT:
        l.orientation = l.orientation == Orientation::Landscape ? Orientation::Portrait
                      : l.orientation == Orientation::Portrait ? Orientation::None : Orientation::Landscape;
        settings_.layouts.Select(settings_.layouts.current);  // remember it for its new orientation
        break;
    case TB_RESET: {
        Orientation shape = width() >= height() ? Orientation::Landscape : Orientation::Portrait;
        CameraLayout fresh = CameraLayout::Auto(l.name, shape, PlacedChannels(settings_));
        fresh.orientation = l.orientation;
        l = fresh;
        break;
    }
    case TB_DONE: SetEditing(false); return;
    default: return;
    }
    ApplyLayout();
}

void Viewer::AddCameraMenu(int col, int row, QPoint pos) {
    QMenu m(this);
    for (int ch : PlacedChannels(settings_)) {
        if (Layout().Find(ch)) continue;
        m.addAction(MenuText(NameOf(ch)))->setData(ch);
    }
    if (m.actions().isEmpty()) m.addAction("Toutes les caméras sont déjà placées")->setEnabled(false);
    m.addSeparator();
    QAction* manage = m.addAction("Gestion des caméras…");
    if (!Layout().Find(kPerfWidget)) {
        m.addAction("Widget « Performances »")->setData(kPerfWidget);
    }
    QAction* a = m.exec(pos);
    if (a == manage) { ManageCameras(); return; }
    if (!a || !a->data().isValid()) return;
    if (a->data().toInt() == kPerfWidget) settings_.perf.enabled = true;
    Layout().cells.push_back({a->data().toInt(), col, row, 1, 1});
    ApplyLayout();
}

void Viewer::OnEditMouseDown(QPointF pt) {
    swallowUp_ = true;
    float th;
    for (const auto& t : Toolbar(th))
        if (t.id != TB_NONE && t.rect.contains(pt)) { OnToolbar(t.id); return; }
    if (pt.y() < th) return;
    int ch = ChannelAt(pt);
    if (ch >= 0) {
        const CameraCell* c = Layout().Find(ch);
        QRectF r = CellRect(c->col, c->row, c->w, c->h);
        if (RemoveButton(r).contains(pt)) {
            Layout().Remove(ch);
            ApplyLayout();
            return;
        }
        swallowUp_ = false;
        drag_ = ResizeHandle(r).contains(pt) ? Drag::Resize : Drag::Move;
        dragChannel_ = ch;
        dragStart_ = dragNow_ = pt;
        UpdateEditCursor(pt);
        return;
    }
    int col, row;
    if (CellAt(pt, col, row)) AddCameraMenu(col, row, mapToGlobal(pt.toPoint()));
}

void Viewer::OnEditMouseUp(QPointF pt) {
    Drag drag = drag_;
    drag_ = Drag::None;
    UpdateEditCursor(pt);
    CameraLayout& l = Layout();
    CameraCell* src = l.Find(dragChannel_);
    int col, row;
    if (drag == Drag::None || !src || !CellAt(pt, col, row)) { update(); return; }
    if (drag == Drag::Resize) {
        CameraCell n = *src;
        n.w = std::max(1, col - src->col + 1);
        n.h = std::max(1, row - src->row + 1);
        l.Place(n);  // cameras under the enlarged one move to free cells
    } else if ((pt - dragStart_).manhattanLength() > 6) {
        int target = l.IndexAt(col, row);
        if (target >= 0 && l.cells[size_t(target)].channel != src->channel) {
            // Dropped on another camera: the two cameras swap places (each cell keeps its size).
            std::swap(src->channel, l.cells[size_t(target)].channel);
        } else if (target < 0) {
            // Dropped on an empty cell: move there, keeping the size if it fits.
            CameraCell n = *src;
            n.col = col;
            n.row = row;
            if (!l.Fits(n, src->channel)) { n.w = 1; n.h = 1; }
            if (l.Fits(n, src->channel)) l.Place(n);
        }
    }
    ApplyLayout();
}

void Viewer::UpdateEditCursor(QPointF p) {
    if (!editing_) return;
    Qt::CursorShape cur = Qt::ArrowCursor;
    if (drag_ == Drag::Resize) cur = Qt::SizeFDiagCursor;
    else if (drag_ == Drag::Move) cur = Qt::SizeAllCursor;
    else {
        int ch = p.y() >= GridArea().top() ? ChannelAt(p) : -1;
        float th;
        for (const auto& t : Toolbar(th))
            if (t.id != TB_NONE && t.rect.contains(p)) cur = Qt::PointingHandCursor;
        if (ch >= 0) {
            const CameraCell* c = Layout().Find(ch);
            QRectF r = CellRect(c->col, c->row, c->w, c->h);
            cur = ResizeHandle(r).contains(p) ? Qt::SizeFDiagCursor
                : RemoveButton(r).contains(p) ? Qt::PointingHandCursor : Qt::SizeAllCursor;
        }
    }
    setCursor(cur);
}

// ---------------------------------------------------------------- streams

QString Viewer::NameOf(int channel) const {
    if (IsIpCamera(channel)) {
        const IpCamConfig* c = FindIpCam(settings_, channel);
        if (c && !c->name.empty()) return QString::fromStdString(c->name);
        return channel == kIpCamera ? QString("Caméra IP") : "Caméra IP " + QString::number(channel - kIpCamera + 1);
    }
    if (const auto named = settings_.dvrNames.find(channel); named != settings_.dvrNames.end()) return QString::fromStdString(named->second);
    if (!IsStream(channel)) return TileName(channel);
    for (const auto& s : settings_.streams)
        if (s.channel == channel && !(s.name.empty() && s.title.empty())) return W(s.name.empty() ? s.title : s.name);
    return "Stream";
}

// In the current layout only: each one has its own.
bool Viewer::AddStream(QWidget* over, AppSettings& edited, StreamConfig stream) {
    stream.channel = kStreamBase;
    while (FindStream(edited, stream.channel)) stream.channel++;
    if (IsStream(stream.channel)) edited.layouts.Current().Add(stream.channel);
    if (!edited.layouts.Current().Find(stream.channel)) {
        QMessageBox::warning(over, APP_NAME, "Il n'y a plus de place pour un écran de plus.");
        return false;
    }
    edited.streams.push_back(stream);
    edited.zooms.erase(stream.channel);          // that of a former one
    return true;
}

// Only the streams or the layouts changed: the cameras keep playing.
void Viewer::ApplyStreams(const AppSettings& edited) {
    settings_ = edited;
    if (!editing_) focused_ = -1;
    SaveSettings(settings_);
    ApplyLayout();
}

void Viewer::OfferPlayer(QWidget* over) {
    QMessageBox box(over);
    box.setWindowTitle(APP_NAME);
    box.setIcon(QMessageBox::Question);
    box.setText("Installer le lecteur vidéo ?");
    box.setInformativeText("Il manque Qt WebEngine, un paquet de ta distribution. Ton système va te demander ton mot de passe, "
                           "puis le télécharger. L'application reste utilisable pendant ce temps.");
    QPushButton* install = box.addButton("Installer", QMessageBox::AcceptRole);
    box.addButton("Plus tard", QMessageBox::RejectRole);
    box.setDefaultButton(install);
    box.exec();
    if (box.clickedButton() != install || !streams_.CanInstall()) return;
    streams_.Install([this](const QString& error) {
        if (error.isEmpty()) return;
        QMessageBox::warning(this, APP_NAME, "Le lecteur vidéo n'est pas installé.\n\n" + error +
                             "\n\nMets ton système à jour, puis clique de nouveau sur la case du stream.");
    });
    update();
}

// The players of the current layout. Those of the other layouts are closed.
void Viewer::UpdateStreams() {
    if (closing_ || !client_) return;
    bool titles = false;
    for (auto& s : settings_.streams) {
        const QString title = streams_.Title(s.channel);
        if (!title.isEmpty() && W(s.title) != title) { s.title = W(title); titles = true; }
    }
    if (titles) SaveSettings(settings_);
    std::vector<StreamViews::Place> v;
    for (const auto& c : Layout().cells) {
        if (!IsStream(c.channel)) continue;
        auto s = std::find_if(settings_.streams.begin(), settings_.streams.end(), [&](const StreamConfig& q) { return q.channel == c.channel; });
        if (s == settings_.streams.end()) continue;
        // Behind a tile shown alone the others keep playing, out of sight: YouTube shows its title and buttons for a
        // few seconds each time a video starts again.
        const bool alone = focused_ == c.channel;
        QRectF r = alone ? QRectF(rect()) : CellRect(c.col, c.row, c.w, c.h);
        if (editing_) r.adjust(3, 36, -3, -28);   // room for the name and the buttons
        const bool room = r.width() >= 16 && r.height() >= 16;
        StreamViews::Place p{c.channel, s->video, r.toRect(), !isMinimized() && room, focused_ >= 0 && !alone};
        if (room) {
            const PictureSize size = FitTile(c.channel, r.width(), r.height());
            ViewZoom z = Zoom(c.channel);
            z.Clamp(size, r.width(), r.height());
            p.scale = z.scale;
            p.x = z.x * size.boxW / r.width();
            p.y = z.y * size.boxH / r.height();
        }
        v.push_back(p);
    }
    streams_.Show(v);
    overlay_->setGeometry(rect());
    if (overlay_->isHidden() != streams_.Empty()) overlay_->setVisible(!streams_.Empty());
    if (!streams_.Empty()) overlay_->raise();
}

// The name while the layout is edited, and the message of a stream that is not playing.
void Viewer::DrawStream(QPainter& p, int channel, const QRectF& r) {
    if (r.width() < 4 || r.height() < 4) return;
    p.save();
    p.setClipRect(r);
    const QString status = streams_.Status(channel);
    if (editing_ || !status.isEmpty()) {
        p.setFont(labelFont_);
        const QRectF line(r.left() + 6, r.top() + 3, r.width() - (editing_ ? 42 : 12), 22);
        DrawShadowText(p, line, Qt::AlignLeft | Qt::AlignTop, QFontMetricsF(labelFont_).elidedText(NameOf(channel), Qt::ElideRight, line.width()), kWhite);
    }
    if (!status.isEmpty()) {
        p.setFont(fpsFont_);
        DrawShadowText(p, r.adjusted(8, 26, -8, -8), Qt::AlignCenter | Qt::TextWordWrap, status, kWhite);
    }
    p.restore();
}

// ---------------------------------------------------------------- geometry

QRectF Viewer::GridArea() const {
    QRectF a = rect();
    if (editing_) {
        float h;
        Toolbar(h);
        a.setTop(a.top() + h);
        a.setBottom(a.bottom() - kHintHeight);
    }
    return a;
}

QRectF Viewer::CellRect(int col, int row, int w, int h) const {
    QRectF a = GridArea();
    const CameraLayout& l = settings_.layouts.Current();
    double cw = a.width() / l.cols, chh = a.height() / l.rows;
    double left = std::floor(a.left() + cw * col) + 1, top = std::floor(a.top() + chh * row) + 1;
    double right = std::floor(a.left() + cw * (col + w)) - 1, bottom = std::floor(a.top() + chh * (row + h)) - 1;
    return QRectF(QPointF(left, top), QPointF(right, bottom));
}

bool Viewer::CellAt(QPointF pt, int& col, int& row) const {
    QRectF a = GridArea();
    if (!a.contains(pt) || a.width() <= 0 || a.height() <= 0) return false;
    const CameraLayout& l = settings_.layouts.Current();
    col = std::clamp(int((pt.x() - a.left()) * l.cols / a.width()), 0, l.cols - 1);
    row = std::clamp(int((pt.y() - a.top()) * l.rows / a.height()), 0, l.rows - 1);
    return true;
}

int Viewer::ChannelAt(QPointF pt) const {
    if (focused_ >= 0) return focused_;
    int col, row;
    if (!CellAt(pt, col, row)) return -1;
    const CameraLayout& l = settings_.layouts.Current();
    int i = l.IndexAt(col, row);
    return i < 0 ? -1 : l.cells[size_t(i)].channel;
}

QRectF Viewer::TileRect(int channel) const {
    if (focused_ >= 0) return focused_ == channel ? QRectF(rect()) : QRectF();
    const CameraCell* c = settings_.layouts.Current().Find(channel);
    return c ? CellRect(c->col, c->row, c->w, c->h) : QRectF();
}

QRectF Viewer::RemoveButton(const QRectF& r) {
    float s = 28, m = 4;
    return QRectF(r.right() - s - m, r.top() + m, s, s);
}

QRectF Viewer::ResizeHandle(const QRectF& r) {
    float s = 26;
    return QRectF(r.right() - s, r.bottom() - s, s, s);
}

// Lays out the edit toolbar (wrapping on narrow windows); `height` receives its total height.
std::vector<ToolItem> Viewer::Toolbar(float& height) const {
    const CameraLayout& l = settings_.layouts.Current();
    QString orient = l.orientation == Orientation::Landscape ? "Écran horizontal"
                   : l.orientation == Orientation::Portrait ? "Écran vertical" : "Aucune orientation";
    std::vector<ToolItem> items = {
        {TB_LAYOUT, "Disposition : " + W(l.name) + "  ▾", {}},
        {TB_COLS_MINUS, "−", {}}, {TB_NONE, QString::number(l.cols) + (l.cols > 1 ? " colonnes" : " colonne"), {}},
        {TB_COLS_PLUS, "+", {}},
        {TB_ROWS_MINUS, "−", {}}, {TB_NONE, QString::number(l.rows) + (l.rows > 1 ? " rangées" : " rangée"), {}},
        {TB_ROWS_PLUS, "+", {}},
        {TB_ORIENT, "Auto : " + orient, {}},
        {TB_RESET, "Réinitialiser", {}},
        {TB_DONE, "Terminé", {}},
    };
    QFontMetricsF fm(toolFont_);
    float pad = 6, bh = 32, x = pad, y = pad;
    for (auto& it : items) {
        float w = std::max(32.f, float(fm.horizontalAdvance(it.text)) + (it.id == TB_NONE ? 8.f : 24.f));
        if (x + w > width() - pad && x > pad) { x = pad; y += bh + pad; }
        it.rect = QRectF(x, y, w, bh);
        x += w + (it.id == TB_LAYOUT || it.id == TB_COLS_PLUS || it.id == TB_ROWS_PLUS ? 14 : 4);
    }
    height = y + bh + pad;
    return items;
}

// ---------------------------------------------------------------- rendering

// `r`: where the picture ends up, once turned.
static void DrawPicture(QPainter& p, const QRectF& r, const QImage& picture, int turns) {
    if (!turns) { p.drawImage(r, picture); return; }
    const double w = turns % 2 ? r.height() : r.width(), h = turns % 2 ? r.width() : r.height();
    p.save();
    p.translate(r.center());
    p.rotate(90 * turns);
    p.drawImage(QRectF(-w / 2, -h / 2, w, h), picture);
    p.restore();
}

void DrawShadowText(QPainter& p, const QRectF& r, int flags, const QString& s, const QColor& fg) {
    p.setPen(kShadow);
    p.drawText(r.translated(1, 1), flags, s);
    p.setPen(fg);
    p.drawText(r, flags, s);
}

void Viewer::DrawPerf(QPainter& p, const QRectF& r) {
    if (r.width() < 4 || r.height() < 4) return;
    p.save();
    p.setClipRect(r);
    const PerfColors colors = PerfPalette(settings_.perf.background);
    const QColor text = QColor::fromRgba(colors.text), dim = QColor::fromRgba(colors.dim);
    p.fillRect(r, QColor::fromRgb(QRgb(settings_.perf.background)));
    const bool title = !settings_.hideText || editing_;
    p.setFont(labelFont_);
    p.setPen(text);
    if (title) p.drawText(QRectF(r.left() + 6, r.top() + 3, r.width() - 12, 22), Qt::AlignLeft | Qt::AlignTop, TileName(kPerfWidget));

    std::vector<PerfRow> rows = PerfRows(perf_.Latest(), settings_.perf);
    QRectF a = r.adjusted(12, title ? 34 : 8, -12, -8);
    PerfFit f = FitPerfRows(rows, float(a.width()), float(a.height()), 30);
    QFont font = labelFont_;
    font.setPixelSize(std::max(1, int(f.font)));
    p.setFont(font);
    double y = a.top() + f.top;
    for (const auto& row : rows) {
        QColor color = row.level < 0 ? dim : QColor::fromRgba(colors.level[row.level]);
        QRectF line(a.left(), y, a.width(), f.line);
        p.setPen(text);
        p.drawText(line, Qt::AlignLeft | Qt::AlignVCenter, W(row.label));
        p.setPen(color);
        p.drawText(line, Qt::AlignRight | Qt::AlignVCenter, W(row.value));
        y += f.line;
        if (row.fraction >= 0) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor::fromRgba(colors.track));
            p.drawRoundedRect(QRectF(a.left(), y, a.width(), f.bar), f.bar / 2, f.bar / 2);
            p.setBrush(color);
            if (a.width() * row.fraction >= 1)
                p.drawRoundedRect(QRectF(a.left(), y, a.width() * row.fraction, f.bar), f.bar / 2, f.bar / 2);
            y += f.barRow;
        }
    }
    if (rows.empty()) {
        p.setFont(toolFont_);
        p.setPen(dim);
        p.drawText(a, Qt::AlignCenter, "Aucune information choisie");
    }
    p.restore();
}

void Viewer::DrawTile(QPainter& p, int channel, const QRectF& r) {
    if (channel == kPerfWidget) { DrawPerf(p, r); return; }
    if (channel >= kMaxChannels) return;   // drawn above its player
    const Tile& t = tiles_[channel];
    double tw = r.width(), th = r.height();
    if (tw < 4 || th < 4) return;
    const PictureSize s = FitTile(channel, tw, th);
    ViewZoom z = Zoom(channel);
    z.Clamp(s, tw, th);                          // seen in another size than the one it was made in
    if (!t.image.isNull()) {
        auto centered = [&](double w, double h) { return QRectF(r.center().x() - w / 2, r.center().y() - h / 2, w, h); };
        p.save();
        p.setClipRect(centered(z.ViewW(s, tw), z.ViewH(s, th)));
        DrawPicture(p, centered(s.imageW * z.scale, s.imageH * z.scale).translated(z.x * s.boxW, z.y * s.boxH), t.image, settings_.turns[channel]);
        p.restore();
    }

    p.save();
    p.setClipRect(r);
    float pad = 6;
    QRectF labelRect(r.left() + pad, r.top() + pad / 2, r.width() - 2 * pad, 22);
    p.setFont(labelFont_);
    // Names stay visible while editing the layout, and a decoder error is always reported.
    if (!settings_.hideText || editing_) DrawShadowText(p, labelRect, Qt::AlignLeft | Qt::AlignTop,
                                                         NameOf(channel) + (z.On() ? "  " + QString::fromStdWString(z.Text()) : QString()), kWhite);
    if (!editing_) {
        QString fps;
        QColor color = kGreen;
        VideoChannel* vc = channels_[channel].get();
        if (vc && vc->decoderFailed) { fps = "Erreur décodeur"; color = kRed; }
        else if (settings_.hideText) {}
        else if (t.rxFps - t.fps > 2) fps = QString::number(t.fps) + " i/s (reçu " + QString::number(t.rxFps) + ")";
        else if (client_) fps = QString::number(t.fps) + " i/s";
        if (!fps.isEmpty() && color == kGreen && channel == focused_ && t.seconds) 
            fps = (ViaRelay(channel) ? "relais   " : "lien direct   ") + QString::number(t.Kbits()) + " kbit/s   " + fps;
        p.setFont(fpsFont_);
        DrawShadowText(p, labelRect, Qt::AlignRight | Qt::AlignTop, fps, color);
    }
    if (IsIpCamera(channel) && !Ip(channel).status.isEmpty()) {
        p.setFont(fpsFont_);
        DrawShadowText(p, r, Qt::AlignCenter | Qt::TextWordWrap, Ip(channel).status, kWhite);
    }
    p.restore();
}

void Viewer::DrawEditOverlay(QPainter& p) {
    CameraLayout& l = Layout();
    // Empty cells: dashed outline with a "+".
    QPen dash(kDim, 1.5, Qt::CustomDashLine);
    dash.setDashPattern({4, 3});
    for (int r = 0; r < l.rows; r++)
        for (int c = 0; c < l.cols; c++) {
            if (l.IndexAt(c, r) >= 0) continue;
            QRectF in = CellRect(c, r, 1, 1).adjusted(3, 3, -3, -3);
            p.setPen(dash);
            p.setBrush(Qt::NoBrush);
            p.drawRect(in);
            p.setFont(bigFont_);
            p.setPen(kDim);
            p.drawText(in, Qt::AlignCenter, "+");
        }
    // Cameras: outline, remove button, resize handle.
    for (const auto& c : l.cells) {
        QRectF r = CellRect(c.col, c.row, c.w, c.h);
        bool dragged = drag_ != Drag::None && c.channel == dragChannel_;
        p.setPen(QPen(dragged ? kWhite : kAccent, 2));
        p.setBrush(Qt::NoBrush);
        p.drawRect(r.adjusted(1, 1, -1, -1));
        QRectF x = RemoveButton(r);
        p.setPen(Qt::NoPen);
        p.setBrush(kShadow);
        p.drawEllipse(x);
        QPointF cx = x.center();
        p.setPen(QPen(kWhite, 2, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(cx + QPointF(-5, -5), cx + QPointF(5, 5));
        p.drawLine(cx + QPointF(5, -5), cx + QPointF(-5, 5));
        QRectF h = ResizeHandle(r);
        QPainterPath tri;
        tri.moveTo(h.right() - 2, h.top() + 2);
        tri.lineTo(h.right() - 2, h.bottom() - 2);
        tri.lineTo(h.left() + 2, h.bottom() - 2);
        tri.closeSubpath();
        p.fillPath(tri, kAccent);
    }
    // Drag feedback.
    const CameraCell* src = l.Find(dragChannel_);
    int col, row;
    if (drag_ != Drag::None && src && CellAt(dragNow_, col, row)) {
        if (drag_ == Drag::Resize) {
            CameraCell n = *src;
            n.w = std::max(1, col - src->col + 1);
            n.h = std::max(1, row - src->row + 1);
            CameraLayout probe = l;
            p.fillRect(CellRect(n.col, n.row, n.w, n.h), probe.Place(n) ? kOkFill : kBadFill);
        } else if ((dragNow_ - dragStart_).manhattanLength() > 6) {
            int target = l.IndexAt(col, row);
            QRectF tr;
            bool ok = true;
            if (target >= 0) {
                const auto& t = l.cells[size_t(target)];
                tr = CellRect(t.col, t.row, t.w, t.h);
            } else {
                CameraCell n = *src;
                n.col = col; n.row = row;
                if (!l.Fits(n, src->channel)) { n.w = 1; n.h = 1; }
                ok = l.Fits(n, src->channel);
                tr = CellRect(n.col, n.row, n.w, n.h);
            }
            p.fillRect(tr, ok ? kOkFill : kBadFill);
            // Ghost of the dragged camera under the cursor.
            QRectF sr = CellRect(src->col, src->row, src->w, src->h);
            double gw = std::min(sr.width(), 220.0), gh = gw * 3 / 4;
            QRectF g(dragNow_.x() - gw / 2, dragNow_.y() - gh / 2, gw, gh);
            if (src->channel < kMaxChannels && !tiles_[src->channel].image.isNull()) {
                p.setOpacity(0.6);
                DrawPicture(p, g, tiles_[src->channel].image, settings_.turns[src->channel]);
                p.setOpacity(1);
            }
            p.fillRect(g, kGhost);
            p.setFont(toolFont_);
            p.setPen(kWhite);
            p.drawText(g.adjusted(6, 0, -6, 0), Qt::AlignCenter | Qt::TextWordWrap, NameOf(src->channel));
        }
    }
    // Toolbar.
    float th;
    auto items = Toolbar(th);
    p.fillRect(QRectF(0, 0, width(), th), kPanel);
    p.setFont(toolFont_);
    for (const auto& it : items) {
        if (it.id != TB_NONE) {
            p.setPen(Qt::NoPen);
            p.setBrush(it.id == TB_DONE ? kAccent : kButton);
            p.drawRoundedRect(it.rect, 5, 5);
        }
        p.setPen(kWhite);
        p.drawText(it.rect, Qt::AlignCenter, it.text);
    }
    // Hint line.
    QString hint = "Glisse une caméra sur une autre pour les échanger  ·  coin ◢ pour l'agrandir  ·  × pour la retirer"
                   "  ·  clic sur une case vide pour en ajouter une";
    QRectF hr(0, height() - kHintHeight, width(), kHintHeight);
    p.fillRect(hr, kPanel);
    p.setFont(hintFont_);
    p.setPen(kDim);
    p.drawText(hr, Qt::AlignCenter, hint);
}

// Arrows, zoom and lenses of the IP camera, while it is shown alone and the mouse moves.
void Viewer::DrawPtz(QPainter& p) {
    const QString error = Ip(focused_).error;
    if (ptzHeld_ == PtzMove::None && error.isEmpty() && !Ptz()->Changing() && ptzMouse_.elapsed() > 4000) return;
    double top = height();
    for (const auto& b : PtzButtons(float(width()), float(height()), 1)) {
        QRectF r(b.x, b.y, b.size, b.size);
        p.setPen(Qt::NoPen);
        p.setBrush(b.move == ptzHeld_ || b.move == Ptz()->Lens() ? kAccent : kPanel);
        p.drawRoundedRect(r, 6, 6);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(kWhite, std::max(1.5, b.size * 0.06), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        const QPointF c = r.center();
        const double k = b.size * 0.2, h = k / 2;
        QPolygonF arrow;
        switch (b.move) {
        case PtzMove::Up: arrow << c + QPointF(-k, h) << c + QPointF(0, -h) << c + QPointF(k, h); break;
        case PtzMove::Down: arrow << c + QPointF(-k, -h) << c + QPointF(0, h) << c + QPointF(k, -h); break;
        case PtzMove::Left: arrow << c + QPointF(h, -k) << c + QPointF(-h, 0) << c + QPointF(h, k); break;
        case PtzMove::Right: arrow << c + QPointF(-h, -k) << c + QPointF(h, 0) << c + QPointF(-h, k); break;
        case PtzMove::Speed:
            p.setFont(hintFont_);
            p.drawText(r, Qt::AlignCenter, settings_.ptzSpeed == kPtzFine ? "Fin" : settings_.ptzSpeed == kPtzSlow ? "Lent" : "Rapide");
            break;
        case PtzMove::Near:
        case PtzMove::Wide:
            p.setFont(hintFont_);
            p.drawText(r, Qt::AlignCenter, b.move == PtzMove::Near ? "Proche" : "Large");
            break;
        default:
            p.drawLine(c - QPointF(k, 0), c + QPointF(k, 0));
            if (b.move == PtzMove::ZoomIn) p.drawLine(c - QPointF(0, k), c + QPointF(0, k));
        }
        if (!arrow.isEmpty()) p.drawPolyline(arrow);
        top = std::min(top, double(b.y));
    }
    if (!error.isEmpty()) {
        QRectF r(14, top - 28, width() - 14, 24);
        p.setFont(labelFont_);
        p.setPen(Qt::black);
        p.drawText(r.translated(1, 1), Qt::AlignLeft | Qt::AlignVCenter, "Déplacement impossible : " + error);
        p.setPen(QColor(255, 115, 115));
        p.drawText(r, Qt::AlignLeft | Qt::AlignVCenter, "Déplacement impossible : " + error);
    } else if (Ptz()->Changing()) {
        p.setFont(labelFont_);
        DrawShadowText(p, QRectF(14, top - 28, width() - 14, 24), Qt::AlignLeft | Qt::AlignVCenter, "Changement de lentille…", kWhite);
    }
}

void Viewer::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), Qt::black);
    if (focused_ >= 0) {
        DrawTile(p, focused_, View());
    } else {
        for (const auto& c : Layout().cells) DrawTile(p, c.channel, CellRect(c.col, c.row, c.w, c.h));
    }
    for (auto& c : ipCams_)
        if (c.ptz) c.ptz->Ready(PtzShown() && c.ptz.get() == Ptz());   // logged in while the arrows are available
    if (PtzShown()) DrawPtz(p);
    if (Tapo() && !editing_) DrawTapo(p);
    if (overlay_->isHidden()) DrawAbove(p);
    else overlay_->update();
}

void Viewer::DrawAbove(QPainter& p) {
    for (const auto& c : Layout().cells)
        if (IsStream(c.channel) && (focused_ < 0 || focused_ == c.channel)) DrawStream(p, c.channel, TileRect(c.channel));
    if (editing_) DrawEditOverlay(p);
    QString status = status_;
    if (focused_ >= kIpCamera && status.startsWith("Connexion")) status.clear();   // about the DVR, which is not on screen
    if (status.isEmpty() && !editing_ && focused_ < 0 && Layout().cells.empty())
        status = IsEmpty(settings_) ? QString("Aucune caméra pour l'instant. Clique ici pour ouvrir la gestion des caméras.")
               : PlacedChannels(settings_).empty()
                     ? QString("Toutes les caméras sont cachées : clic droit → Gestion des caméras")
                     : "La disposition « " + W(Layout().name) + " » est vide : clic droit → Modifier la disposition";
    if (!status.isEmpty()) {
        double w = std::min(width() - 40.0, 720.0), h = 64;
        QRectF box((width() - w) / 2, (height() - h) / 2, w, h);
        p.setPen(Qt::NoPen);
        p.setBrush(kShadow);
        p.drawRoundedRect(box, 8, 8);
        p.setFont(statusFont_);
        p.setPen(kWhite);
        p.drawText(box.adjusted(8, 0, -8, 0), Qt::AlignCenter | Qt::TextWordWrap, status);
    }
}

// ---------------------------------------------------------------- window behaviour

void Viewer::resizeEvent(QResizeEvent*) {
    CheckOrientation();
    UpdateStreams();
    update();
}

void Viewer::changeEvent(QEvent* e) {
    if (e->type() == QEvent::WindowStateChange) UpdateStreams();
    QWidget::changeEvent(e);
}

void Viewer::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    if (editing_) { OnEditMouseDown(e->position()); return; }
    if (TapoPress(e->position())) { swallowUp_ = true; return; }
    PtzMove m = PtzAt(e->position());
    if (m == PtzMove::None) {
        if (CanZoomView() && Zoom(focused_).On()) {
            viewDown_ = true;
            viewDrag_ = false;
            viewAt_ = e->position();
        }
        return;
    }
    swallowUp_ = true;
    if (m == PtzMove::Speed) NextPtzSpeed();
    else if (m == PtzMove::Near || m == PtzMove::Wide) SetLens(m);
    else { ptzKey_ = 0; PtzHold(m); }
}

void Viewer::mouseMoveEvent(QMouseEvent* e) {
    if (PtzShown() || Tapo()) { ptzMouse_.restart(); update(); }
    if (!tapoTrack_.empty()) TapoDrag(e->position());
    if (viewDown_) DragView(e->position());
    if (!editing_) return;
    if (drag_ != Drag::None) {
        dragNow_ = e->position();
        update();
    }
    UpdateEditCursor(e->position());
}

void Viewer::mouseReleaseEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    QPointF pt = e->position();
    if (swallowUp_) {
        swallowUp_ = false;
        tapoTrack_.clear();
        if (TapoShown()) SaveSettings(settings_);           // the brightness
        if (std::exchange(tapoReboot_, false) && Tapo()) {
            const int channel = focused_;
            const QString q = "Redémarrer la caméra ? L'image coupe environ une minute, puis revient toute seule.";
            if (QMessageBox::question(this, APP_NAME, q, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes && Ip(channel).tapo)
                Ip(channel).tapo->Reboot();
            return;
        }
        if (!ptzKey_) PtzHold(PtzMove::None);
        return;
    }
    if (viewDown_) {
        const bool dragged = viewDrag_;
        viewDown_ = viewDrag_ = false;
        if (dragged) return;
    }
    if (editing_) { OnEditMouseUp(pt); return; }
    if (IsEmpty(settings_) && ChannelAt(pt) < 0) { ManageCameras(); return; }
    if (!settings_.focusDoubleClick) ToggleFocus(ChannelAt(pt));
}

void Viewer::mouseDoubleClickEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    // Qt sends the second press of a double-click here instead of to mousePressEvent.
    if (editing_) { OnEditMouseDown(e->position()); return; }
    QPointF pt = e->position();
    if (PtzAt(pt) != PtzMove::None || (Tapo() && (TapoButton().contains(pt) || (TapoShown() && pt.x() >= TapoLayout().x)))) { mousePressEvent(e); return; }   // second quick press
    // Double-click mode: a double-click on a camera shows it alone (or returns to the grid);
    // elsewhere (empty cell), it still toggles full screen.
    int ch = settings_.focusDoubleClick ? ChannelAt(pt) : -1;
    if (ch >= 0) ToggleFocus(ch);
    else ToggleFullscreen();
}

void Viewer::contextMenuEvent(QContextMenuEvent* e) {
    if (drag_ != Drag::None) return;
    ShowMenu(e->globalPos(), ChannelAt(e->pos()));
}

void Viewer::keyPressEvent(QKeyEvent* e) {
    bool ctrl = e->modifiers() & Qt::ControlModifier;
    int k = e->key();
    if (k == Qt::Key_F11) ToggleFullscreen();
    else if (ctrl && k == Qt::Key_E) SetEditing(!editing_);
    else if (ctrl && k >= Qt::Key_1 && k <= Qt::Key_9) SelectLayout(k - Qt::Key_1);
    else if (ctrl && k == Qt::Key_Q) close();
    else if (k == Qt::Key_Escape) {
        if (editing_) SetEditing(false);
        else if (TapoShown()) ShowTapo(false);
        else if (focused_ >= 0) ToggleFocus(focused_);
        else if (isFullScreen()) ToggleFullscreen();
    } else {
        PtzMove m = !CanZoomView() || ctrl ? PtzMove::None
                  : k == Qt::Key_Up ? PtzMove::Up : k == Qt::Key_Down ? PtzMove::Down
                  : k == Qt::Key_Left ? PtzMove::Left : k == Qt::Key_Right ? PtzMove::Right
                  : k == Qt::Key_Plus || k == Qt::Key_Equal ? PtzMove::ZoomIn : k == Qt::Key_Minus ? PtzMove::ZoomOut : PtzMove::None;
        if (!PtzShown() && m != PtzMove::ZoomIn && m != PtzMove::ZoomOut) m = PtzMove::None;   // the others only have the zoom
        if (PtzShown() && !ctrl && k == Qt::Key_L) {
            if (!e->isAutoRepeat()) SetLens(Ptz()->Lens() == PtzMove::Near ? PtzMove::Wide : PtzMove::Near);
        } else if (PtzShown() && !ctrl && k == Qt::Key_V) {
            if (!e->isAutoRepeat()) { ptzMouse_.restart(); NextPtzSpeed(); }   // the button shows the result
        } else if (Tapo() && !editing_ && !ctrl && k == Qt::Key_R) {
            if (!e->isAutoRepeat()) ShowTapo(!tapoOpen_);
        } else if (m == PtzMove::None) QWidget::keyPressEvent(e);
        else if (!e->isAutoRepeat()) { PtzHold(m); ptzKey_ = int(e->nativeScanCode()); }
    }
}

void Viewer::keyReleaseEvent(QKeyEvent* e) {
    if (!e->isAutoRepeat() && ptzKey_ && int(e->nativeScanCode()) == ptzKey_) PtzHold(PtzMove::None);
    else QWidget::keyReleaseEvent(e);
}

void Viewer::focusOutEvent(QFocusEvent* e) {
    PtzHold(PtzMove::None);
    QWidget::focusOutEvent(e);
}

void Viewer::closeEvent(QCloseEvent* e) {
    if (!isFullScreen()) settings_.geometry = saveGeometry();
    SaveSettings(settings_);
    StopStreaming();
    closing_ = true;
    streams_.Clear();
    e->accept();
}

void Viewer::ToggleFullscreen() {
    if (!isFullScreen()) {
        wasMaximized_ = isMaximized();
        settings_.geometry = saveGeometry();
        showFullScreen();
    } else if (wasMaximized_) {
        showMaximized();
    } else {
        showNormal();
    }
}

void Viewer::SetFormat(int channel, int format) {
    for (int ch = 0; ch < kMaxChannels; ch++)
        if (channel < 0 || ch == channel) settings_.formats[ch] = format;
    SaveSettings(settings_);
    update();
}

void Viewer::SetTurns(int channel, int turns) {
    PtzHold(PtzMove::None);
    settings_.turns[channel] = turns;
    settings_.zooms.erase(channel);
    SaveSettings(settings_);
    update();
}

void Viewer::ShowMenu(QPoint pos, int channel) {
    QMenu m(this);
    const std::vector<int> cameras = EnabledChannels(settings_);
    // Choices for one camera, or for all of them (-1: a mark only if they all have the same format).
    auto fillFormats = [&](QMenu* f, int ch) {
        for (int i = 0; i < kPictureFormats; i++) {
            QAction* a = f->addAction(QString::fromWCharArray(PictureFormatName(i)));
            a->setCheckable(true);
            a->setChecked(ch >= 0 ? settings_.formats[ch] == i
                                  : std::all_of(cameras.begin(), cameras.end(), [&](int c) { return settings_.formats[c] == i; }));
            a->setProperty("format", (ch + 1) * kPictureFormats + i);
            if (i % 2 == 0 && i + 1 < kPictureFormats) f->addSeparator();
        }
    };
    auto fillTurns = [&](QMenu* t, int ch) {
        for (int i = 0; i < kPictureTurns; i++) {
            QAction* a = t->addAction(QString::fromWCharArray(PictureTurnName(i)));
            a->setCheckable(true);
            a->setChecked(settings_.turns[ch] == i);
            a->setProperty("turns", ch * kPictureTurns + i);
        }
    };
    if (focused_ >= 0) channel = focused_;
    QAction* whole = Zoom(channel).On() ? m.addAction("Image entière (enlever le zoom)") : nullptr;
    if (channel >= 0 && channel < kMaxChannels) {
        fillFormats(m.addMenu("Format de l'image : " + MenuText(NameOf(channel))), channel);
        fillTurns(m.addMenu("Orientation : " + MenuText(NameOf(channel))), channel);
        m.addSeparator();
    }
    QAction* refresh = nullptr;
    if (IsStream(channel)) {
        refresh = m.addAction("Actualiser le stream");
        m.addSeparator();
    }
    QMenu* layouts = m.addMenu("Disposition");
    auto& ls = settings_.layouts.layouts;
    for (size_t i = 0; i < ls.size(); i++) {
        QString label = W(ls[i].name);
        if (i < 9) label += "\tCtrl+" + QString::number(i + 1);
        QAction* a = layouts->addAction(label);
        a->setCheckable(true);
        a->setChecked(int(i) == settings_.layouts.current);
        a->setData(int(i));
    }
    layouts->addSeparator();
    QAction* add = layouts->addAction("Nouvelle disposition…");
    QAction* edit = m.addAction("Modifier la disposition\tCtrl+E");
    edit->setCheckable(true);
    edit->setChecked(editing_);
    if (!cameras.empty()) {
        QMenu* formats = m.addMenu("Format des images");
        fillFormats(formats->addMenu("Toutes les caméras"), -1);
        formats->addSeparator();
        for (int ch : cameras) fillFormats(formats->addMenu(MenuText(NameOf(ch))), ch);
        QMenu* turns = m.addMenu("Orientation des images");
        for (int ch : cameras) fillTurns(turns->addMenu(MenuText(NameOf(ch))), ch);
    }
    m.addSeparator();
    QAction* manage = m.addAction("Gestion des caméras…");
    QAction* perf = settings_.perf.enabled ? m.addAction("Widget Performances…") : nullptr;
    QAction* sets = m.addAction("Réglages de l'application…");
    QAction* full = m.addAction("Plein écran\tF11");
    full->setCheckable(true);
    full->setChecked(isFullScreen());
    m.addSeparator();
    QAction* upd = m.addAction("Rechercher une mise à jour");
    upd->setEnabled(!updateCheckRunning_);
    QAction* about = m.addAction("À propos");
    m.addSeparator();
    QAction* quit = m.addAction("Quitter\tCtrl+Q");
    QAction* chosen = m.exec(pos);
    if (!chosen) return;
    const QVariant format = chosen->property("format"), turned = chosen->property("turns");
    if (format.isValid()) SetFormat(format.toInt() / kPictureFormats - 1, format.toInt() % kPictureFormats);
    else if (turned.isValid()) SetTurns(turned.toInt() / kPictureTurns, turned.toInt() % kPictureTurns);
    else if (chosen == add) NewLayout();
    else if (chosen == edit) SetEditing(!editing_);
    else if (chosen == sets) OpenSettings();
    else if (chosen == manage) ManageCameras();
    else if (chosen == whole) { settings_.zooms.erase(channel); SaveSettings(settings_); UpdateStreams(); update(); }
    else if (chosen == refresh) { streams_.Refresh(channel); UpdateStreams(); update(); }
    else if (chosen == perf) OpenPerfSettings();
    else if (chosen == full) ToggleFullscreen();
    else if (chosen == upd) StartUpdateCheck(true);
    else if (chosen == about) ShowAbout();
    else if (chosen == quit) close();
    else if (chosen->data().isValid()) SelectLayout(chosen->data().toInt());
}

void Viewer::ShowAbout() {
    QMessageBox::about(this, "À propos",
                       APP_NAME " " APP_VERSION "\n\nVisionneuse en direct pour caméras IP, DVR Swann SWDVR-81250H et relais.\n"
                       "Réglages : " + SettingsPath() + "\n\n"
                       "https://github.com/AliasGprime/HibouDeNuitDVR\n\n"
                       "Raccourcis : clic (ou double-clic, selon les réglages) = afficher une caméra seule, "
                       "Échap = revenir, F11 = plein écran, clic droit = menu, Ctrl+E = modifier la disposition, "
                       "Ctrl+1 à 9 = changer de disposition, Ctrl+Q = quitter.\n\n"
                       "Décodage vidéo : FFmpeg (LGPL), interface : Qt (LGPL).");
}

void Viewer::StartUpdateCheck(bool manual) {
    if (updateCheckRunning_) return;
    updateCheckRunning_ = true;
    CheckForUpdate(&net_, [this, manual](const UpdateInfo& info) { OnUpdateResult(info, manual); });
}

void Viewer::OnUpdateResult(const UpdateInfo& info, bool manual) {
    updateCheckRunning_ = false;
    if (!info.ok) {
        if (manual) QMessageBox::warning(this, APP_NAME, "Impossible de vérifier les mises à jour : " + info.error);
        return;
    }
    if (!info.available) {
        if (manual) QMessageBox::information(this, APP_NAME, "Tu as la dernière version (" APP_VERSION ").");
        return;
    }
    if (!manual && info.version == settings_.skippedVersion) return;

    QMessageBox box(this);
    box.setWindowTitle(APP_NAME);
    box.setIcon(QMessageBox::Information);
    box.setText("Mise à jour disponible");
    box.setInformativeText("La version " + info.version + " est disponible (tu as la " APP_VERSION ").");
    QPushButton* now = box.addButton("Mettre à jour maintenant", QMessageBox::AcceptRole);
    box.addButton("Plus tard", QMessageBox::RejectRole);
    QPushButton* skip = manual ? nullptr : box.addButton("Ignorer cette version", QMessageBox::DestructiveRole);
    box.setDefaultButton(now);
    box.exec();
    if (skip && box.clickedButton() == skip) {
        settings_.skippedVersion = info.version;
        SaveSettings(settings_);
        return;
    }
    if (box.clickedButton() != now) return;

    QApplication::setOverrideCursor(Qt::WaitCursor);
    status_ = "Téléchargement de la version " + info.version + "…";
    update();
    InstallUpdate(&net_, info, [this](const QString& exe, const QString& error) {
        QApplication::restoreOverrideCursor();
        status_.clear();
        update();
        if (exe.isEmpty()) {
            QMessageBox::critical(this, APP_NAME, "La mise à jour a échoué : " + error);
            return;
        }
        // Restart on the new version.
        if (!isFullScreen()) settings_.geometry = saveGeometry();
        SaveSettings(settings_);
        StopStreaming();
        if (g_server) g_server->close();  // the new process takes over the instance socket
        QProcess::startDetached(exe, {"--updated"});
        QApplication::quit();
    });
}

}  // namespace

int main(int argc, char** argv) {
    // Desktop integration (used by the install script), before any window exists.
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--install-desktop") return InstallDesktopEntry() ? 0 : 1;
        if (a == "--uninstall") return Uninstall() ? 0 : 1;
        if (a == "--version") { std::printf("%s %s\n", APP_NAME, APP_VERSION); return 0; }
    }
    bool updated = false;
    for (int i = 1; i < argc; i++) if (std::string(argv[i]) == "--updated") updated = true;

    QApplication::setAttribute(Qt::AA_ShareOpenGLContexts);   // wanted by Qt WebEngine, which may be loaded later
    QApplication app(argc, argv);
    QApplication::setApplicationName(APP_NAME);
    QApplication::setApplicationVersion(APP_VERSION);
    QApplication::setDesktopFileName(kDesktopId);  // Wayland app id: matches the menu entry and its icon
    QApplication::setWindowIcon(QIcon(":/hiboudenuitdvr.png"));

    // One instance per user is enough: a second launch shows the first one.
    QString serverName = QString(APP_NAME "-%1").arg(getuid());
    {
        QLocalSocket probe;
        probe.connectToServer(serverName);
        if (!updated && probe.waitForConnected(500)) {
            probe.write("show\n");
            probe.waitForBytesWritten(500);
            return 0;
        }
    }
    QLocalServer server;
    QLocalServer::removeServer(serverName);  // stale socket of a crashed instance, or the one being replaced
    server.listen(serverName);
    g_server = &server;

    Viewer viewer;
    QObject::connect(&server, &QLocalServer::newConnection, &viewer, [&] {
        while (QLocalSocket* s = server.nextPendingConnection()) s->deleteLater();
        if (viewer.isMinimized()) viewer.showNormal();
        viewer.raise();
        viewer.activateWindow();
    });
    viewer.Start();
    return app.exec();
}

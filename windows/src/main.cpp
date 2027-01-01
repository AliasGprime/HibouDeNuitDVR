// HibouDeNuitDVR for Windows: portable live viewer for the Swann SWDVR-81250H DVR.
// Same behaviour as the Android app: cameras arranged by a layout (grid, order, large cameras),
// several named layouts chosen automatically for horizontal/vertical screens, on-screen layout
// editor, click a camera for full view, only displayed cameras are requested from the DVR,
// automatic reconnection, update check on GitHub.
#include "add_dialog.h"
#include "dvr_client.h"
#include "layout.h"
#include "ptz_client.h"
#include "relayed_dvr.h"
#include "relay_merge.h"
#include "settings.h"
#include "settings_dialog.h"
#include "stream_view.h"
#include "tapo_panel.h"
#include "updater.h"
#include "util.h"
#include "video_channel.h"

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <d2d1.h>
#include <dwrite.h>
#include <mfapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

#ifndef APP_VERSION
#define APP_VERSION L"0.0.0"
#endif

using Microsoft::WRL::ComPtr;

namespace {

enum MenuId {
    ID_SETTINGS = 1, ID_FULLSCREEN, ID_CHECK_UPDATES, ID_ABOUT, ID_QUIT, ID_EDIT_LAYOUT,
    ID_NEW_LAYOUT, ID_RENAME_LAYOUT, ID_DELETE_LAYOUT, ID_PERF_SETTINGS, ID_CAMERAS, ID_REFRESH_STREAM, ID_WHOLE_PICTURE,
    ID_LAYOUT_BASE = 1000,   // + layout index
    ID_TURNS_BASE = 3500,    // + channel * kPictureTurns + quarter turns
    ID_FORMAT_BASE = 3000,   // + (channel + 1) * kPictureFormats + format; channel -1 = all
    ID_ADD_CAMERA = 2000,    // + channel (or kPerfWidget)
};

// Edit-mode toolbar buttons.
enum ToolId { TB_NONE = 0, TB_LAYOUT, TB_COLS_MINUS, TB_COLS_PLUS, TB_ROWS_MINUS, TB_ROWS_PLUS, TB_ORIENT, TB_RESET, TB_DONE };

struct ToolItem {
    ToolId id;
    std::wstring text;
    D2D1_RECT_F rect;
};

struct Tile {
    ComPtr<ID2D1Bitmap> bitmap;
    std::vector<uint8_t> scratch;
    int picW = 0, picH = 0;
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

std::wstring TileName(int channel) {
    return channel == kPerfWidget ? L"Performances" : L"Caméra " + std::to_wstring(channel + 1);
}

// A name typed by the user, for a menu: "&" underlines a letter there and a tab starts the shortcut column.
std::wstring MenuText(std::wstring s) {
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == L'\t') s[i] = L' ';
        else if (s[i] == L'&') s.insert(i++, 1, L'&');
    }
    return s;
}

D2D1_RECT_F ToF(const RECT& r) { return {float(r.left), float(r.top), float(r.right), float(r.bottom)}; }
bool In(const D2D1_RECT_F& r, POINT p) { return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom; }

class App : public DvrClient::Listener {
public:
    int Run(HINSTANCE inst, int show);

    // DvrClient::Listener (network thread)
    void OnState(DvrClient::State state, const std::wstring& message) override {
        {
            std::lock_guard<std::mutex> g(stateLock_);
            stateMsg_ = message;
        }
        PostMessageW(hwnd_, WM_APP_STATE, WPARAM(state), 0);
    }
    void OnFrame(int channel, std::vector<uint8_t>&& data, bool keyFrame) override {
        if (channel >= 0 && channel < kMaxChannels && channels_[channel]) channels_[channel]->Submit(std::move(data), keyFrame);
    }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Handle(UINT msg, WPARAM wp, LPARAM lp);

    // streaming
    void StartStreaming();
    void StopStreaming();
    void ApplyLayout();
    void OpenSettings();
    void OpenPerfSettings();
    void ManageCameras();              // the window where cameras are added, removed, renamed and set up
    std::vector<CameraRow> CameraRows() const;
    void AddSource(HWND over);         // IP camera, Swann DVR or relay
    void RemoveRows(HWND over, std::vector<int> ids);
    void RenameCamera(HWND over, int channel);
    void OpenIpCam(HWND over, int channel);   // its settings
    void OpenSwann(HWND over);
    static void SetDvr(AppSettings& edited, const DvrConfig& dvr);
    void OpenRelay(HWND over);
    void AskLostPassword();
    void RefreshRelay();                          // what changed on the relay
    void OnRelayCameras(const RelayAnswer& answer, const RelayConfig& asked);
    void ApplySettings(const AppSettings& edited);
    void ApplyStreams(const AppSettings& edited);
    static StreamConfig* FindStream(AppSettings& s, int channel);
    void OpenStream(HWND over, int channel);
    void ToggleFocus(int channel);
    PictureSize FitTile(int channel, double w, double h) const;
    bool CanZoomView() const;
    void ZoomView(double factor, POINT at);
    void ZoomViewStep(double factor);  // around the middle
    void DragView(POINT pt);
    bool PtzShown() const { return Ptz() && !editing_; }
    PtzMove PtzAt(POINT pt);           // on-screen button under the mouse
    void NextPtzSpeed();
    void SetLens(PtzMove lens);
    void SaveLens();
    void PtzHold(PtzMove move);        // turns the camera shown alone until PtzHold(None)
    bool TapoShown() const { return tapoOpen_ && Tapo() && !editing_; }
    void ShowTapo(bool on);
    TapoState TapoNow() const;
    void SetTapo(const std::string& key, const std::string& value);
    TapoPanel TapoLayout();
    D2D1_RECT_F TapoButton() const;    // opens the panel
    bool TapoPress(POINT pt);          // false: not on the panel nor on its button
    void TapoDrag(POINT pt);
    void DrawTapo();

    // layouts
    CameraLayout& Layout() { return settings_.layouts.Current(); }
    void SelectLayout(int index);
    void CheckOrientation();
    void SetEditing(bool on);
    void LayoutMenu(POINT screenPt);
    void NewLayout();
    void RenameLayout();
    void DeleteLayout();
    void OnToolbar(ToolId id);
    void OnEditMouseDown(POINT pt);
    void OnEditMouseUp(POINT pt);
    void AddCameraMenu(int col, int row);

    // streams (YouTube, Angelcam)
    std::wstring NameOf(int channel) const;
    bool AddStream(HWND over, AppSettings& edited, StreamConfig stream);
    std::vector<StreamViews::Place> StreamPlaces();
    void UpdateStreams();
    void DrawStream(int channel, const D2D1_RECT_F& r);

    // window
    void ToggleFullscreen();
    void ShowMenu(POINT screenPt, int channel = -1);   // channel: camera under the mouse
    void SetFormat(int channel, int format);           // channel -1: all the cameras
    void SetTurns(int channel, int turns);
    void DrawPicture(ID2D1Bitmap* picture, const D2D1_RECT_F& r, int turns, float opacity = 1);
    void StartUpdateCheck(bool manual);
    void OnUpdateResult(UpdateInfo* info, bool manual);
    void SaveWindowPlacement();

    // geometry
    RECT Client() const { RECT rc; GetClientRect(hwnd_, &rc); return rc; }
    RECT View() const;                 // room of the camera shown alone: beside the panel if the window is wide enough
    D2D1_RECT_F GridArea();
    D2D1_RECT_F CellRect(int col, int row, int w, int h);
    bool CellAt(POINT pt, int& col, int& row);
    int ChannelAt(POINT pt);
    D2D1_RECT_F RemoveButton(const D2D1_RECT_F& tile) const;
    D2D1_RECT_F ResizeHandle(const D2D1_RECT_F& tile) const;
    std::vector<ToolItem> Toolbar(float& height);
    float Dp(float v) const { return v * float(dpi_) / 96.f; }

    // rendering
    bool CreateDeviceResources();
    void DiscardDeviceResources();
    void EnsureFormats();
    void UpdateBitmaps();
    void Render();
    void DrawTile(int channel, const D2D1_RECT_F& r);
    void DrawPerf(const D2D1_RECT_F& r);
    void DrawEditOverlay();
    void DrawPtz();

    HWND hwnd_ = nullptr;
    int dpi_ = 96;
    AppSettings settings_;
    std::unique_ptr<RelayedDvr> client_;
    bool ViaRelay(int ch) { return IsIpCamera(ch) ? Ip(ch).client && Ip(ch).client->ViaRelay() : client_ && client_->ViaRelay(ch); }
    std::array<std::unique_ptr<VideoChannel>, kMaxChannels> channels_;
    struct IpCam {
        std::unique_ptr<RtspClient> client;   // feeds its channel
        std::unique_ptr<PtzClient> ptz;       // turns it and changes its lens (XiongMai only)
        std::unique_ptr<TapoClient> tapo;     // its picture settings (Tapo only)
        std::wstring status;                  // shown in its cell, empty = playing
        std::wstring error;                   // of the last move
    };
    std::array<IpCam, kMaxIpCameras> ipCams_;   // by slot; declared after channels_: stopped first
    IpCam& Ip(int channel) { return ipCams_[size_t(channel - kIpCamera)]; }
    PtzClient* Ptz() const { return IsIpCamera(focused_) ? ipCams_[size_t(focused_ - kIpCamera)].ptz.get() : nullptr; }   // of the camera shown alone
    TapoClient* Tapo() const { return IsIpCamera(focused_) ? ipCams_[size_t(focused_ - kIpCamera)].tapo.get() : nullptr; }
    bool tapoOpen_ = false;
    float tapoScroll_ = 0;
    bool tapoReboot_ = false;
    std::string tapoTrack_;            // setting whose slider is held
    PtzClient* turning_ = nullptr;     // camera that PtzHold is turning
    PtzMove ptzHeld_ = PtzMove::None;
    ULONGLONG ptzHeldAt_ = 0;
    WPARAM ptzKey_ = 0;                // key holding the move, 0 = mouse
    ULONGLONG ptzMouseAt_ = 0;         // the buttons hide when the mouse rests
    std::array<Tile, kMaxChannels> tiles_;
    std::unique_ptr<StreamViews> streams_;
    std::vector<StreamViews::Place> streamPlaces_;   // as last given to streams_
    bool streamsPosted_ = false;
    PerfMonitor perf_;                 // "Performances" widget
    std::set<int> streaming_;          // channels currently requested from the DVR
    int focused_ = -1;                 // channel shown alone, -1 = layout
    ViewZoom Zoom(int channel) const { return ZoomOf(settings_.zooms, channel); }   // digital zoom
    bool viewDown_ = false, viewDrag_ = false;   // button held on the enlarged picture, and moving it
    POINT viewAt_ = {};
    int landscape_ = -1;               // last known window orientation (1 = landscape)
    std::atomic<bool> redrawPending_{false};

    // layout editor
    bool editing_ = false;
    enum class Drag { None, Move, Resize } drag_ = Drag::None;
    int dragChannel_ = -1;
    POINT dragStart_ = {}, dragNow_ = {};
    bool swallowUp_ = false;           // mouse-down already handled (button, menu): ignore its release

    bool relayAsked_ = false;          // an answer is on its way
    ULONGLONG relayNext_ = 0;          // when to ask the relay for its cameras again

    std::mutex stateLock_;
    std::wstring stateMsg_;
    std::wstring status_;      // connection status overlay, empty = hidden

    bool fullscreen_ = false;
    WINDOWPLACEMENT savedPlacement_ = {sizeof(WINDOWPLACEMENT)};
    bool updateCheckRunning_ = false;

    ComPtr<ID2D1Factory> d2d_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<ID2D1HwndRenderTarget> rt_;
    ComPtr<ID2D1SolidColorBrush> white_, green_, shadow_, panel_, red_, accent_, ghost_, okFill_, badFill_, button_, dim_, perfBrush_;
    ComPtr<ID2D1StrokeStyle> dash_;
    ComPtr<IDWriteTextFormat> labelFmt_, sideFmt_, headFmt_, fpsFmt_, statusFmt_, iconFmt_, toolFmt_, hintFmt_, bigFmt_;
    int fmtDpi_ = 0;
    ComPtr<IDWriteTextFormat> perfLeft_, perfRight_;   // widget rows, at size perfFont_
    float perfFont_ = 0;
};

App* g_app = nullptr;

// ---------------------------------------------------------------- streaming

void App::StartStreaming() {
    focused_ = -1;
    for (int ch : EnabledChannels(settings_)) {
        channels_[ch] = std::make_unique<VideoChannel>(hwnd_, &redrawPending_);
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
                {
                    std::lock_guard<std::mutex> g(stateLock_);
                    if (state == RtspClient::State::Connected) cam.status.clear();
                    else if (state != RtspClient::State::Connecting) cam.status = FromUtf8(message);
                    else if (cam.status.empty()) cam.status = L"Connexion…";
                }
                PostMessageW(hwnd_, WM_APP_REDRAW, 0, 0);
            },
            [this, ch = config.channel](std::vector<uint8_t>&& data, bool keyFrame, bool h265) {
                channels_[ch]->Submit(std::move(data), keyFrame, h265);
            },
            settings_.relay);
        if (config.Kind() == IpCamKind::Tapo)
            cam.tapo = std::make_unique<TapoClient>(config, [this, ch = config.channel](bool restart) {
                PostMessageW(hwnd_, restart ? WM_APP_REOPEN : WM_APP_REDRAW, WPARAM(ch), 0);
            });
        if (config.Kind() != IpCamKind::XiongMai) continue;
        cam.ptz = std::make_unique<PtzClient>(config, [this, &cam](const std::string& error) {
            {
                std::lock_guard<std::mutex> g(stateLock_);
                cam.error = FromUtf8(error);
            }
            PostMessageW(hwnd_, WM_APP_REDRAW, 0, 0);
        });
        cam.ptz->SetSpeed(settings_.ptzSpeed);
        cam.ptz->Known(config.lens == 1 ? PtzMove::Wide : config.lens == 2 ? PtzMove::Near : PtzMove::None);
    }
    ApplyLayout();
    if (settings_.dvr.channels > 0) client_->Start();
}

void App::StopStreaming() {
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
    for (auto& t : tiles_) { t.bitmap.Reset(); t.scratch.clear(); t.fps = t.rxFps = 0; t.lastBytes = 0; t.bytes = {}; t.seconds = 0; }
    streaming_.clear();
}

// Requests from the DVR exactly the cameras that are visible (the layout's, or the focused one).
void App::ApplyLayout() {
    viewDown_ = viewDrag_ = false;
    if (!PtzShown()) PtzHold(PtzMove::None);
    if (!Tapo()) tapoOpen_ = false;
    else ptzMouseAt_ = GetTickCount64();         // shows where the settings are
    std::set<int> want;
    if (focused_ >= 0) want.insert(focused_);
    else for (const auto& c : Layout().cells) want.insert(c.channel);
    want.erase(kPerfWidget);
    want.erase(want.lower_bound(kStreamBase), want.end());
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
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::OpenSettings() {
    AppSettings edited = settings_;
    if (!ShowSettingsDialog(hwnd_, edited)) return;
    UpdateLayouts(settings_, edited);
    ApplySettings(edited);
}

void App::OpenPerfSettings() {
    PerfConfig edited = settings_.perf;
    if (!ShowPerfDialog(hwnd_, edited)) return;
    settings_.perf = edited;
    SaveSettings(settings_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::ApplySettings(const AppSettings& edited) {
    StopStreaming();
    settings_ = edited;
    SaveSettings(settings_);
    StartStreaming();
}

void App::ManageCameras() {
    CameraActions a;
    a.rows = [this] { return CameraRows(); };
    a.add = [this](HWND over) { AddSource(over); };
    a.remove = [this](HWND over, const std::vector<int>& ids) { RemoveRows(over, ids); };
    a.rename = [this](HWND over, int id) { RenameCamera(over, id); };
    a.settings = [this](HWND over, int id) { id == kRelayRow ? OpenRelay(over) : IsStream(id) ? OpenStream(over, id) : IsIpCamera(id) ? OpenIpCam(over, id) : OpenSwann(over); };
    a.hide = [this](const std::vector<int>& ids, bool hide) {
        AppSettings edited = settings_;
        AppSettings before = settings_;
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
    ShowCameraManager(hwnd_, a);
}

std::vector<CameraRow> App::CameraRows() const {
    std::vector<CameraRow> rows;
    const wchar_t* via = settings_.relay.Used() ? L"  ·  relais" : L"";
    for (int ch = 0; ch < settings_.dvr.channels; ch++)
        if (!settings_.dvrRemoved.count(ch))
            rows.push_back({ch, NameOf(ch), L"DVR Swann, n° " + std::to_wstring(ch + 1) + (settings_.dvrFromRelay ? via : L""), settings_.dvr.disabled.count(ch) > 0});
    for (const auto& c : settings_.ipCams) {
        const wchar_t* kind = c.Kind() == IpCamKind::Tapo ? L"Tapo" : c.Kind() == IpCamKind::XiongMai ? L"iCSee" : L"Caméra IP";
        rows.push_back({c.channel, NameOf(c.channel), kind + (L"  ·  " + FromUtf8(c.host)) + (c.fromRelay ? via : L""), !c.Shown()});
    }
    for (const auto& c : settings_.streams)
        rows.push_back({c.channel, NameOf(c.channel), IsAngelcam(c.video) ? L"Stream live  ·  Angelcam" : L"Stream live  ·  YouTube", c.hidden});
    if (!settings_.relay.host.empty())
        rows.push_back({kRelayRow, L"[ Relais ]", FromUtf8(settings_.relay.host) + (settings_.relay.enabled ? L"" : L"  ·  non utilisé")});
    return rows;
}

void App::AddSource(HWND over) {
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
    std::wstring tell;
    if (form.source == Source::IpCamera) {
        if (!IsIpCamera(form.cam.channel)) {
            MessageBoxW(over, L"Il n'y a plus de place pour une caméra IP de plus.", APP_NAME, MB_ICONWARNING);
            return;
        }
        if (std::any_of(edited.ipCams.begin(), edited.ipCams.end(), [&](const IpCamConfig& c) { return c.host == form.cam.host && c.port == form.cam.port; }) &&
            MessageBoxW(over, L"Une caméra avec cette adresse est déjà dans la liste. L'ajouter quand même ?", APP_NAME, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
        edited.ipCams.push_back(form.cam);
        std::sort(edited.ipCams.begin(), edited.ipCams.end(), [](const IpCamConfig& a, const IpCamConfig& b) { return a.channel < b.channel; });
    } else if (form.source == Source::Stream) {
        if (AddStream(over, edited, form.stream)) ApplyStreams(edited);
        return;
    } else if (form.source == Source::Swann) {
        SetDvr(edited, form.dvr);
    } else {
        const size_t before = EnabledChannels(settings_).size();
        edited.relay = form.relay;
        edited.relayRemoved.clear();                       // all of them, also those removed before
        for (const RelayCamera& c : form.cameras)
            if (c.IsDvr() && edited.dvr.host == FromUtf8(c.host)) {
                for (int ch : edited.dvrRemoved) edited.dvr.disabled.erase(ch);
                edited.dvrRemoved.clear();
            }
        MergeRelayCameras(edited, form.cameras);
        const int added = int(EnabledChannels(edited).size()) - int(before);
        if (form.cameras.empty()) tell = L"Le relais est ajouté, mais aucune caméra n'est réglée sur lui pour l'instant. Elles apparaîtront ici toutes seules.";
        else if (added <= 0) tell = L"Le relais est ajouté. Ses caméras étaient déjà dans la liste : elles passent maintenant par lui.";
        for (const RelayCamera& c : form.cameras)
            if (c.IsDvr() && edited.dvr.host != FromUtf8(c.host))
                tell += std::wstring(tell.empty() ? L"" : L"\n\n") + L"Le relais a aussi un DVR Swann (" + FromUtf8(c.host) + L"), mais l'application en a déjà un à une autre adresse (" +
                        edited.dvr.host + L") et n'en accepte qu'un. Supprime les caméras de l'ancien, puis ajoute de nouveau le relais.";
        relayNext_ = GetTickCount64() + 300000;
    }
    UpdateLayouts(settings_, edited);
    ApplySettings(edited);
    if (!tell.empty()) MessageBoxW(over, tell.c_str(), APP_NAME, MB_ICONINFORMATION);
}

void App::RemoveRows(HWND over, std::vector<int> ids) {
    AppSettings edited = settings_;
    const bool relay = !ids.empty() && ids.back() == kRelayRow;
    if (relay) ids.pop_back();
    if (!ids.empty()) {
        std::wstring q = ids.size() == 1 ? L"Supprimer « " + NameOf(ids[0]) + L" » de l'application ?" : L"Supprimer les " + std::to_wstring(ids.size()) + L" éléments choisis de l'application ?";
        if (!relay) {
            const bool viaRelay = std::any_of(ids.begin(), ids.end(), [&](int ch) { const IpCamConfig* c = FindIpCam(settings_, ch); return c ? c->fromRelay : ch < kIpCamera && settings_.dvrFromRelay; });
            if (viaRelay) q += L"\n\nLe relais, lui, les garde. Pour les remettre ici : Ajouter → Un relais.";
            else if (ids[0] < kIpCamera && int(ids.size()) < settings_.dvr.channels - int(settings_.dvrRemoved.size())) q += L"\n\nPour remettre une caméra du DVR : Ajouter → Un DVR Swann.";
        }
        if (MessageBoxW(over, q.c_str(), APP_NAME, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
        for (int ch : ids) {
            if (!IsStream(ch)) { RemoveCamera(edited, ch); continue; }
            edited.streams.erase(edited.streams.begin() + (FindStream(edited, ch) - edited.streams.data()));
            edited.zooms.erase(ch);
        }
    }
    if (relay) {
        const auto left = [&] { return edited.dvrFromRelay || std::any_of(edited.ipCams.begin(), edited.ipCams.end(), [](const IpCamConfig& c) { return c.fromRelay; }); };
        int keep = IDYES;
        if (left())
            keep = MessageBoxW(over, L"Le relais va être supprimé. Garder ses caméras dans l'application ?\n\n"
                                     L"Oui : elles restent, et l'application se connecte directement à elles.\nNon : elles sont supprimées avec lui.",
                               APP_NAME, MB_YESNOCANCEL | MB_ICONQUESTION);
        else if (ids.empty())
            keep = MessageBoxW(over, L"Supprimer le relais de l'application ?", APP_NAME, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES ? IDYES : IDCANCEL;
        if (keep != IDYES && keep != IDNO) return;
        RemoveRelay(edited, keep == IDYES);
    }
    UpdateLayouts(settings_, edited);
    if (!relay && std::all_of(ids.begin(), ids.end(), IsStream)) ApplyStreams(edited);
    else ApplySettings(edited);
}

void App::RenameCamera(HWND over, int channel) {
    std::wstring name = NameOf(channel);
    if (!PromptText(over, L"Renommer la caméra", L"Nom de la caméra :", name)) return;
    const std::string text = ToUtf8(name.substr(0, 40));
    if (StreamConfig* s = FindStream(settings_, channel)) s->name = name.substr(0, 40);
    else if (IpCamConfig* c = FindIpCam(settings_, channel)) c->name = text;
    else if (name == TileName(channel)) settings_.dvrNames.erase(channel);
    else settings_.dvrNames[channel] = text;
    SaveSettings(settings_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

StreamConfig* App::FindStream(AppSettings& s, int channel) {
    for (auto& c : s.streams) if (c.channel == channel) return &c;
    return nullptr;
}

void App::OpenStream(HWND over, int channel) {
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

void App::OpenIpCam(HWND over, int channel) {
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
void App::SetDvr(AppSettings& edited, const DvrConfig& dvr) {
    edited.dvr = dvr;
    for (int ch = dvr.channels; ch < 16; ch++) ForgetCamera(edited, ch);
    for (auto it = edited.dvrRemoved.begin(); it != edited.dvrRemoved.end();)      // shown again, or beyond the last one
        it = *it < dvr.channels && dvr.disabled.count(*it) ? std::next(it) : edited.dvrRemoved.erase(it);
}

void App::OpenSwann(HWND over) {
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

void App::OpenRelay(HWND over) {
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

// The settings came from another PC or account: their passwords cannot be read here. That of the relay gives the others.
void App::AskLostPassword() {
    if (!settings_.lostPassword) return;
    settings_.lostPassword = false;
    if (settings_.relay.Used() && settings_.relay.password.empty()) OpenRelay(hwnd_);
    else if (settings_.dvr.channels > 0 && !settings_.dvrFromRelay) OpenSwann(hwnd_);
}

void App::RefreshRelay() {
    if (relayAsked_ || !settings_.relay.Used() || GetTickCount64() < relayNext_) return;
    relayAsked_ = true;
    std::thread([hwnd = hwnd_, relay = settings_.relay] {
        auto* a = new std::pair<RelayAnswer, RelayConfig>(AskRelay(relay), relay);
        if (!PostMessageW(hwnd, WM_APP_RELAY, 0, (LPARAM)a)) delete a;
    }).detach();
}

void App::OnRelayCameras(const RelayAnswer& answer, const RelayConfig& asked) {
    relayAsked_ = false;
    if (!(asked == settings_.relay)) { relayNext_ = 0; return; }
    // A relay too old to answer, or a wrong password: no use asking often.
    const bool away = answer.result == RelayAnswer::Absent || answer.result == RelayAnswer::Failed;
    relayNext_ = GetTickCount64() + (away ? 30000 : answer.result == RelayAnswer::Ok ? 300000 : 3600000);
    if (answer.result != RelayAnswer::Ok) return;
    if (!IsWindowEnabled(hwnd_) || editing_) { relayNext_ = GetTickCount64() + 10000; return; }   // not under an open window
    AppSettings edited = settings_;
    if (!MergeRelayCameras(edited, answer.cameras)) return;
    UpdateLayouts(settings_, edited);
    ApplySettings(edited);
}

void App::ToggleFocus(int channel) {
    if (!client_ || channel < 0) return;
    focused_ = focused_ < 0 ? channel : -1;
    if (focused_ < 0) SaveSettings(settings_);   // what is enlarged stays so
    ApplyLayout();
}

// The picture of a camera in a cell of this size.
PictureSize App::FitTile(int channel, double w, double h) const {
    if (IsStream(channel)) return FitPicture(0, 16.0 / 9, w, h);
    const Tile& t = tiles_[channel];
    // Analog 4:3 cameras in a CIF frame: display at 4:3, centered.
    // The IP cameras are 16:9, also when their small stream is squeezed into a 4:3 frame (704x480).
    const double ratio = !IsIpCamera(channel) ? 4.0 / 3 : t.picH > 0 && t.picW > 720 ? double(t.picW) / t.picH : 16.0 / 9;
    return FitTurnedPicture(settings_.formats[channel], settings_.turns[channel], ratio, w, h);
}

bool App::CanZoomView() const { return focused_ >= 0 && focused_ != kPerfWidget && !editing_; }

void App::ZoomView(double factor, POINT at) {
    if (!CanZoomView()) return;
    const RECT rc = View();
    const double w = rc.right, h = rc.bottom;
    if (w < 4 || h < 4) return;
    settings_.zooms[focused_].Zoom(factor, at.x - w / 2, at.y - h / 2, FitTile(focused_, w, h), w, h);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::ZoomViewStep(double factor) {
    const RECT rc = View();
    ZoomView(factor, {rc.right / 2, rc.bottom / 2});
}

// Mouse moved with the button held on the enlarged picture.
void App::DragView(POINT pt) {
    const int dx = pt.x - viewAt_.x, dy = pt.y - viewAt_.y;
    if (!viewDrag_ && std::abs(dx) < Dp(4) && std::abs(dy) < Dp(4)) return;   // still a click
    viewDrag_ = true;
    viewAt_ = pt;
    const RECT rc = View();
    if (rc.right < 4 || rc.bottom < 4) return;
    settings_.zooms[focused_].Move(dx, dy, FitTile(focused_, rc.right, rc.bottom), rc.right, rc.bottom);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

PtzMove App::PtzAt(POINT pt) {
    RECT rc = Client();
    if (PtzShown())
        for (const auto& b : PtzButtons(float(rc.right), float(rc.bottom), Dp(1)))
            if (In({b.x, b.y, b.x + b.size, b.y + b.size}, pt)) return b.move;
    return PtzMove::None;
}

// Fast, slow, fine, then fast again.
void App::NextPtzSpeed() {
    settings_.ptzSpeed = (settings_.ptzSpeed + kPtzSpeeds - 1) % kPtzSpeeds;
    for (auto& c : ipCams_) if (c.ptz) c.ptz->SetSpeed(settings_.ptzSpeed);
    SaveSettings(settings_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::PtzHold(PtzMove move) {
    if (move == ptzHeld_) return;
    ptzHeld_ = move;
    if (move == PtzMove::None) ptzKey_ = 0;
    // + and - enlarge the picture here, a little at once and then smoothly; the arrows turn the camera.
    const bool zoom = move == PtzMove::ZoomIn || move == PtzMove::ZoomOut;
    if (zoom) {
        ZoomViewStep(move == PtzMove::ZoomIn ? 1.15 : 1 / 1.15);
        ptzHeldAt_ = GetTickCount64();
        SetTimer(hwnd_, 2, 30, nullptr);
    } else {
        KillTimer(hwnd_, 2);
    }
    // The camera that was turning is the one to stop: another tile may be on screen by now.
    if (turning_) turning_->Move(PtzMove::None);
    turning_ = zoom || move == PtzMove::None ? nullptr : Ptz();
    if (turning_) turning_->Move(TurnMove(move, settings_.turns[focused_]));
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// Remembers the lens for the next time, once it is in place (not known while it changes).
void App::SaveLens() {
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

void App::SetLens(PtzMove lens) {
    if (!Ptz()) return;
    Ptz()->Lens(lens);
    SaveLens();
    ptzMouseAt_ = GetTickCount64();
    settings_.zooms.erase(focused_);             // another picture: start from the whole of it
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// ---------------------------------------------------------------- settings of a Tapo camera

RECT App::View() const {
    RECT rc = Client();
    const LONG panel = LONG(TapoPanelWidth(float(rc.right), Dp(1)));
    if (TapoShown() && rc.right > panel * 2) rc.right -= panel;
    return rc;
}

void App::ShowTapo(bool on) {
    if (on && !Tapo()) return;
    tapoOpen_ = on;
    tapoTrack_.clear();
    ptzMouseAt_ = GetTickCount64();
    if (on) Tapo()->Open();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// What the camera says, and what the app does by itself.
TapoState App::TapoNow() const {
    TapoState state = Tapo()->State();
    if (state.ready) state.values[kTapoLight].value = std::to_string(settings_.Light(focused_));
    return state;
}

void App::SetTapo(const std::string& key, const std::string& value) {
    if (key != kTapoLight) { Tapo()->Set(key, value); return; }
    const int light = std::clamp(std::atoi(value.c_str()), 0, 100);
    settings_.lights[focused_] = light == 50 ? 0 : light + 1;
    if (channels_[focused_]) channels_[focused_]->light = light;
}

TapoPanel App::TapoLayout() {
    const RECT rc = Client();
    const TapoState state = TapoNow();
    TapoPanel p = LayoutTapoPanel(state, float(rc.right), float(rc.bottom), Dp(1), tapoScroll_);
    if (tapoScroll_ <= p.overflow || !state.ready) return p;
    tapoScroll_ = p.overflow;                    // the window has grown
    return LayoutTapoPanel(state, float(rc.right), float(rc.bottom), Dp(1), tapoScroll_);
}

D2D1_RECT_F App::TapoButton() const {
    const RECT rc = View();
    return {rc.right - Dp(188), rc.bottom - Dp(48), rc.right - Dp(8), rc.bottom - Dp(8)};
}

bool App::TapoPress(POINT pt) {
    if (!Tapo() || editing_) return false;
    if (!TapoShown()) {
        if (!In(TapoButton(), pt)) return false;
        ShowTapo(true);
        return true;
    }
    const TapoPanel p = TapoLayout();
    if (pt.x < p.x) return false;
    if (const TapoItem* i = p.At(float(pt.x), float(pt.y))) {
        if (i->kind == TapoItem::Close) ShowTapo(false);
        else if (i->kind == TapoItem::Restore) { Tapo()->Restore(); SetTapo(kTapoLight, "50"); }
        else if (i->kind == TapoItem::Reboot) tapoReboot_ = true;   // asked once the button is released
        else if (i->kind == TapoItem::Button) SetTapo(i->key, i->value);
        else { tapoTrack_ = i->key; TapoDrag(pt); }
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

void App::TapoDrag(POINT pt) {
    if (!TapoShown()) return;
    for (const TapoItem& i : TapoLayout().items)
        if (i.kind == TapoItem::Track && i.key == tapoTrack_) {
            const std::string v = TapoTrackValue(TapoNow(), i, float(pt.x));
            if (!v.empty()) SetTapo(i.key, v);
        }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::DrawTapo() {
    if (!TapoShown()) {
        if (GetTickCount64() - ptzMouseAt_ > 4000) return;
        const D2D1_RECT_F r = TapoButton();
        const std::wstring text = L"Réglages de la caméra";
        rt_->FillRoundedRectangle(D2D1::RoundedRect(r, Dp(6), Dp(6)), panel_.Get());
        rt_->DrawText(text.c_str(), UINT32(text.size()), toolFmt_.Get(), r, white_.Get());
        return;
    }
    const TapoPanel p = TapoLayout();
    const RECT rc = Client();
    rt_->FillRectangle({p.x, 0, float(rc.right), p.h}, shadow_.Get());
    for (size_t n = 0; n < p.items.size(); n++) {
        const TapoItem& i = p.items[n];
        if (n == p.fixed) rt_->PushAxisAlignedClip({p.x, p.listTop, float(rc.right), p.h}, D2D1_ANTIALIAS_MODE_ALIASED);
        const D2D1_RECT_F r = {i.x, i.y, i.x + i.w, i.y + i.h};
        const std::wstring text = FromUtf8(i.text);
        IDWriteTextFormat* fmt = hintFmt_.Get();
        ID2D1Brush* brush = white_.Get();
        if (i.kind == TapoItem::Button || i.kind >= TapoItem::Close)
            rt_->FillRoundedRectangle(D2D1::RoundedRect(r, Dp(5), Dp(5)), i.on ? accent_.Get() : button_.Get());
        else if (i.kind == TapoItem::Track) {
            const float y = (r.top + r.bottom) / 2, x = r.left + i.fill * i.w;
            rt_->DrawLine({r.left, y}, {r.right, y}, dim_.Get(), Dp(3));
            rt_->DrawLine({r.left, y}, {x, y}, accent_.Get(), Dp(3));
            rt_->FillEllipse(D2D1::Ellipse({x, y}, Dp(7), Dp(7)), white_.Get());
        } else if (i.kind != TapoItem::Value) {
            fmt = i.kind == TapoItem::Label || i.kind == TapoItem::Status ? sideFmt_.Get() : headFmt_.Get();
            if (i.kind == TapoItem::Group) brush = accent_.Get();
            if (i.on) brush = red_.Get();
        }
        rt_->DrawText(text.c_str(), UINT32(text.size()), fmt, r, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    if (p.items.size() > p.fixed) rt_->PopAxisAlignedClip();
    if (p.overflow > 0) {                        // where the list stands
        const float room = p.h - p.listTop, size = room * room / (room + p.overflow), top = p.listTop + (room - size) * tapoScroll_ / p.overflow;
        rt_->FillRectangle({float(rc.right) - Dp(5), top, float(rc.right) - Dp(1), top + size}, dim_.Get());
    }
}

// ---------------------------------------------------------------- layouts

void App::SelectLayout(int index) {
    if (index < 0 || index >= int(settings_.layouts.layouts.size())) return;
    settings_.layouts.Select(index);
    focused_ = -1;
    SaveSettings(settings_);
    ApplyLayout();
}

// Switches to the layout tied to the window's orientation when it changes (vertical/horizontal screen).
void App::CheckOrientation() {
    RECT rc = Client();
    if (rc.right <= 0 || rc.bottom <= 0) return;  // minimized
    int landscape = rc.right >= rc.bottom ? 1 : 0;
    if (landscape == landscape_) return;
    landscape_ = landscape;
    if (editing_) return;
    if (settings_.layouts.SelectForOrientation(landscape != 0)) {
        focused_ = -1;
        ApplyLayout();
    }
}

void App::SetEditing(bool on) {
    editing_ = on;
    drag_ = Drag::None;
    if (GetCapture() == hwnd_) ReleaseCapture();
    if (on) focused_ = -1;
    else SaveSettings(settings_);
    ApplyLayout();
}

void App::LayoutMenu(POINT pt) {
    HMENU m = CreatePopupMenu();
    auto& ls = settings_.layouts.layouts;
    for (size_t i = 0; i < ls.size(); i++) {
        std::wstring label = ls[i].name;
        if (ls[i].orientation == Orientation::Landscape) label += L"\t(horizontal)";
        if (ls[i].orientation == Orientation::Portrait) label += L"\t(vertical)";
        AppendMenuW(m, MF_STRING | (int(i) == settings_.layouts.current ? MF_CHECKED : 0), ID_LAYOUT_BASE + i, label.c_str());
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_NEW_LAYOUT, L"Nouvelle disposition…");
    AppendMenuW(m, MF_STRING, ID_RENAME_LAYOUT, L"Renommer…");
    AppendMenuW(m, MF_STRING | (ls.size() <= 1 ? MF_GRAYED : 0), ID_DELETE_LAYOUT, L"Supprimer cette disposition");
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(m);
    if (cmd >= ID_LAYOUT_BASE && cmd < ID_LAYOUT_BASE + int(ls.size())) SelectLayout(cmd - ID_LAYOUT_BASE);
    else if (cmd == ID_NEW_LAYOUT) NewLayout();
    else if (cmd == ID_RENAME_LAYOUT) RenameLayout();
    else if (cmd == ID_DELETE_LAYOUT) DeleteLayout();
}

void App::NewLayout() {
    std::wstring name = L"Disposition " + std::to_wstring(settings_.layouts.layouts.size() + 1);
    if (!PromptText(hwnd_, L"Nouvelle disposition", L"Nom de la nouvelle disposition (copie de l'actuelle) :", name)) return;
    CameraLayout copy = Layout();
    copy.name = name;
    settings_.layouts.layouts.push_back(copy);
    SelectLayout(int(settings_.layouts.layouts.size()) - 1);
}

void App::RenameLayout() {
    std::wstring name = Layout().name;
    if (!PromptText(hwnd_, L"Renommer la disposition", L"Nom de la disposition :", name)) return;
    Layout().name = name;
    SaveSettings(settings_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::DeleteLayout() {
    if (settings_.layouts.layouts.size() <= 1) return;
    std::wstring q = L"Supprimer la disposition « " + Layout().name + L" » ?";
    if (MessageBoxW(hwnd_, q.c_str(), APP_NAME, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
    settings_.layouts.Erase(settings_.layouts.current);
    SelectLayout(settings_.layouts.current);
}

void App::OnToolbar(ToolId id) {
    CameraLayout& l = Layout();
    switch (id) {
    case TB_LAYOUT: {
        float h;
        for (const auto& t : Toolbar(h))
            if (t.id == TB_LAYOUT) {
                POINT p = {LONG(t.rect.left), LONG(t.rect.bottom)};
                ClientToScreen(hwnd_, &p);
                LayoutMenu(p);
            }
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
        RECT rc = Client();
        Orientation shape = rc.right >= rc.bottom ? Orientation::Landscape : Orientation::Portrait;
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

void App::AddCameraMenu(int col, int row) {
    HMENU m = CreatePopupMenu();
    int n = 0;
    for (int ch : PlacedChannels(settings_)) {
        if (Layout().Find(ch)) continue;
        AppendMenuW(m, MF_STRING, ID_ADD_CAMERA + ch, MenuText(NameOf(ch)).c_str());
        n++;
    }
    if (n == 0) AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"Toutes les caméras sont déjà placées");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_CAMERAS, L"Gestion des caméras…");
    if (!Layout().Find(kPerfWidget)) {
        AppendMenuW(m, MF_STRING, ID_ADD_CAMERA + kPerfWidget, L"Widget « Performances »");
    }
    POINT p;
    GetCursorPos(&p);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, hwnd_, nullptr);
    DestroyMenu(m);
    if (cmd == ID_CAMERAS) {
        ManageCameras();
    } else if (cmd >= ID_ADD_CAMERA && cmd < ID_ADD_CAMERA + kStreamBase + kMaxStreams) {
        if (cmd == ID_ADD_CAMERA + kPerfWidget) settings_.perf.enabled = true;
        Layout().cells.push_back({cmd - ID_ADD_CAMERA, col, row, 1, 1});
        ApplyLayout();
    }
}

void App::OnEditMouseDown(POINT pt) {
    swallowUp_ = true;
    float th;
    for (const auto& t : Toolbar(th))
        if (t.id != TB_NONE && In(t.rect, pt)) { OnToolbar(t.id); return; }
    if (pt.y < th) return;
    int ch = ChannelAt(pt);
    if (ch >= 0) {
        const CameraCell* c = Layout().Find(ch);
        D2D1_RECT_F r = CellRect(c->col, c->row, c->w, c->h);
        if (In(RemoveButton(r), pt)) {
            Layout().Remove(ch);
            ApplyLayout();
            return;
        }
        swallowUp_ = false;
        drag_ = In(ResizeHandle(r), pt) ? Drag::Resize : Drag::Move;
        dragChannel_ = ch;
        dragStart_ = dragNow_ = pt;
        SetCapture(hwnd_);
        return;
    }
    int col, row;
    if (CellAt(pt, col, row)) AddCameraMenu(col, row);
}

void App::OnEditMouseUp(POINT pt) {
    Drag drag = drag_;
    drag_ = Drag::None;
    if (GetCapture() == hwnd_) ReleaseCapture();
    CameraLayout& l = Layout();
    CameraCell* src = l.Find(dragChannel_);
    int col, row;
    if (drag == Drag::None || !src || !CellAt(pt, col, row)) { InvalidateRect(hwnd_, nullptr, FALSE); return; }
    if (drag == Drag::Resize) {
        CameraCell n = *src;
        n.w = std::max(1, col - src->col + 1);
        n.h = std::max(1, row - src->row + 1);
        l.Place(n);  // cameras under the enlarged one move to free cells
    } else if (std::abs(pt.x - dragStart_.x) + std::abs(pt.y - dragStart_.y) > Dp(6)) {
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

// ---------------------------------------------------------------- streams

void DrawShadowText(ID2D1RenderTarget* rt, const std::wstring& s, IDWriteTextFormat* fmt, D2D1_RECT_F r,
                    ID2D1Brush* fg, ID2D1Brush* shadow, float off);

std::wstring App::NameOf(int channel) const {
    if (IsIpCamera(channel)) {
        const IpCamConfig* c = FindIpCam(settings_, channel);
        if (c && !c->name.empty()) return FromUtf8(c->name);
        return channel == kIpCamera ? L"Caméra IP" : L"Caméra IP " + std::to_wstring(channel - kIpCamera + 1);
    }
    if (const auto named = settings_.dvrNames.find(channel); named != settings_.dvrNames.end()) return FromUtf8(named->second);
    if (!IsStream(channel)) return TileName(channel);
    for (const auto& s : settings_.streams)
        if (s.channel == channel && !s.name.empty()) return s.name;
        else if (s.channel == channel && !s.title.empty()) return s.title.size() > 60 ? s.title.substr(0, 59) + L"…" : s.title;
    return L"Stream";
}

// In the current layout only: each one has its own.
bool App::AddStream(HWND over, AppSettings& edited, StreamConfig stream) {
    stream.channel = kStreamBase;
    while (FindStream(edited, stream.channel)) stream.channel++;
    if (IsStream(stream.channel)) edited.layouts.Current().Add(stream.channel);
    if (!edited.layouts.Current().Find(stream.channel)) {
        MessageBoxW(over, L"Il n'y a plus de place pour un écran de plus.", APP_NAME, MB_ICONWARNING);
        return false;
    }
    edited.streams.push_back(stream);
    edited.zooms.erase(stream.channel);          // that of a former one
    return true;
}

// Only the streams or the layouts changed: the cameras keep playing.
void App::ApplyStreams(const AppSettings& edited) {
    settings_ = edited;
    if (!editing_) focused_ = -1;
    SaveSettings(settings_);
    ApplyLayout();
}

// The players of the current layout. Those of the other layouts are closed.
std::vector<StreamViews::Place> App::StreamPlaces() {
    std::vector<StreamViews::Place> v;
    const bool minimized = IsIconic(hwnd_) != 0;
    for (const auto& c : Layout().cells) {
        if (!IsStream(c.channel)) continue;
        auto s = std::find_if(settings_.streams.begin(), settings_.streams.end(), [&](const StreamConfig& q) { return q.channel == c.channel; });
        if (s == settings_.streams.end()) continue;
        // Behind a tile shown alone the others keep playing, out of sight: YouTube shows its title and buttons for a
        // few seconds each time a video starts again.
        const bool alone = focused_ == c.channel;
        D2D1_RECT_F r = alone ? ToF(Client()) : CellRect(c.col, c.row, c.w, c.h);
        if (editing_) { r.top += Dp(36); r.bottom -= Dp(28); r.left += Dp(3); r.right -= Dp(3); }   // room for the name and the buttons
        const bool room = r.right - r.left >= 16 && r.bottom - r.top >= 16;
        v.push_back({c.channel, s->video, {LONG(r.left), LONG(r.top), LONG(r.right), LONG(r.bottom)},
                     !minimized && room, drag_ != Drag::None || (focused_ >= 0 && !alone)});
        if (!room) continue;
        const double w = r.right - r.left, h = r.bottom - r.top;
        const PictureSize size = FitTile(c.channel, w, h);
        ViewZoom z = Zoom(c.channel);
        z.Clamp(size, w, h);
        v.back().scale = z.scale;
        v.back().x = z.x * size.boxW / w;
        v.back().y = z.y * size.boxH / h;
    }
    return v;
}

void App::UpdateStreams() {
    streamsPosted_ = false;
    streamPlaces_ = StreamPlaces();
    if (!streams_) {
        if (streamPlaces_.empty()) return;
        streams_ = std::make_unique<StreamViews>(hwnd_, [this] {
            bool renamed = false;
            for (auto& s : settings_.streams) {
                const std::wstring t = streams_ ? streams_->Title(s.channel) : L"";
                if (!t.empty() && t != s.title) { s.title = t; renamed = true; }
            }
            if (renamed) SaveSettings(settings_);
            PostMessageW(hwnd_, WM_APP_REDRAW, 0, 0);
        });
    }
    streams_->Show(streamPlaces_);
}

// What is under the player: its name while editing, and why there is no picture.
void App::DrawStream(int channel, const D2D1_RECT_F& r) {
    if (r.right - r.left < 4 || r.bottom - r.top < 4) return;
    rt_->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
    const float pad = Dp(6);
    if (!settings_.hideText || editing_) {
        const D2D1_RECT_F label = {r.left + pad, r.top + pad / 2, r.right - (editing_ ? Dp(36) : pad), r.top + Dp(26)};
        rt_->PushAxisAlignedClip(label, D2D1_ANTIALIAS_MODE_ALIASED);   // long titles
        DrawShadowText(rt_.Get(), NameOf(channel), labelFmt_.Get(), label, white_.Get(), shadow_.Get(), Dp(1));
        rt_->PopAxisAlignedClip();
    }
    const std::wstring status = streams_ ? streams_->Status(channel) : L"";
    if (!status.empty())
        rt_->DrawText(status.c_str(), UINT32(status.size()), statusFmt_.Get(), {r.left + pad, r.top + Dp(28), r.right - pad, r.bottom - Dp(8)}, white_.Get());
    rt_->PopAxisAlignedClip();
}

// ---------------------------------------------------------------- geometry

D2D1_RECT_F App::GridArea() {
    D2D1_RECT_F a = ToF(Client());
    if (editing_) {
        float h;
        Toolbar(h);
        a.top += h;
        a.bottom -= Dp(28);  // hint line
    }
    return a;
}

D2D1_RECT_F App::CellRect(int col, int row, int w, int h) {
    D2D1_RECT_F a = GridArea();
    const CameraLayout& l = Layout();
    float cw = (a.right - a.left) / float(l.cols), ch = (a.bottom - a.top) / float(l.rows);
    return {std::floor(a.left + cw * col) + 1, std::floor(a.top + ch * row) + 1,
            std::floor(a.left + cw * (col + w)) - 1, std::floor(a.top + ch * (row + h)) - 1};
}

bool App::CellAt(POINT pt, int& col, int& row) {
    D2D1_RECT_F a = GridArea();
    if (!In(a, pt)) return false;
    const CameraLayout& l = Layout();
    col = std::clamp(int((pt.x - a.left) * l.cols / (a.right - a.left)), 0, l.cols - 1);
    row = std::clamp(int((pt.y - a.top) * l.rows / (a.bottom - a.top)), 0, l.rows - 1);
    return true;
}

int App::ChannelAt(POINT pt) {
    if (focused_ >= 0) return focused_;
    int col, row;
    if (!CellAt(pt, col, row)) return -1;
    int i = Layout().IndexAt(col, row);
    return i < 0 ? -1 : Layout().cells[size_t(i)].channel;
}

D2D1_RECT_F App::RemoveButton(const D2D1_RECT_F& r) const {
    float s = Dp(28), m = Dp(4);
    return {r.right - s - m, r.top + m, r.right - m, r.top + m + s};
}

D2D1_RECT_F App::ResizeHandle(const D2D1_RECT_F& r) const {
    float s = Dp(26);
    return {r.right - s, r.bottom - s, r.right, r.bottom};
}

// Lays out the edit toolbar (wrapping on narrow windows); `height` receives its total height.
std::vector<ToolItem> App::Toolbar(float& height) {
    EnsureFormats();
    const CameraLayout& l = Layout();
    const wchar_t* orient = l.orientation == Orientation::Landscape ? L"Écran horizontal"
                          : l.orientation == Orientation::Portrait ? L"Écran vertical" : L"Aucune orientation";
    std::vector<ToolItem> items = {
        {TB_LAYOUT, L"Disposition : " + l.name + L"  ▾", {}},
        {TB_COLS_MINUS, L"−", {}}, {TB_NONE, std::to_wstring(l.cols) + (l.cols > 1 ? L" colonnes" : L" colonne"), {}},
        {TB_COLS_PLUS, L"+", {}},
        {TB_ROWS_MINUS, L"−", {}}, {TB_NONE, std::to_wstring(l.rows) + (l.rows > 1 ? L" rangées" : L" rangée"), {}},
        {TB_ROWS_PLUS, L"+", {}},
        {TB_ORIENT, std::wstring(L"Auto : ") + orient, {}},
        {TB_RESET, L"Réinitialiser", {}},
        {TB_DONE, L"Terminé", {}},
    };
    RECT rc = Client();
    float pad = Dp(6), bh = Dp(32), x = pad, y = pad;
    for (auto& it : items) {
        ComPtr<IDWriteTextLayout> tl;
        DWRITE_TEXT_METRICS m = {};
        if (SUCCEEDED(dwrite_->CreateTextLayout(it.text.c_str(), UINT32(it.text.size()), toolFmt_.Get(), 2000, 100, &tl)))
            tl->GetMetrics(&m);
        float w = std::max(Dp(32), m.widthIncludingTrailingWhitespace + (it.id == TB_NONE ? Dp(8) : Dp(24)));
        if (x + w > rc.right - pad && x > pad) { x = pad; y += bh + pad; }
        it.rect = {x, y, x + w, y + bh};
        x += w + (it.id == TB_LAYOUT || it.id == TB_COLS_PLUS || it.id == TB_ROWS_PLUS ? Dp(14) : Dp(4));
    }
    height = y + bh + pad;
    return items;
}

// ---------------------------------------------------------------- rendering

bool App::CreateDeviceResources() {
    if (rt_) return true;
    RECT rc = Client();
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
    props.dpiX = props.dpiY = 96.f;  // we draw in physical pixels
    // PRESENT_OPTIONS_IMMEDIATELY: do not wait for vsync, a frame is shown as soon as it is decoded.
    if (FAILED(d2d_->CreateHwndRenderTarget(props,
            D2D1::HwndRenderTargetProperties(hwnd_, D2D1::SizeU(rc.right, rc.bottom), D2D1_PRESENT_OPTIONS_IMMEDIATELY),
            &rt_)))
        return false;
    rt_->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &white_);
    rt_->CreateSolidColorBrush(D2D1::ColorF(0.63f, 1.f, 0.63f), &green_);
    rt_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0.8f), &shadow_);
    rt_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0.67f), &panel_);
    rt_->CreateSolidColorBrush(D2D1::ColorF(1.f, 0.45f, 0.45f), &red_);
    rt_->CreateSolidColorBrush(D2D1::ColorF(0.36f, 0.66f, 1.f), &accent_);
    rt_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.22f), &ghost_);
    rt_->CreateSolidColorBrush(D2D1::ColorF(0.3f, 0.85f, 0.4f, 0.35f), &okFill_);
    rt_->CreateSolidColorBrush(D2D1::ColorF(1.f, 0.3f, 0.3f, 0.35f), &badFill_);
    rt_->CreateSolidColorBrush(D2D1::ColorF(0.22f, 0.24f, 0.29f), &button_);
    rt_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.45f), &dim_);
    rt_->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::Black), &perfBrush_);
    return true;
}

void App::DiscardDeviceResources() {
    for (Tile& t : tiles_) t.bitmap.Reset();
    white_.Reset(); green_.Reset(); shadow_.Reset(); panel_.Reset(); red_.Reset();
    accent_.Reset(); ghost_.Reset(); okFill_.Reset(); badFill_.Reset(); button_.Reset(); dim_.Reset();
    perfBrush_.Reset();
    rt_.Reset();
}

void App::EnsureFormats() {
    if (fmtDpi_ == dpi_) return;
    auto make = [&](const wchar_t* font, float size, ComPtr<IDWriteTextFormat>& f, DWRITE_TEXT_ALIGNMENT a,
                    DWRITE_PARAGRAPH_ALIGNMENT p, DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL) {
        f.Reset();
        dwrite_->CreateTextFormat(font, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, Dp(size),
                                  L"fr-ca", &f);
        f->SetTextAlignment(a);
        f->SetParagraphAlignment(p);
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    };
    make(L"Segoe UI", 14, labelFmt_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    make(L"Segoe UI", 12.5f, sideFmt_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    make(L"Segoe UI", 15, headFmt_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    make(L"Segoe UI", 13, fpsFmt_, DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    make(L"Segoe UI", 16, statusFmt_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    statusFmt_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    make(L"Segoe MDL2 Assets", 20, iconFmt_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    make(L"Segoe UI", 14, toolFmt_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    make(L"Segoe UI", 12.5f, hintFmt_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    make(L"Segoe UI", 30, bigFmt_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
         DWRITE_FONT_WEIGHT_SEMI_LIGHT);
    fmtDpi_ = dpi_;
}

void App::UpdateBitmaps() {
    if (!CreateDeviceResources()) return;
    for (int ch = 0; ch < kMaxChannels; ch++) {
        Tile& t = tiles_[ch];
        VideoChannel* vc = channels_[ch].get();
        int w = 0, h = 0;
        if (!vc || !vc->TakePicture(t.scratch, w, h) || w <= 0 || h <= 0) continue;
        if (!t.bitmap || w != t.picW || h != t.picH) {
            t.bitmap.Reset();
            D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.f, 96.f);
            rt_->CreateBitmap(D2D1::SizeU(w, h), t.scratch.data(), UINT32(w * 4), bp, &t.bitmap);
            t.picW = w; t.picH = h;
        } else {
            t.bitmap->CopyFromMemory(nullptr, t.scratch.data(), UINT32(w * 4));
        }
    }
}

void DrawShadowText(ID2D1RenderTarget* rt, const std::wstring& s, IDWriteTextFormat* fmt, D2D1_RECT_F r,
                    ID2D1Brush* fg, ID2D1Brush* shadow, float off) {
    D2D1_RECT_F rs = {r.left + off, r.top + off, r.right + off, r.bottom + off};
    rt->DrawText(s.c_str(), UINT32(s.size()), fmt, rs, shadow);
    rt->DrawText(s.c_str(), UINT32(s.size()), fmt, r, fg);
}

void App::DrawPerf(const D2D1_RECT_F& r) {
    if (r.right - r.left < 4 || r.bottom - r.top < 4) return;
    rt_->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
    const PerfColors colors = PerfPalette(settings_.perf.background);
    auto brush = [this](unsigned argb) {
        perfBrush_->SetColor(D2D1::ColorF(argb & 0xFFFFFF, float(argb >> 24) / 255.f));
        return perfBrush_.Get();
    };
    rt_->FillRectangle(r, brush(0xFF000000 | settings_.perf.background));
    const bool title = !settings_.hideText || editing_;
    float pad = Dp(6);
    D2D1_RECT_F label = {r.left + pad, r.top + pad / 2, r.right - pad, r.top + Dp(26)};
    std::wstring name = NameOf(kPerfWidget);
    if (title) rt_->DrawText(name.c_str(), UINT32(name.size()), labelFmt_.Get(), label, brush(colors.text));

    std::vector<PerfRow> rows = PerfRows(perf_.Latest(), settings_.perf);
    D2D1_RECT_F a = {r.left + Dp(12), r.top + Dp(title ? 34.f : 8.f), r.right - Dp(12), r.bottom - Dp(8)};
    PerfFit f = FitPerfRows(rows, a.right - a.left, a.bottom - a.top, Dp(30));
    if (f.font > 0 && f.font != perfFont_) {
        perfLeft_.Reset();
        perfRight_.Reset();
        for (auto* fmt : {std::addressof(perfLeft_), std::addressof(perfRight_)}) {
            dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                      DWRITE_FONT_STRETCH_NORMAL, f.font, L"fr-ca", fmt->GetAddressOf());
            if (!*fmt) continue;
            (*fmt)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            (*fmt)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        if (perfRight_) perfRight_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        perfFont_ = f.font;
    }
    float y = a.top + f.top;
    for (const auto& row : rows) {
        if (!perfLeft_ || !perfRight_) break;
        unsigned color = row.level < 0 ? colors.dim : colors.level[row.level];
        D2D1_RECT_F line = {a.left, y, a.right, y + f.line};
        rt_->DrawText(row.label.c_str(), UINT32(row.label.size()), perfLeft_.Get(), line, brush(colors.text));
        rt_->DrawText(row.value.c_str(), UINT32(row.value.size()), perfRight_.Get(), line, brush(color));
        y += f.line;
        if (row.fraction >= 0) {
            D2D1_RECT_F bar = {a.left, y, a.right, y + f.bar};
            rt_->FillRoundedRectangle(D2D1::RoundedRect(bar, f.bar / 2, f.bar / 2), brush(colors.track));
            bar.right = a.left + (a.right - a.left) * float(row.fraction);
            if (bar.right - bar.left >= 1) rt_->FillRoundedRectangle(D2D1::RoundedRect(bar, f.bar / 2, f.bar / 2), brush(color));
            y += f.barRow;
        }
    }
    if (rows.empty()) rt_->DrawText(L"Aucune information choisie", 26, toolFmt_.Get(), a, brush(colors.dim));
    rt_->PopAxisAlignedClip();
}

// `r`: where the picture ends up, once turned.
void App::DrawPicture(ID2D1Bitmap* picture, const D2D1_RECT_F& r, int turns, float opacity) {
    const float x = (r.left + r.right) / 2, y = (r.top + r.bottom) / 2;
    float hw = (r.right - r.left) / 2, hh = (r.bottom - r.top) / 2;
    if (turns % 2) std::swap(hw, hh);
    if (turns) rt_->SetTransform(D2D1::Matrix3x2F::Rotation(90.f * turns, {x, y}));
    rt_->DrawBitmap(picture, D2D1_RECT_F{x - hw, y - hh, x + hw, y + hh}, opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    if (turns) rt_->SetTransform(D2D1::Matrix3x2F::Identity());
}

void App::DrawTile(int channel, const D2D1_RECT_F& r) {
    if (channel == kPerfWidget) { DrawPerf(r); return; }
    if (channel >= kMaxChannels) { DrawStream(channel, r); return; }
    const Tile& t = tiles_[channel];
    float tw = r.right - r.left, th = r.bottom - r.top;
    if (tw < 4 || th < 4) return;
    const PictureSize s = FitTile(channel, tw, th);
    ViewZoom z = Zoom(channel);
    z.Clamp(s, tw, th);                          // seen in another size than the one it was made in
    auto centered = [&](double w, double h, double dx = 0, double dy = 0) {
        float x = (r.left + r.right) / 2 + float(dx), y = (r.top + r.bottom) / 2 + float(dy), hw = float(w / 2), hh = float(h / 2);
        return D2D1_RECT_F{x - hw, y - hh, x + hw, y + hh};
    };
    if (t.bitmap) {
        rt_->PushAxisAlignedClip(centered(z.ViewW(s, tw), z.ViewH(s, th)), D2D1_ANTIALIAS_MODE_ALIASED);
        DrawPicture(t.bitmap.Get(), centered(s.imageW * z.scale, s.imageH * z.scale, z.x * s.boxW, z.y * s.boxH), settings_.turns[channel]);
        rt_->PopAxisAlignedClip();
    }

    rt_->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
    float pad = Dp(6);
    D2D1_RECT_F labelRect = {r.left + pad, r.top + pad / 2, r.right - pad, r.top + Dp(26)};
    // Names stay visible while editing the layout, and a decoder error is always reported.
    if (!settings_.hideText || editing_)
        DrawShadowText(rt_.Get(), NameOf(channel) + (z.On() ? L"  " + z.Text() : L""), labelFmt_.Get(), labelRect,
                       white_.Get(), shadow_.Get(), Dp(1));
    if (!editing_) {
        std::wstring fps;
        VideoChannel* vc = channels_[channel].get();
        ID2D1Brush* fpsBrush = green_.Get();
        if (vc && vc->decoderFailed) { fps = L"Erreur décodeur"; fpsBrush = red_.Get(); }
        else if (settings_.hideText) {}
        else if (t.rxFps - t.fps > 2) fps = std::to_wstring(t.fps) + L" i/s (reçu " + std::to_wstring(t.rxFps) + L")";
        else if (client_) fps = std::to_wstring(t.fps) + L" i/s";
        if (!fps.empty() && fpsBrush == green_.Get() && channel == focused_ && t.seconds)
            fps = (ViaRelay(channel) ? L"relais   " : L"lien direct   ") + std::to_wstring(t.Kbits()) + L" kbit/s   " + fps;
        DrawShadowText(rt_.Get(), fps, fpsFmt_.Get(), labelRect, fpsBrush, shadow_.Get(), Dp(1));
    }
    if (IsIpCamera(channel)) {
        std::wstring s;
        { std::lock_guard<std::mutex> g(stateLock_); s = Ip(channel).status; }
        if (!s.empty()) DrawShadowText(rt_.Get(), s, toolFmt_.Get(), r, white_.Get(), shadow_.Get(), Dp(1));
    }
    rt_->PopAxisAlignedClip();
}

void App::DrawEditOverlay() {
    CameraLayout& l = Layout();
    // Empty cells: dashed outline with a "+".
    for (int r = 0; r < l.rows; r++)
        for (int c = 0; c < l.cols; c++) {
            if (l.IndexAt(c, r) >= 0) continue;
            D2D1_RECT_F cr = CellRect(c, r, 1, 1);
            D2D1_RECT_F in = {cr.left + Dp(3), cr.top + Dp(3), cr.right - Dp(3), cr.bottom - Dp(3)};
            rt_->DrawRectangle(in, dim_.Get(), Dp(1.5f), dash_.Get());
            rt_->DrawText(L"+", 1, bigFmt_.Get(), in, dim_.Get());
        }
    // Cameras: outline, remove button, resize handle.
    for (const auto& c : l.cells) {
        D2D1_RECT_F r = CellRect(c.col, c.row, c.w, c.h);
        bool dragged = drag_ != Drag::None && c.channel == dragChannel_;
        rt_->DrawRectangle({r.left + 1, r.top + 1, r.right - 1, r.bottom - 1}, dragged ? white_.Get() : accent_.Get(), Dp(2));
        D2D1_RECT_F x = RemoveButton(r);
        rt_->FillEllipse(D2D1::Ellipse({(x.left + x.right) / 2, (x.top + x.bottom) / 2}, (x.right - x.left) / 2,
                                       (x.bottom - x.top) / 2), shadow_.Get());
        rt_->DrawText(L"\xE711", 1, iconFmt_.Get(), x, white_.Get());  // Cancel glyph
        D2D1_RECT_F h = ResizeHandle(r);
        ComPtr<ID2D1PathGeometry> tri;
        if (SUCCEEDED(d2d_->CreatePathGeometry(&tri))) {
            ComPtr<ID2D1GeometrySink> sink;
            tri->Open(&sink);
            sink->BeginFigure({h.right - 2, h.top + 2}, D2D1_FIGURE_BEGIN_FILLED);
            D2D1_POINT_2F pts[] = {{h.right - 2, h.bottom - 2}, {h.left + 2, h.bottom - 2}};
            sink->AddLines(pts, 2);
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            rt_->FillGeometry(tri.Get(), accent_.Get());
        }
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
            rt_->FillRectangle(CellRect(n.col, n.row, n.w, n.h), probe.Place(n) ? okFill_.Get() : badFill_.Get());
        } else if (std::abs(dragNow_.x - dragStart_.x) + std::abs(dragNow_.y - dragStart_.y) > Dp(6)) {
            int target = l.IndexAt(col, row);
            D2D1_RECT_F tr;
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
            rt_->FillRectangle(tr, ok ? okFill_.Get() : badFill_.Get());
            // Ghost of the dragged camera under the cursor.
            D2D1_RECT_F sr = CellRect(src->col, src->row, src->w, src->h);
            float gw = std::min(sr.right - sr.left, Dp(220)), gh = gw * 3 / 4;
            D2D1_RECT_F g = {dragNow_.x - gw / 2, dragNow_.y - gh / 2, dragNow_.x + gw / 2, dragNow_.y + gh / 2};
            if (src->channel < kMaxChannels && tiles_[src->channel].bitmap) DrawPicture(tiles_[src->channel].bitmap.Get(), g, settings_.turns[src->channel], 0.6f);
            rt_->FillRectangle(g, ghost_.Get());
            std::wstring name = NameOf(src->channel);
            rt_->DrawText(name.c_str(), UINT32(name.size()), toolFmt_.Get(), g, white_.Get());
        }
    }
    // Toolbar.
    RECT rc = Client();
    float th;
    auto items = Toolbar(th);
    rt_->FillRectangle({0, 0, float(rc.right), th}, panel_.Get());
    for (const auto& it : items) {
        if (it.id != TB_NONE)
            rt_->FillRoundedRectangle(D2D1::RoundedRect(it.rect, Dp(5), Dp(5)), it.id == TB_DONE ? accent_.Get() : button_.Get());
        rt_->DrawText(it.text.c_str(), UINT32(it.text.size()), toolFmt_.Get(), it.rect, white_.Get());
    }
    // Hint line.
    std::wstring hint = L"Glisse une caméra sur une autre pour les échanger  ·  coin ◢ pour l'agrandir  ·  × pour la retirer"
                        L"  ·  clic sur une case vide pour en ajouter une";
    D2D1_RECT_F hr = {0, float(rc.bottom) - Dp(28), float(rc.right), float(rc.bottom)};
    rt_->FillRectangle(hr, panel_.Get());
    rt_->DrawText(hint.c_str(), UINT32(hint.size()), hintFmt_.Get(), hr, dim_.Get());
}

// Arrows, zoom and lenses of the IP camera, while it is shown alone and the mouse moves.
void App::DrawPtz() {
    RECT rc = Client();
    std::wstring error;
    { std::lock_guard<std::mutex> g(stateLock_); error = Ip(focused_).error; }
    if (ptzHeld_ == PtzMove::None && error.empty() && !Ptz()->Changing() && GetTickCount64() - ptzMouseAt_ > 4000) return;
    float top = float(rc.bottom);
    for (const auto& b : PtzButtons(float(rc.right), float(rc.bottom), Dp(1))) {
        const wchar_t* glyph = b.move == PtzMove::Up ? L"\xE70E" : b.move == PtzMove::Down ? L"\xE70D"
                             : b.move == PtzMove::Left ? L"\xE76B" : b.move == PtzMove::Right ? L"\xE76C"
                             : b.move == PtzMove::ZoomIn ? L"\xE710" : L"\xE738";
        D2D1_RECT_F r = {b.x, b.y, b.x + b.size, b.y + b.size};
        rt_->FillRoundedRectangle(D2D1::RoundedRect(r, Dp(6), Dp(6)), b.move == ptzHeld_ || b.move == Ptz()->Lens() ? accent_.Get() : panel_.Get());
        if (b.move == PtzMove::Speed) {
            const std::wstring name = settings_.ptzSpeed == kPtzFine ? L"Fin" : settings_.ptzSpeed == kPtzSlow ? L"Lent" : L"Rapide";
            rt_->DrawText(name.c_str(), UINT32(name.size()), hintFmt_.Get(), r, white_.Get());
        } else if (b.move == PtzMove::Near || b.move == PtzMove::Wide) {
            rt_->DrawText(b.move == PtzMove::Near ? L"Proche" : L"Large", b.move == PtzMove::Near ? 6 : 5, hintFmt_.Get(), r, white_.Get());
        } else {
            rt_->DrawText(glyph, 1, iconFmt_.Get(), r, white_.Get());
        }
        top = std::min(top, b.y);
    }
    if (!error.empty())
        DrawShadowText(rt_.Get(), L"Déplacement impossible : " + error, labelFmt_.Get(),
                       {Dp(14), top - Dp(28), float(rc.right), top}, red_.Get(), shadow_.Get(), Dp(1));
    else if (Ptz()->Changing())
        DrawShadowText(rt_.Get(), L"Changement de lentille…", labelFmt_.Get(),
                       {Dp(14), top - Dp(28), float(rc.right), top}, white_.Get(), shadow_.Get(), Dp(1));
}

void App::Render() {
    if (!CreateDeviceResources()) return;
    EnsureFormats();
    if (!dash_) {
        float dashes[] = {4, 3};
        d2d_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
                                                            D2D1_LINE_JOIN_MITER, 10.f, D2D1_DASH_STYLE_CUSTOM, 0.f),
                                dashes, 2, &dash_);
    }
    rt_->BeginDraw();
    rt_->Clear(D2D1::ColorF(D2D1::ColorF::Black));
    RECT rc = Client();
    if (focused_ >= 0) {
        DrawTile(focused_, ToF(View()));
    } else {
        for (const auto& c : Layout().cells) DrawTile(c.channel, CellRect(c.col, c.row, c.w, c.h));
    }
    if (editing_) DrawEditOverlay();
    for (auto& c : ipCams_)
        if (c.ptz) c.ptz->Ready(PtzShown() && c.ptz.get() == Ptz());   // logged in while the arrows are available
    if (PtzShown()) DrawPtz();
    if (Tapo() && !editing_) DrawTapo();

    std::wstring status = status_;
    if (focused_ >= kIpCamera && status.rfind(L"Connexion", 0) == 0) status.clear();   // about the DVR, which is not on screen
    if (status.empty() && !editing_ && focused_ < 0 && Layout().cells.empty())
        status = IsEmpty(settings_) ? L"Aucune caméra pour l'instant. Clique ici pour ouvrir la gestion des caméras."
               : PlacedChannels(settings_).empty()
                     ? L"Toutes les caméras sont cachées : clic droit → Gestion des caméras"
                     : L"La disposition « " + Layout().name + L" » est vide : clic droit → Modifier la disposition";
    if (!status.empty()) {
        float w = std::min(float(rc.right) - Dp(40), Dp(720)), h = Dp(64);
        D2D1_RECT_F box = {(rc.right - w) / 2, (rc.bottom - h) / 2, (rc.right + w) / 2, (rc.bottom + h) / 2};
        rt_->FillRoundedRectangle(D2D1::RoundedRect(box, Dp(8), Dp(8)), shadow_.Get());
        rt_->DrawText(status.c_str(), UINT32(status.size()), statusFmt_.Get(), box, white_.Get());
    }

    if (rt_->EndDraw() == D2DERR_RECREATE_TARGET) DiscardDeviceResources();
    // Not from here: WebView2 must not be called while painting.
    if (!streamsPosted_ && StreamPlaces() != streamPlaces_) streamsPosted_ = PostMessageW(hwnd_, WM_APP_STREAMS, 0, 0) != 0;
}

// ---------------------------------------------------------------- window behaviour

void App::ToggleFullscreen() {
    DWORD style = GetWindowLongW(hwnd_, GWL_STYLE);
    if (!fullscreen_) {
        MONITORINFO mi = {sizeof(mi)};
        if (GetWindowPlacement(hwnd_, &savedPlacement_) &&
            GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            SetWindowLongW(hwnd_, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
            SetWindowPos(hwnd_, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            fullscreen_ = true;
        }
    } else {
        SetWindowLongW(hwnd_, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(hwnd_, &savedPlacement_);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        fullscreen_ = false;
    }
}

void App::SetFormat(int channel, int format) {
    for (int ch = 0; ch < kMaxChannels; ch++)
        if (channel < 0 || ch == channel) settings_.formats[ch] = format;
    SaveSettings(settings_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::SetTurns(int channel, int turns) {
    PtzHold(PtzMove::None);
    settings_.turns[channel] = turns;
    settings_.zooms.erase(channel);
    SaveSettings(settings_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::ShowMenu(POINT pt, int channel) {
    HMENU m = CreatePopupMenu();
    const std::vector<int> cameras = EnabledChannels(settings_);
    // Choices for one camera, or for all of them (-1: a mark only if they all have the same format).
    auto formatMenu = [&](int ch) {
        HMENU f = CreatePopupMenu();
        for (int i = 0; i < kPictureFormats; i++) {
            bool on = ch >= 0 ? settings_.formats[ch] == i
                              : std::all_of(cameras.begin(), cameras.end(), [&](int c) { return settings_.formats[c] == i; });
            AppendMenuW(f, MF_STRING | (on ? MF_CHECKED : 0), ID_FORMAT_BASE + (ch + 1) * kPictureFormats + i, PictureFormatName(i));
            if (i % 2 == 0 && i + 1 < kPictureFormats) AppendMenuW(f, MF_SEPARATOR, 0, nullptr);
        }
        return f;
    };
    auto turnsMenu = [&](int ch) {
        HMENU t = CreatePopupMenu();
        for (int i = 0; i < kPictureTurns; i++)
            AppendMenuW(t, MF_STRING | (settings_.turns[ch] == i ? MF_CHECKED : 0), ID_TURNS_BASE + ch * kPictureTurns + i, PictureTurnName(i));
        return t;
    };
    if (focused_ >= 0) channel = focused_;
    if (Zoom(channel).On()) AppendMenuW(m, MF_STRING, ID_WHOLE_PICTURE, L"Image entière (enlever le zoom)");
    if (channel >= 0 && channel < kMaxChannels) {
        AppendMenuW(m, MF_POPUP, (UINT_PTR)formatMenu(channel), (L"Format de l'image : " + MenuText(NameOf(channel))).c_str());
        AppendMenuW(m, MF_POPUP, (UINT_PTR)turnsMenu(channel), (L"Orientation : " + MenuText(NameOf(channel))).c_str());
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    }
    if (IsStream(channel) && streams_) {
        AppendMenuW(m, MF_STRING, ID_REFRESH_STREAM, L"Actualiser le stream");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    }
    HMENU layouts = CreatePopupMenu();
    auto& ls = settings_.layouts.layouts;
    for (size_t i = 0; i < ls.size(); i++) {
        std::wstring label = ls[i].name;
        if (i < 9) label += L"\tCtrl+" + std::to_wstring(i + 1);
        AppendMenuW(layouts, MF_STRING | (int(i) == settings_.layouts.current ? MF_CHECKED : 0), ID_LAYOUT_BASE + i, label.c_str());
    }
    AppendMenuW(layouts, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(layouts, MF_STRING, ID_NEW_LAYOUT, L"Nouvelle disposition…");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)layouts, L"Disposition");
    AppendMenuW(m, MF_STRING | (editing_ ? MF_CHECKED : 0), ID_EDIT_LAYOUT, L"Modifier la disposition\tCtrl+E");
    if (!cameras.empty()) {
        HMENU formats = CreatePopupMenu();
        AppendMenuW(formats, MF_POPUP, (UINT_PTR)formatMenu(-1), L"Toutes les caméras");
        AppendMenuW(formats, MF_SEPARATOR, 0, nullptr);
        for (int ch : cameras) AppendMenuW(formats, MF_POPUP, (UINT_PTR)formatMenu(ch), MenuText(NameOf(ch)).c_str());
        AppendMenuW(m, MF_POPUP, (UINT_PTR)formats, L"Format des images");
        HMENU turns = CreatePopupMenu();
        for (int ch : cameras) AppendMenuW(turns, MF_POPUP, (UINT_PTR)turnsMenu(ch), MenuText(NameOf(ch)).c_str());
        AppendMenuW(m, MF_POPUP, (UINT_PTR)turns, L"Orientation des images");
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_CAMERAS, L"Gestion des caméras…");
    if (settings_.perf.enabled) AppendMenuW(m, MF_STRING, ID_PERF_SETTINGS, L"Widget Performances…");
    AppendMenuW(m, MF_STRING, ID_SETTINGS, L"Réglages de l'application…");
    AppendMenuW(m, MF_STRING | (fullscreen_ ? MF_CHECKED : 0), ID_FULLSCREEN, L"Plein écran\tF11");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (updateCheckRunning_ ? MF_GRAYED : 0), ID_CHECK_UPDATES, L"Rechercher une mise à jour");
    AppendMenuW(m, MF_STRING, ID_ABOUT, L"À propos");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_QUIT, L"Quitter");
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(m);  // also destroys the submenus
    if (cmd >= ID_FORMAT_BASE && cmd < ID_FORMAT_BASE + (kMaxChannels + 1) * kPictureFormats) {
        int n = cmd - ID_FORMAT_BASE;
        SetFormat(n / kPictureFormats - 1, n % kPictureFormats);
        return;
    }
    if (cmd >= ID_TURNS_BASE && cmd < ID_TURNS_BASE + kMaxChannels * kPictureTurns) {
        SetTurns((cmd - ID_TURNS_BASE) / kPictureTurns, (cmd - ID_TURNS_BASE) % kPictureTurns);
        return;
    }
    if (cmd >= ID_LAYOUT_BASE && cmd < ID_LAYOUT_BASE + int(ls.size())) { SelectLayout(cmd - ID_LAYOUT_BASE); return; }
    switch (cmd) {
    case ID_NEW_LAYOUT: NewLayout(); break;
    case ID_EDIT_LAYOUT: SetEditing(!editing_); break;
    case ID_SETTINGS: OpenSettings(); break;
    case ID_CAMERAS: ManageCameras(); break;
    case ID_WHOLE_PICTURE:
        settings_.zooms.erase(channel);
        SaveSettings(settings_);
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;
    case ID_REFRESH_STREAM:
        if (streams_) { streams_->Refresh(channel); UpdateStreams(); InvalidateRect(hwnd_, nullptr, FALSE); }
        break;
    case ID_PERF_SETTINGS: OpenPerfSettings(); break;
    case ID_FULLSCREEN: ToggleFullscreen(); break;
    case ID_CHECK_UPDATES: StartUpdateCheck(true); break;
    case ID_ABOUT:
        MessageBoxW(hwnd_,
                    APP_NAME L" " APP_VERSION L"\n\nVisionneuse en direct pour caméras IP, DVR Swann SWDVR-81250H et relais.\n"
                    L"Application portable : les réglages sont dans " APP_NAME L".ini à côté du programme.\n\n"
                    L"https://github.com/AliasGprime/HibouDeNuitDVR\n\n"
                    L"Raccourcis : clic (ou double-clic, selon les réglages) = afficher une caméra seule, Échap = revenir,\n"
                    L"F11 = plein écran, clic droit = menu, "
                    L"Ctrl+E = modifier la disposition, Ctrl+1 à 9 = changer de disposition.",
                    L"À propos", MB_ICONINFORMATION);
        break;
    case ID_QUIT: PostMessageW(hwnd_, WM_CLOSE, 0, 0); break;
    }
}

void App::StartUpdateCheck(bool manual) {
    if (updateCheckRunning_) return;
    updateCheckRunning_ = true;
    HWND hwnd = hwnd_;
    std::thread([hwnd, manual] {
        auto* info = new UpdateInfo(CheckForUpdate());
        if (!PostMessageW(hwnd, WM_APP_UPDATE, manual ? 1 : 0, (LPARAM)info)) delete info;
    }).detach();
}

void App::OnUpdateResult(UpdateInfo* raw, bool manual) {
    std::unique_ptr<UpdateInfo> info(raw);
    updateCheckRunning_ = false;
    if (!info->ok) {
        if (manual) MessageBoxW(hwnd_, (L"Impossible de vérifier les mises à jour : " + info->error).c_str(),
                                APP_NAME, MB_ICONWARNING);
        return;
    }
    if (!info->available) {
        if (manual) MessageBoxW(hwnd_, L"Tu as la dernière version (" APP_VERSION L").", APP_NAME, MB_ICONINFORMATION);
        return;
    }
    if (!manual && info->version == settings_.skippedVersion) return;

    std::wstring content = L"La version " + info->version + L" est disponible (tu as la " APP_VERSION L").";
    TASKDIALOG_BUTTON buttons[] = {{100, L"Mettre à jour maintenant"}, {101, L"Plus tard"}, {102, L"Ignorer cette version"}};
    TASKDIALOGCONFIG cfg = {sizeof(cfg)};
    cfg.hwndParent = hwnd_;
    cfg.pszWindowTitle = APP_NAME;
    cfg.pszMainInstruction = L"Mise à jour disponible";
    cfg.pszContent = content.c_str();
    cfg.pButtons = buttons;
    cfg.cButtons = manual ? 2 : 3;
    cfg.nDefaultButton = 100;
    cfg.dwFlags = TDF_USE_COMMAND_LINKS;
    int choice = 0;
    if (FAILED(TaskDialogIndirect(&cfg, &choice, nullptr, nullptr))) return;
    if (choice == 102) {
        settings_.skippedVersion = info->version;
        SaveSettings(settings_);
        return;
    }
    if (choice != 100) return;

    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    std::wstring error;
    std::wstring exe = InstallUpdate(*info, error);
    SetCursor(old);
    if (exe.empty()) {
        MessageBoxW(hwnd_, (L"La mise à jour a échoué : " + error).c_str(), APP_NAME, MB_ICONERROR);
        return;
    }
    // Restart on the new version.
    SaveWindowPlacement();
    SaveSettings(settings_);
    StopStreaming();
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi = {};
    std::wstring cmd = L"\"" + exe + L"\" --updated";
    if (CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    DestroyWindow(hwnd_);
}

void App::SaveWindowPlacement() {
    if (fullscreen_) return;
    WINDOWPLACEMENT wp = {sizeof(wp)};
    if (GetWindowPlacement(hwnd_, &wp)) {
        settings_.window = wp.rcNormalPosition;
        settings_.maximized = wp.showCmd == SW_SHOWMAXIMIZED;
    }
}

LRESULT CALLBACK App::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) g_app->hwnd_ = hwnd;
    return g_app ? g_app->Handle(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT App::Handle(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_APP_REDRAW:
        redrawPending_ = false;
        UpdateBitmaps();
        Render();
        ValidateRect(hwnd_, nullptr);
        return 0;
    case WM_PAINT:
        UpdateBitmaps();
        Render();
        ValidateRect(hwnd_, nullptr);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
        if (rt_) rt_->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
        CheckOrientation();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wp);
        auto* r = reinterpret_cast<RECT*>(lp);
        SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_TIMER:
        if (wp == 2) {
            if (GetTickCount64() - ptzHeldAt_ > 300) ZoomViewStep(ptzHeld_ == PtzMove::ZoomIn ? 1.03 : 1 / 1.03);
            return 0;
        }
        SaveLens();
        RefreshRelay();
        if (streams_) UpdateStreams();   // a stopped player is started again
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
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_APP_STATE: {
        std::wstring m;
        { std::lock_guard<std::mutex> g(stateLock_); m = stateMsg_; }
        switch (DvrClient::State(wp)) {
        case DvrClient::State::Connected: status_.clear(); break;
        case DvrClient::State::Connecting: status_ = L"Connexion au DVR Swann…"; break;
        case DvrClient::State::Disconnected: status_ = L"Connexion perdue : " + m + L" — nouvelle tentative…"; break;
        case DvrClient::State::AuthFailed: status_ = L"DVR Swann : connexion refusée, vérifie l'identifiant et le mot de passe"; break;
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    case WM_APP_REOPEN:                // another size or compression: the video starts again
        if (const int ch = int(wp); streaming_.count(ch) && Ip(ch).client) {
            Ip(ch).client->Stop();
            channels_[ch]->Reset();
            Ip(ch).client->Renew();
            Ip(ch).client->Start();
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_APP_REBOOT:
        if (MessageBoxW(hwnd_, L"Redémarrer la caméra ? L'image coupe environ une minute, puis revient toute seule.", APP_NAME,
                        MB_YESNO | MB_ICONQUESTION) == IDYES && Ip(int(wp)).tapo)
            Ip(int(wp)).tapo->Reboot();
        return 0;
    case WM_APP_RELAY: {
        const std::unique_ptr<std::pair<RelayAnswer, RelayConfig>> a(reinterpret_cast<std::pair<RelayAnswer, RelayConfig>*>(lp));
        OnRelayCameras(a->first, a->second);
        return 0;
    }
    case WM_APP_STREAMS:
        UpdateStreams();
        return 0;
    case WM_APP_UPDATE:
        OnUpdateResult(reinterpret_cast<UpdateInfo*>(lp), wp != 0);
        return 0;
    case WM_LBUTTONDOWN:
        if (editing_) OnEditMouseDown({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        else if (TapoPress({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)})) {
            swallowUp_ = true;
            SetCapture(hwnd_);
        }
        else if (PtzMove m = PtzAt({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}); m != PtzMove::None) {
            swallowUp_ = true;
            SetCapture(hwnd_);
            if (m == PtzMove::Speed) NextPtzSpeed();
            else if (m == PtzMove::Near || m == PtzMove::Wide) SetLens(m);
            else { ptzKey_ = 0; PtzHold(m); }
        } else if (POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}; CanZoomView() && Zoom(focused_).On()) {
            viewDown_ = true;
            viewDrag_ = false;
            viewAt_ = pt;
            SetCapture(hwnd_);
        }
        return 0;
    case WM_MOUSEWHEEL: {
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd_, &pt);
        if (TapoShown()) {
            const TapoPanel p = TapoLayout();
            if (pt.x >= p.x) {
                tapoScroll_ = std::clamp(tapoScroll_ - GET_WHEEL_DELTA_WPARAM(wp) / float(WHEEL_DELTA) * Dp(64), 0.f, p.overflow);
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
        }
        ZoomView(std::pow(1.25, GET_WHEEL_DELTA_WPARAM(wp) / double(WHEEL_DELTA)), pt);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (viewDown_) DragView({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        if (PtzShown() || Tapo()) ptzMouseAt_ = GetTickCount64();
        if (!tapoTrack_.empty()) TapoDrag({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        if (editing_ && drag_ != Drag::None) {
            dragNow_ = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    case WM_SETCURSOR:
        if (editing_ && LOWORD(lp) == HTCLIENT) {
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(hwnd_, &p);
            int ch = ChannelAt(p);
            LPCWSTR cur = IDC_ARROW;
            if (drag_ == Drag::Resize) cur = IDC_SIZENWSE;
            else if (drag_ == Drag::Move) cur = IDC_SIZEALL;
            else if (ch >= 0) {
                const CameraCell* c = Layout().Find(ch);
                D2D1_RECT_F r = CellRect(c->col, c->row, c->w, c->h);
                cur = In(ResizeHandle(r), p) ? IDC_SIZENWSE : In(RemoveButton(r), p) ? IDC_HAND : IDC_SIZEALL;
            }
            SetCursor(LoadCursorW(nullptr, cur));
            return TRUE;
        }
        break;
    case WM_LBUTTONUP: {
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (swallowUp_) {
            swallowUp_ = false;
            tapoTrack_.clear();
            if (tapoReboot_ && focused_ >= 0) PostMessageW(hwnd_, WM_APP_REBOOT, WPARAM(focused_), 0);
            tapoReboot_ = false;
            if (TapoShown()) SaveSettings(settings_);     // the brightness
            if (ptzHeld_ != PtzMove::None && !ptzKey_) PtzHold(PtzMove::None);
            if (GetCapture() == hwnd_) ReleaseCapture();
            return 0;
        }
        if (viewDown_) {
            const bool dragged = viewDrag_;
            viewDown_ = viewDrag_ = false;
            if (GetCapture() == hwnd_) ReleaseCapture();
            if (dragged) return 0;
        }
        if (editing_) { OnEditMouseUp(pt); return 0; }
        if (IsEmpty(settings_) && ChannelAt(pt) < 0) { ManageCameras(); return 0; }
        if (!settings_.focusDoubleClick) ToggleFocus(ChannelAt(pt));
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        if (editing_) return 0;
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (PtzAt(pt) != PtzMove::None || (Tapo() && (In(TapoButton(), pt) || (TapoShown() && pt.x >= TapoLayout().x)))) return Handle(WM_LBUTTONDOWN, wp, lp);   // second quick press
        // Double-click mode: a double-click on a camera shows it alone (or returns to the grid);
        // elsewhere (empty cell), it still toggles full screen.
        int ch = settings_.focusDoubleClick ? ChannelAt(pt) : -1;
        if (ch >= 0) ToggleFocus(ch);
        else ToggleFullscreen();
        return 0;
    }
    case WM_CONTEXTMENU: {
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (pt.x == -1 && pt.y == -1) { pt = {0, 0}; ClientToScreen(hwnd_, &pt); ShowMenu(pt); return 0; }
        POINT in = pt;
        ScreenToClient(hwnd_, &in);
        ShowMenu(pt, ChannelAt(in));
        return 0;
    }
    case WM_KEYDOWN: {
        bool ctrl = GetKeyState(VK_CONTROL) < 0;
        if (wp == VK_F11) ToggleFullscreen();
        else if (ctrl && wp == 'E') SetEditing(!editing_);
        else if (ctrl && wp >= '1' && wp <= '9') SelectLayout(int(wp - '1'));
        else if (wp == VK_ESCAPE) {
            if (editing_) SetEditing(false);
            else if (TapoShown()) ShowTapo(false);
            else if (focused_ >= 0) ToggleFocus(focused_);
            else if (fullscreen_) ToggleFullscreen();
        } else if (CanZoomView() && !ctrl && !(lp & 1 << 30)) {      // first press only, not the repeats
            PtzMove m = wp == VK_UP ? PtzMove::Up : wp == VK_DOWN ? PtzMove::Down : wp == VK_LEFT ? PtzMove::Left
                      : wp == VK_RIGHT ? PtzMove::Right : wp == VK_ADD || wp == VK_OEM_PLUS ? PtzMove::ZoomIn
                      : wp == VK_SUBTRACT || wp == VK_OEM_MINUS ? PtzMove::ZoomOut : PtzMove::None;
            if (wp == 'R' && Tapo()) ShowTapo(!tapoOpen_);
            if (!PtzShown() && m != PtzMove::ZoomIn && m != PtzMove::ZoomOut) return 0;   // the others only have the zoom
            if (wp == 'L') SetLens(Ptz()->Lens() == PtzMove::Near ? PtzMove::Wide : PtzMove::Near);
            if (wp == 'V') { ptzMouseAt_ = GetTickCount64(); NextPtzSpeed(); }   // the button shows the result
            if (m != PtzMove::None) { ptzKey_ = wp; PtzHold(m); }
        }
        return 0;
    }
    case WM_KEYUP:
        if (wp == ptzKey_) PtzHold(PtzMove::None);
        return 0;
    case WM_KILLFOCUS:
        PtzHold(PtzMove::None);
        return 0;
    case WM_CAPTURECHANGED:
        if (!ptzKey_ && HWND(lp) != hwnd_) PtzHold(PtzMove::None);
        if (HWND(lp) != hwnd_) { viewDown_ = viewDrag_ = false; tapoTrack_.clear(); }
        if (drag_ != Drag::None && HWND(lp) != hwnd_) { drag_ = Drag::None; InvalidateRect(hwnd_, nullptr, FALSE); }
        return 0;
    case WM_CLOSE:
        SaveWindowPlacement();
        SaveSettings(settings_);
        DestroyWindow(hwnd_);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd_, 1);
        streams_.reset();
        StopStreaming();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

int App::Run(HINSTANCE inst, int show) {
    settings_ = LoadSettings();
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf());
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                        reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()));

    WNDCLASSEXW wc = {sizeof(wc)};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = L"HibouDeNuitDVR";
    RegisterClassExW(&wc);

    int x = CW_USEDEFAULT, y = CW_USEDEFAULT, w = 1280, h = 720;
    RECT& r = settings_.window;
    if (r.right - r.left > 200 && r.bottom - r.top > 150) {
        RECT check = r;
        if (MonitorFromRect(&check, MONITOR_DEFAULTTONULL)) { x = r.left; y = r.top; w = r.right - r.left; h = r.bottom - r.top; }
    }
    hwnd_ = CreateWindowExW(0, wc.lpszClassName, APP_NAME, WS_OVERLAPPEDWINDOW, x, y, w, h, nullptr, nullptr, inst, nullptr);
    if (!hwnd_) return 1;
    dpi_ = int(GetDpiForWindow(hwnd_));
    if (x == CW_USEDEFAULT) {
        // First launch: scale the default size for the screen's DPI.
        SetWindowPos(hwnd_, nullptr, 0, 0, MulDiv(1280, dpi_, 96), MulDiv(720, dpi_, 96), SWP_NOMOVE | SWP_NOZORDER);
    }
    ShowWindow(hwnd_, settings_.maximized ? SW_SHOWMAXIMIZED : show);
    UpdateWindow(hwnd_);
    SetTimer(hwnd_, 1, 1000, nullptr);

    landscape_ = -1;
    CheckOrientation();
    StartStreaming();
    AskLostPassword();
    if (settings_.checkUpdates) StartUpdateCheck(false);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return int(m.wParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmdLine, int show) {
    // One instance per executable folder is enough; a second launch just focuses the first one.
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\HibouDeNuitDVR");
    if (GetLastError() == ERROR_ALREADY_EXISTS && !wcsstr(cmdLine, L"--updated")) {
        HWND other = FindWindowW(L"HibouDeNuitDVR", nullptr);
        if (other) {
            ShowWindow(other, SW_RESTORE);
            SetForegroundWindow(other);
        }
        return 0;
    }
    std::thread([] { CleanupAfterUpdate(); }).detach();

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    MFStartup(MF_VERSION, MFSTARTUP_LITE);

    int rc;
    {
        App app;
        g_app = &app;
        rc = app.Run(inst, show);
        g_app = nullptr;
    }

    MFShutdown();
    WSACleanup();
    CoUninitialize();
    if (mutex) CloseHandle(mutex);
    return rc;
}

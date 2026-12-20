// HibouDeNuitDVR for Windows: portable live viewer for the Swann SWDVR-81250H DVR.
// Same behaviour as the Android app: camera grid, click a camera for full view, settings,
// disabled cameras are never requested, automatic reconnection, update check on GitHub.
#include "dvr_client.h"
#include "settings.h"
#include "settings_dialog.h"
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
#include <array>
#include <cmath>
#include <memory>
#include <mutex>
#include <vector>

#ifndef APP_VERSION
#define APP_VERSION L"0.0.0"
#endif

using Microsoft::WRL::ComPtr;

namespace {

enum MenuId { ID_SETTINGS = 1, ID_FULLSCREEN, ID_CHECK_UPDATES, ID_ABOUT, ID_QUIT };

struct Tile {
    int channel = 0;
    ComPtr<ID2D1Bitmap> bitmap;
    std::vector<uint8_t> scratch;
    int picW = 0, picH = 0;
    uint64_t lastDecoded = 0, lastReceived = 0;
    int fps = 0, rxFps = 0;
};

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
        if (channel >= 0 && channel < 16 && channels_[channel]) channels_[channel]->Submit(std::move(data), keyFrame);
    }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Handle(UINT msg, WPARAM wp, LPARAM lp);

    void StartStreaming();
    void StopStreaming();
    void OpenSettings();
    void ToggleFocus(int tileIndex);
    void ToggleFullscreen();
    void ShowMenu(POINT screenPt);
    void StartUpdateCheck(bool manual);
    void OnUpdateResult(UpdateInfo* info, bool manual);
    void SaveWindowPlacement();

    bool CreateDeviceResources();
    void DiscardDeviceResources();
    void UpdateBitmaps();
    void Render();
    std::vector<RECT> TileRects() const;
    RECT GearRect() const;
    int TileAt(POINT pt) const;
    float Dp(float v) const { return v * float(dpi_) / 96.f; }

    HWND hwnd_ = nullptr;
    int dpi_ = 96;
    AppSettings settings_;
    std::unique_ptr<DvrClient> client_;
    std::array<std::unique_ptr<VideoChannel>, 16> channels_;
    std::vector<Tile> tiles_;
    int focused_ = -1;
    std::atomic<bool> redrawPending_{false};

    std::mutex stateLock_;
    std::wstring stateMsg_;
    std::wstring status_;      // centered overlay text, empty = hidden

    bool fullscreen_ = false;
    WINDOWPLACEMENT savedPlacement_ = {sizeof(WINDOWPLACEMENT)};
    bool updateCheckRunning_ = false;

    ComPtr<ID2D1Factory> d2d_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<ID2D1HwndRenderTarget> rt_;
    ComPtr<ID2D1SolidColorBrush> white_, green_, shadow_, panel_, red_;
    ComPtr<IDWriteTextFormat> labelFmt_, fpsFmt_, statusFmt_, gearFmt_;
    int fmtDpi_ = 0;
};

App* g_app = nullptr;

// ---------------------------------------------------------------- streaming

void App::StartStreaming() {
    tiles_.clear();
    focused_ = -1;
    for (int ch = 0; ch < settings_.dvr.channels; ch++) {
        if (settings_.dvr.disabled.count(ch)) continue;
        Tile t;
        t.channel = ch;
        tiles_.push_back(std::move(t));
        channels_[ch] = std::make_unique<VideoChannel>(hwnd_, &redrawPending_);
    }
    status_ = tiles_.empty() ? L"Aucune caméra active : ouvre les réglages (clic droit)" : L"";
    client_ = std::make_unique<DvrClient>(settings_.dvr, this);
    for (const Tile& t : tiles_) client_->StartChannel(t.channel);
    client_->Start();
}

void App::StopStreaming() {
    if (client_) client_->Stop();
    client_.reset();
    for (auto& c : channels_) c.reset();
    tiles_.clear();
}

void App::OpenSettings() {
    AppSettings edited = settings_;
    if (!ShowSettingsDialog(hwnd_, edited)) return;
    StopStreaming();
    settings_ = edited;
    SaveSettings(settings_);
    StartStreaming();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::ToggleFocus(int index) {
    if (!client_ || index < 0 || index >= int(tiles_.size())) return;
    if (focused_ < 0) {
        focused_ = index;
        // Like the Android app: the hidden cameras stop streaming (no bandwidth used).
        for (int i = 0; i < int(tiles_.size()); i++)
            if (i != index) client_->StopChannel(tiles_[i].channel);
    } else {
        focused_ = -1;
        for (const Tile& t : tiles_) {
            if (t.channel == tiles_[index].channel) continue;
            channels_[t.channel]->Reset();
            client_->StartChannel(t.channel);  // restarts with a key frame right away
        }
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// ---------------------------------------------------------------- layout

std::vector<RECT> App::TileRects() const {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    std::vector<RECT> out(tiles_.size(), RECT{0, 0, 0, 0});
    if (tiles_.empty()) return out;
    if (focused_ >= 0) {
        out[focused_] = rc;
        return out;
    }
    int n = int(tiles_.size());
    bool landscape = (rc.right - rc.left) >= (rc.bottom - rc.top);
    int cols = n <= 1 ? 1 : landscape ? (n > 4 ? 4 : 2) : (n <= 8 ? 2 : 3);
    if (landscape && n > 8) cols = 4;
    int rows = (n + cols - 1) / cols;
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    for (int i = 0; i < n; i++) {
        int c = i % cols, r = i / cols;
        out[i] = RECT{w * c / cols + 1, h * r / rows + 1, w * (c + 1) / cols - 1, h * (r + 1) / rows - 1};
    }
    return out;
}

RECT App::GearRect() const {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    int s = int(Dp(40));
    int m = int(Dp(8));
    return RECT{rc.right - s - m, rc.bottom - s - m, rc.right - m, rc.bottom - m};
}

int App::TileAt(POINT pt) const {
    auto rects = TileRects();
    for (int i = 0; i < int(rects.size()); i++)
        if (PtInRect(&rects[i], pt)) return i;
    return -1;
}

// ---------------------------------------------------------------- rendering

bool App::CreateDeviceResources() {
    if (rt_) return true;
    RECT rc;
    GetClientRect(hwnd_, &rc);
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
    return true;
}

void App::DiscardDeviceResources() {
    for (Tile& t : tiles_) t.bitmap.Reset();
    white_.Reset(); green_.Reset(); shadow_.Reset(); panel_.Reset(); red_.Reset();
    rt_.Reset();
}

void App::UpdateBitmaps() {
    if (!CreateDeviceResources()) return;
    for (Tile& t : tiles_) {
        VideoChannel* ch = channels_[t.channel].get();
        int w = 0, h = 0;
        if (!ch || !ch->TakePicture(t.scratch, w, h) || w <= 0 || h <= 0) continue;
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

void App::Render() {
    if (!CreateDeviceResources()) return;
    if (fmtDpi_ != dpi_) {
        labelFmt_.Reset(); fpsFmt_.Reset(); statusFmt_.Reset(); gearFmt_.Reset();
        dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                  DWRITE_FONT_STRETCH_NORMAL, Dp(14), L"fr-ca", &labelFmt_);
        dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                  DWRITE_FONT_STRETCH_NORMAL, Dp(13), L"fr-ca", &fpsFmt_);
        fpsFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                  DWRITE_FONT_STRETCH_NORMAL, Dp(16), L"fr-ca", &statusFmt_);
        statusFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        statusFmt_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        dwrite_->CreateTextFormat(L"Segoe MDL2 Assets", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                  DWRITE_FONT_STRETCH_NORMAL, Dp(20), L"fr-ca", &gearFmt_);
        gearFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        gearFmt_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        fmtDpi_ = dpi_;
    }

    rt_->BeginDraw();
    rt_->Clear(D2D1::ColorF(D2D1::ColorF::Black));
    auto rects = TileRects();
    for (int i = 0; i < int(tiles_.size()); i++) {
        if (focused_ >= 0 && i != focused_) continue;
        const Tile& t = tiles_[i];
        const RECT& r = rects[i];
        float tw = float(r.right - r.left), th = float(r.bottom - r.top);
        // Analog 4:3 cameras in a CIF frame: display at 4:3, centered.
        float vw = tw, vh = tw * 3.f / 4.f;
        if (vh > th) { vh = th; vw = th * 4.f / 3.f; }
        D2D1_RECT_F video = {r.left + (tw - vw) / 2, r.top + (th - vh) / 2, r.left + (tw + vw) / 2, r.top + (th + vh) / 2};
        if (t.bitmap) rt_->DrawBitmap(t.bitmap.Get(), video, 1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);

        float pad = Dp(6);
        D2D1_RECT_F labelRect = {r.left + pad, r.top + pad / 2, r.right - pad, r.top + Dp(26)};
        DrawShadowText(rt_.Get(), L"Caméra " + std::to_wstring(t.channel + 1), labelFmt_.Get(), labelRect,
                       white_.Get(), shadow_.Get(), Dp(1));
        std::wstring fps;
        VideoChannel* ch = channels_[t.channel].get();
        ID2D1Brush* fpsBrush = green_.Get();
        if (ch && ch->decoderFailed) { fps = L"Erreur décodeur"; fpsBrush = red_.Get(); }
        else if (t.rxFps - t.fps > 2) fps = std::to_wstring(t.fps) + L" i/s (reçu " + std::to_wstring(t.rxFps) + L")";
        else if (client_) fps = std::to_wstring(t.fps) + L" i/s";
        DrawShadowText(rt_.Get(), fps, fpsFmt_.Get(), labelRect, fpsBrush, shadow_.Get(), Dp(1));
    }

    if (!status_.empty()) {
        RECT rc;
        GetClientRect(hwnd_, &rc);
        float w = std::min(float(rc.right) - Dp(40), Dp(720)), h = Dp(64);
        D2D1_RECT_F box = {(rc.right - w) / 2, (rc.bottom - h) / 2, (rc.right + w) / 2, (rc.bottom + h) / 2};
        rt_->FillRoundedRectangle(D2D1::RoundedRect(box, Dp(8), Dp(8)), shadow_.Get());
        rt_->DrawText(status_.c_str(), UINT32(status_.size()), statusFmt_.Get(), box, white_.Get());
    }

    RECT g = GearRect();
    D2D1_RECT_F gr = {float(g.left), float(g.top), float(g.right), float(g.bottom)};
    rt_->FillRoundedRectangle(D2D1::RoundedRect(gr, Dp(6), Dp(6)), panel_.Get());
    rt_->DrawText(L"\xE713", 1, gearFmt_.Get(), gr, white_.Get());  // Settings glyph

    if (rt_->EndDraw() == D2DERR_RECREATE_TARGET) DiscardDeviceResources();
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

void App::ShowMenu(POINT pt) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, ID_SETTINGS, L"Réglages…");
    AppendMenuW(m, MF_STRING | (fullscreen_ ? MF_CHECKED : 0), ID_FULLSCREEN, L"Plein écran\tF11");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (updateCheckRunning_ ? MF_GRAYED : 0), ID_CHECK_UPDATES, L"Rechercher une mise à jour");
    AppendMenuW(m, MF_STRING, ID_ABOUT, L"À propos");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_QUIT, L"Quitter");
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(m);
    switch (cmd) {
    case ID_SETTINGS: OpenSettings(); break;
    case ID_FULLSCREEN: ToggleFullscreen(); break;
    case ID_CHECK_UPDATES: StartUpdateCheck(true); break;
    case ID_ABOUT:
        MessageBoxW(hwnd_,
                    APP_NAME L" " APP_VERSION L"\n\nVisionneuse en direct pour DVR Swann SWDVR-81250H.\n"
                    L"Application portable : les réglages sont dans " APP_NAME L".ini à côté du programme.\n\n"
                    L"https://github.com/AliasGprime/HibouDeNuitDVR\n\n"
                    L"Raccourcis : clic = agrandir une caméra, Échap = revenir, F11 = plein écran, clic droit = menu.",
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
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wp);
        auto* r = reinterpret_cast<RECT*>(lp);
        SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_TIMER:
        for (Tile& t : tiles_) {
            VideoChannel* ch = channels_[t.channel].get();
            if (!ch) continue;
            uint64_t d = ch->decodedFrames, r = ch->receivedFrames;
            t.fps = int(d - t.lastDecoded);
            t.rxFps = int(r - t.lastReceived);
            t.lastDecoded = d;
            t.lastReceived = r;
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_APP_STATE: {
        std::wstring m;
        { std::lock_guard<std::mutex> g(stateLock_); m = stateMsg_; }
        switch (DvrClient::State(wp)) {
        case DvrClient::State::Connected: status_.clear(); break;
        case DvrClient::State::Connecting: status_ = L"Connexion au DVR…"; break;
        case DvrClient::State::Disconnected: status_ = L"Connexion perdue : " + m + L" — nouvelle tentative…"; break;
        case DvrClient::State::AuthFailed: status_ = L"Connexion refusée : vérifie l'identifiant et le mot de passe"; break;
        }
        if (tiles_.empty()) status_ = L"Aucune caméra active : ouvre les réglages (clic droit)";
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    case WM_APP_UPDATE:
        OnUpdateResult(reinterpret_cast<UpdateInfo*>(lp), wp != 0);
        return 0;
    case WM_LBUTTONUP: {
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        RECT g = GearRect();
        if (PtInRect(&g, pt)) { OpenSettings(); return 0; }
        ToggleFocus(focused_ >= 0 ? focused_ : TileAt(pt));
        return 0;
    }
    case WM_LBUTTONDBLCLK:
        ToggleFullscreen();
        return 0;
    case WM_CONTEXTMENU: {
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (pt.x == -1 && pt.y == -1) { pt = {0, 0}; ClientToScreen(hwnd_, &pt); }
        ShowMenu(pt);
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_F11) ToggleFullscreen();
        else if (wp == VK_ESCAPE) {
            if (focused_ >= 0) ToggleFocus(focused_);
            else if (fullscreen_) ToggleFullscreen();
        }
        return 0;
    case WM_CLOSE:
        SaveWindowPlacement();
        SaveSettings(settings_);
        DestroyWindow(hwnd_);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd_, 1);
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

    if (!settings_.configured) {
        status_ = L"Configure l'accès au DVR";
        InvalidateRect(hwnd_, nullptr, FALSE);
        if (ShowSettingsDialog(hwnd_, settings_)) SaveSettings(settings_);
    }
    StartStreaming();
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

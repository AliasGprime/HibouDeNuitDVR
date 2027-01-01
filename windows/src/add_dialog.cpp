#include "add_dialog.h"
#include "util.h"

#include <commctrl.h>
#include <algorithm>
#include <functional>
#include <memory>
#include <thread>

namespace {

enum {
    IDC_CHOICE = 700,     // + Source
    IDC_BACK = 710, IDC_KIND, IDC_NAME, IDC_HOST, IDC_PORT, IDC_USER, IDC_PASS, IDC_PATH, IDC_LOW, IDC_SHOWN, IDC_CHANNELS, IDC_USED,
    IDC_NOTE, IDC_LINK,
    IDC_CHECK = 740,      // + camera of the DVR
};
constexpr UINT WM_RELAY = WM_APP + 1;      // lp: RelayAnswer*, to be deleted

int Scaled(HWND h, int v) { return MulDiv(v, int(GetDpiForWindow(h)), 96); }

std::string Trimmed(std::wstring s) {
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    while (!s.empty() && iswspace(s.front())) s.erase(0, 1);
    return ToUtf8(s);
}

const wchar_t* KindNote(IpCamKind kind) {
    switch (kind) {
    case IpCamKind::Tapo: return L"Le compte créé dans la caméra elle-même (application Tapo → Paramètres avancés → Compte de la caméra), pas celui de TP-Link.";
    case IpCamKind::XiongMai: return L"Le mot de passe est celui de la caméra elle-même, pas forcément celui du compte de l'application du fabricant.";
    default: return L"Le chemin RTSP est donné par le fabricant. Par exemple : /live/ch0";
    }
}

class Dialog {
public:
    Dialog(HWND owner, SourceForm& form) : owner_(owner), form_(form) {}

    bool Run() {
        static bool registered = false;
        HINSTANCE inst = GetModuleHandleW(nullptr);
        if (!registered) {
            WNDCLASSEXW wc = {sizeof(wc)};
            wc.lpfnWndProc = Proc;
            wc.hInstance = inst;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
            wc.lpszClassName = L"HibouSource";
            RegisterClassExW(&wc);
            registered = true;
        }
        dpi_ = owner_ ? int(GetDpiForWindow(owner_)) : 96;
        NONCLIENTMETRICSW ncm = {sizeof(ncm)};
        SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi_);
        font_ = CreateFontIndirectW(&ncm.lfMessageFont);
        hwnd_ = CreateWindowExW(WS_EX_DLGMODALFRAME, L"HibouSource", L"", WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN, 0, 0, 100, 100,
                                owner_, nullptr, inst, this);
        canGoBack_ = form_.source == Source::None;
        for (int i = 0; i < 16; i++) shown_[i] = !form_.dvr.disabled.count(i);
        if (form_.isNew) form_.cam.path = IpCamConfig::kTapoPath;
        kind_ = form_.cam.Kind();
        link_ = StreamLink(form_.stream.video);
        Build();
        if (owner_) EnableWindow(owner_, FALSE);
        ShowWindow(hwnd_, SW_SHOW);
        SetForegroundWindow(hwnd_);
        FocusFirst();
        MSG m;
        while (!done_ && GetMessageW(&m, nullptr, 0, 0) > 0) {
            if (m.message == WM_KEYDOWN && m.wParam == VK_ESCAPE) { done_ = true; continue; }
            if (!IsDialogMessageW(hwnd_, &m)) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
        }
        if (owner_) EnableWindow(owner_, TRUE);
        DestroyWindow(hwnd_);
        DeleteObject(font_);
        if (owner_) SetForegroundWindow(owner_);
        return saved_;
    }

private:
    int S(int v) const { return MulDiv(v, dpi_, 96); }

    HWND Make(const wchar_t* cls, const std::wstring& text, DWORD style, int id, int x, int w, int h, DWORD ex = 0) {
        HWND c = CreateWindowExW(ex, cls, text.c_str(), WS_CHILD | WS_VISIBLE | style, x, y_, w, h, hwnd_, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)font_, TRUE);
        return c;
    }
    HWND Item(int id) const { return GetDlgItem(hwnd_, id); }
    std::wstring Text(int id) const {
        HWND h = Item(id);
        int n = GetWindowTextLengthW(h);
        std::wstring s(size_t(n) + 1, L'\0');
        GetWindowTextW(h, s.data(), n + 1);
        s.resize(size_t(n));
        return s;
    }
    bool Checked(int id) const { return SendMessageW(Item(id), BM_GETCHECK, 0, 0) == BST_CHECKED; }

    void Edit(const wchar_t* label, int id, const std::wstring& v, DWORD style, int x, int w) {
        Make(L"STATIC", label, SS_NOPREFIX, 0, x, w, S(18));
        y_ += S(18);
        Make(L"EDIT", v, WS_TABSTOP | ES_AUTOHSCROLL | style, id, x, w, S(24), WS_EX_CLIENTEDGE);
        y_ -= S(18);
    }
    void Field(const wchar_t* label, int id, const std::wstring& v, DWORD style = 0) {
        Edit(label, id, v, style, margin_, inner_);
        y_ += S(50);
    }
    void HostPort(const std::wstring& host, int port, const wchar_t* example) {
        const int portW = S(70), hostW = inner_ - portW - S(8);
        Edit(L"Adresse IP ou nom", IDC_HOST, host, 0, margin_, hostW);
        SendMessageW(Item(IDC_HOST), EM_SETCUEBANNER, TRUE, (LPARAM)example);
        Edit(L"Port", IDC_PORT, std::to_wstring(port), ES_NUMBER, margin_ + hostW + S(8), portW);
        y_ += S(50);
    }
    void Check(const wchar_t* text, int id, bool on) {
        Make(L"BUTTON", text, WS_TABSTOP | BS_AUTOCHECKBOX, id, margin_, inner_, S(22));
        SendMessageW(Item(id), BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
        y_ += S(26);
    }
    // As many lines as the text needs.
    void Note(const std::wstring& text, int lines = 0) {
        HDC dc = GetDC(hwnd_);
        HGDIOBJ old = SelectObject(dc, font_);
        RECT r = {0, 0, inner_, 0};
        DrawTextW(dc, text.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
        TEXTMETRICW tm;
        GetTextMetricsW(dc, &tm);
        SelectObject(dc, old);
        ReleaseDC(hwnd_, dc);
        const int h = std::max(int(r.bottom), int(tm.tmHeight) * lines) + S(2);
        Make(L"STATIC", text, SS_NOPREFIX, IDC_NOTE, margin_, inner_, h);
        y_ += h + S(10);
    }

    bool FromRelay() const { return form_.source == Source::IpCamera ? form_.cam.fromRelay : form_.source == Source::Swann && form_.dvrFromRelay; }

    void Build() {
        for (HWND c = GetWindow(hwnd_, GW_CHILD); c;) {
            HWND next = GetWindow(c, GW_HWNDNEXT);
            DestroyWindow(c);
            c = next;
        }
        margin_ = S(16);
        inner_ = S(400) - 2 * margin_;
        y_ = margin_;
        const wchar_t* title = L"Ajouter une caméra, un relais ou un stream";
        switch (form_.source) {
        case Source::None:
            Note(L"Que veux-tu ajouter ?");
            Choice(Source::IpCamera, L"Une caméra IP", L"Tapo, iCSee ou une autre marque");
            Choice(Source::Swann, L"Un DVR Swann", L"Toutes ses caméras d'un coup");
            Choice(Source::Relay, L"Un relais", L"Toutes les caméras qu'il connaît, d'un coup");
            Choice(Source::Stream, L"Un stream live", L"Un lien YouTube ou Angelcam");
            break;
        case Source::IpCamera:
            title = form_.isNew ? L"Ajouter une caméra IP" : L"Caméra IP";
            BuildCamera();
            break;
        case Source::Swann:
            title = form_.isNew ? L"Ajouter un DVR Swann" : L"DVR Swann";
            BuildSwann();
            break;
        case Source::Relay:
            title = form_.isNew ? L"Ajouter un relais" : L"Relais";
            BuildRelay();
            break;
        case Source::Stream:
            title = form_.isNew ? L"Ajouter un stream live" : L"Stream live";
            Field(L"Lien YouTube ou Angelcam", IDC_LINK, link_);
            SendMessageW(Item(IDC_LINK), EM_SETCUEBANNER, TRUE, (LPARAM)L"Par exemple : https://www.youtube.com/watch?v=…");
            Field(L"Nom (vide : le titre donné par le site)", IDC_NAME, form_.stream.name);
            SendMessageW(Item(IDC_NAME), EM_SETLIMITTEXT, 40, 0);
            y_ += S(2);
            Note(L"Pour YouTube, ouvre la vidéo ou le direct, puis copie son adresse.");
            break;
        }
        SetWindowTextW(hwnd_, title);
        const int bw = S(100), bh = S(28), right = margin_ + inner_;
        if (form_.source != Source::None && canGoBack_) Make(L"BUTTON", L"‹ Retour", WS_TABSTOP, IDC_BACK, margin_, bw, bh);
        if (form_.source != Source::None)
            Make(L"BUTTON", form_.isNew ? L"Ajouter" : L"Enregistrer", WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK, right - 2 * bw - S(8), bw, bh);
        Make(L"BUTTON", L"Annuler", WS_TABSTOP, IDCANCEL, right - bw, bw, bh);
        y_ += bh + margin_;

        RECT r = {0, 0, S(400), y_};
        AdjustWindowRectExForDpi(&r, GetWindowLongW(hwnd_, GWL_STYLE), FALSE, GetWindowLongW(hwnd_, GWL_EXSTYLE), dpi_);
        const int w = r.right - r.left, h = r.bottom - r.top;
        // In the middle of the application, but never out of the screen.
        HWND over = owner_ ? owner_ : hwnd_;
        MONITORINFO mi = {sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(over, MONITOR_DEFAULTTONEAREST), &mi);
        RECT o = mi.rcWork;
        if (owner_ && !IsIconic(owner_)) GetWindowRect(owner_, &o);
        const int x = std::max(mi.rcWork.left, std::min(mi.rcWork.right - w, o.left + (o.right - o.left - w) / 2));
        const int y = std::max(mi.rcWork.top, std::min(mi.rcWork.bottom - h, o.top + (o.bottom - o.top - h) / 2));
        SetWindowPos(hwnd_, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(hwnd_, nullptr, TRUE);
    }

    void Choice(Source source, const wchar_t* text, const wchar_t* note) {
        HWND b = Make(L"BUTTON", text, WS_TABSTOP | BS_COMMANDLINK, IDC_CHOICE + int(source), margin_, inner_, S(60));
        SendMessageW(b, BCM_SETNOTE, 0, (LPARAM)note);
        y_ += S(66);
    }

    void BuildCamera() {
        const IpCamConfig& c = form_.cam;
        if (!FromRelay()) {
            Make(L"STATIC", L"Service (marque)", 0, 0, margin_, inner_, S(18));
            y_ += S(18);
            HWND kind = Make(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, IDC_KIND, margin_, inner_, S(120));
            for (const wchar_t* k : {L"Tapo (TP-Link)", L"iCSee, XMEye", L"Autre marque"}) SendMessageW(kind, CB_ADDSTRING, 0, (LPARAM)k);
            SendMessageW(kind, CB_SETCURSEL, WPARAM(kind_), 0);
            y_ += S(32);
        }
        Field(L"Nom", IDC_NAME, FromUtf8(c.name));
        SendMessageW(Item(IDC_NAME), EM_SETCUEBANNER, TRUE, (LPARAM)L"Par exemple : Salon");
        SendMessageW(Item(IDC_NAME), EM_SETLIMITTEXT, 40, 0);
        if (!FromRelay()) {
            HostPort(FromUtf8(c.host), c.port, L"Par exemple : 192.168.1.50");
            Field(L"Identifiant", IDC_USER, FromUtf8(c.user));
            Field(L"Mot de passe", IDC_PASS, FromUtf8(c.password), ES_PASSWORD);
            if (kind_ == IpCamKind::Other) Field(L"Chemin RTSP", IDC_PATH, FromUtf8(c.Kind() == IpCamKind::Other ? c.path : ""));
        }
        Check(L"Image réduite (moins de travail pour l'ordinateur)", IDC_LOW, c.lowRes);
        if (!form_.isNew) Check(L"Afficher cette caméra", IDC_SHOWN, c.enabled);
        y_ += S(6);
        Note(FromRelay() ? L"Cette caméra vient du relais : son adresse (" + FromUtf8(c.host) + L") et son mot de passe suivent ce qui est réglé sur lui."
                             : std::wstring(KindNote(kind_)));
    }

    void BuildSwann() {
        if (form_.isNew && form_.hasDvr) Note(L"Ce DVR est déjà dans l'application, qui n'en accepte qu'un. Coche les caméras à remettre.");
        const DvrConfig& d = form_.dvr;
        if (!FromRelay()) {
            HostPort(d.host, d.port, L"Par exemple : 192.168.1.50");
            Field(L"Identifiant", IDC_USER, d.user);
            Field(L"Mot de passe", IDC_PASS, d.password, ES_PASSWORD);
            Field(L"Nombre de caméras (1 à 16)", IDC_CHANNELS, std::to_wstring(d.channels), ES_NUMBER);
        }
        Make(L"STATIC", L"Caméras à afficher (les autres sont cachées)", 0, 0, margin_, inner_, S(18));
        y_ += S(20);
        for (int i = 0; i < d.channels; i++) {
            const int row = i / 4, col = i % 4, top = y_;
            y_ += row * S(24);
            Make(L"BUTTON", std::to_wstring(i + 1), WS_TABSTOP | BS_AUTOCHECKBOX, IDC_CHECK + i, margin_ + col * inner_ / 4, inner_ / 4, S(22));
            y_ = top;
            SendMessageW(Item(IDC_CHECK + i), BM_SETCHECK, shown_[i] ? BST_CHECKED : BST_UNCHECKED, 0);
        }
        y_ += (d.channels + 3) / 4 * S(24) + S(10);
        if (FromRelay()) Note(L"Ce DVR vient du relais : son adresse (" + d.host + L") et son mot de passe suivent ce qui est réglé sur lui.");
    }

    void BuildRelay() {
        if (form_.isNew && form_.hasRelay) Note(L"Ce relais est déjà dans l'application, qui n'en accepte qu'un. « Ajouter » remet toutes ses caméras, même celles que tu as supprimées.");
        const RelayConfig& r = form_.relay;
        HostPort(FromUtf8(r.host), r.port, L"Par exemple : 192.168.1.60");
        Field(L"Identifiant du relais", IDC_USER, FromUtf8(r.user));
        Field(L"Mot de passe du relais", IDC_PASS, FromUtf8(r.password), ES_PASSWORD);
        if (!form_.isNew) Check(L"Passer par ce relais", IDC_USED, r.enabled);
        y_ += S(2);
        Note(kRelayNote, 3);
    }
    static constexpr const wchar_t* kRelayNote =
        L"Toutes ses caméras s'ajoutent d'un coup, avec leur adresse. Si le relais s'arrête, l'application va directement à elles, puis revient à lui dès qu'il répond.";

    // What is typed, back into form_.
    void Harvest() {
        if (form_.source == Source::Stream) {
            link_ = Text(IDC_LINK);
            form_.stream.name = FromUtf8(Trimmed(Text(IDC_NAME)));
            return;
        }
        auto port = [&](int def) { const int n = _wtoi(Text(IDC_PORT).c_str()); return n > 0 && n < 65536 ? n : def; };
        if (form_.source == Source::IpCamera) {
            IpCamConfig& c = form_.cam;
            c.name = Trimmed(Text(IDC_NAME));
            c.lowRes = Checked(IDC_LOW);
            if (!form_.isNew) c.enabled = Checked(IDC_SHOWN);
            if (FromRelay()) return;
            c.host = Trimmed(Text(IDC_HOST));
            c.port = port(554);
            c.user = Trimmed(Text(IDC_USER));
            c.password = ToUtf8(Text(IDC_PASS));
            if (kind_ == IpCamKind::Tapo) c.path = IpCamConfig::kTapoPath;
            else if (kind_ == IpCamKind::XiongMai) c.path.clear();
            else if (c.path = Trimmed(Text(IDC_PATH)); c.path.empty()) c.path = "/";
        } else if (form_.source == Source::Swann && Item(IDC_CHECK)) {
            DvrConfig& d = form_.dvr;
            d.disabled.clear();
            for (int i = 0; i < d.channels; i++) if (!shown_[i]) d.disabled.insert(i);
            if (FromRelay()) return;
            d.host = FromUtf8(Trimmed(Text(IDC_HOST)));
            d.port = port(9000);
            d.user = FromUtf8(Trimmed(Text(IDC_USER)));
            d.password = Text(IDC_PASS);
        } else if (form_.source == Source::Relay && Item(IDC_HOST)) {
            RelayConfig& r = form_.relay;
            r.host = Trimmed(Text(IDC_HOST));
            r.port = port(8554);
            r.user = Trimmed(Text(IDC_USER));
            r.password = ToUtf8(Text(IDC_PASS));
            r.enabled = form_.isNew || Checked(IDC_USED);
        }
    }

    void FocusFirst() {
        HWND first = form_.source == Source::None ? Item(IDC_CHOICE + 1)
                   : form_.source == Source::IpCamera ? (form_.isNew ? Item(IDC_KIND) : Item(IDC_NAME)) : form_.source == Source::Stream ? Item(IDC_LINK) : Item(IDC_HOST);
        if (!first) first = GetNextDlgTabItem(hwnd_, nullptr, FALSE);
        SetFocus(first);
    }

    void Finish() { saved_ = done_ = true; }

    void Save() {
        if (form_.source == Source::Swann) Recount();      // typed just before Enter
        Harvest();
        if (form_.source == Source::Stream) {
            const std::wstring video = StreamId(link_);
            if (video.empty()) {
                MessageBoxW(hwnd_, L"Ce lien n'est ni une vidéo YouTube, ni une caméra Angelcam.\n\nPour YouTube, ouvre la vidéo ou le direct, puis copie son adresse. Par exemple :\n"
                            L"https://www.youtube.com/watch?v=…\nhttps://v.angelcam.com/iframe?v=…", APP_NAME, MB_ICONWARNING);
                SetFocus(Item(IDC_LINK));
                return;
            }
            if (video != form_.stream.video) form_.stream.title.clear();
            form_.stream.video = video;
            Finish();
            return;
        }
        const bool relay = form_.source == Source::Relay;
        const bool noHost = relay ? form_.relay.host.empty() : form_.source == Source::Swann ? form_.dvr.host.empty() : form_.cam.host.empty();
        if (noHost) {
            MessageBoxW(hwnd_, relay ? L"Il manque l'adresse du relais. Par exemple : 192.168.1.60" : L"Il manque l'adresse. Par exemple : 192.168.1.50", APP_NAME, MB_ICONWARNING);
            SetFocus(Item(IDC_HOST));
            return;
        }
        if (!relay || !form_.relay.enabled) { Finish(); return; }
        // The relay is asked for its cameras before anything is kept.
        SetWindowTextW(Item(IDC_NOTE), L"Connexion au relais…");
        for (int id : {int(IDOK), int(IDC_BACK), int(IDC_HOST), int(IDC_PORT), int(IDC_USER), int(IDC_PASS), int(IDC_USED)})
            if (Item(id)) EnableWindow(Item(id), FALSE);
        SetFocus(Item(IDCANCEL));
        std::thread([hwnd = hwnd_, config = form_.relay] {
            auto* a = new RelayAnswer(AskRelay(config));
            if (!PostMessageW(hwnd, WM_RELAY, 0, (LPARAM)a)) delete a;
        }).detach();
    }

    void OnRelay(const RelayAnswer& a) {
        const wchar_t* problem = nullptr;
        switch (a.result) {
        case RelayAnswer::Ok: break;
        case RelayAnswer::Refused: problem = L"Le relais refuse cet identifiant ou ce mot de passe. Ce sont ceux choisis sur le relais, pas ceux d'une caméra."; break;
        case RelayAnswer::Absent: problem = L"Le relais ne répond pas à cette adresse. Vérifie l'adresse et le port, et que l'ordinateur du relais est allumé."; break;
        case RelayAnswer::TooOld: problem = L"Le relais répond, mais sa version est trop ancienne pour donner ses caméras : il faut le mettre à jour."; break;
        default: problem = L"Le relais n'a pas répondu comme prévu. Réessaie dans un instant."; break;
        }
        if (!problem) {
            form_.cameras = a.cameras;
            form_.answered = true;
            Finish();
            return;
        }
        // Already in the application: its settings may be changed while it is off.
        if (!form_.isNew && a.result != RelayAnswer::Refused) {
            if (MessageBoxW(hwnd_, (std::wstring(problem) + L"\n\nEnregistrer quand même ?").c_str(), APP_NAME, MB_YESNO | MB_ICONWARNING) == IDYES) {
                Finish();
                return;
            }
        } else {
            MessageBoxW(hwnd_, problem, APP_NAME, MB_ICONWARNING);
        }
        Build();
        SetFocus(Item(a.result == RelayAnswer::Refused ? IDC_PASS : IDC_HOST));
    }

    void OnCommand(int id, int code) {
        if (id == IDOK) { if (Item(IDOK) && IsWindowEnabled(Item(IDOK))) Save(); return; }
        if (id == IDCANCEL) { done_ = true; return; }
        if (id > IDC_CHOICE && id <= IDC_CHOICE + int(Source::Stream)) {
            form_.source = Source(id - IDC_CHOICE);
            Build();
            FocusFirst();
        } else if (id == IDC_BACK) {
            Harvest();
            form_.source = Source::None;
            Build();
            FocusFirst();
        } else if (id == IDC_KIND && code == CBN_SELCHANGE) {
            Harvest();
            kind_ = IpCamKind(SendMessageW(Item(IDC_KIND), CB_GETCURSEL, 0, 0));
            // The account every iCSee camera comes with.
            if (kind_ == IpCamKind::XiongMai && form_.cam.user.empty()) form_.cam.user = "admin";
            else if (kind_ == IpCamKind::Tapo && form_.cam.user == "admin") form_.cam.user.clear();
            Build();
            SetFocus(Item(IDC_KIND));
        } else if (id == IDC_CHANNELS && code == EN_CHANGE) {
            Recount();
        } else if (id >= IDC_CHECK && id < IDC_CHECK + 16 && code == BN_CLICKED) {
            shown_[id - IDC_CHECK] = Checked(id);
        }
    }

    // The number of cameras changed: as many boxes.
    void Recount() {
        const int n = Item(IDC_CHANNELS) ? std::min(_wtoi(Text(IDC_CHANNELS).c_str()), 16) : 0;
        if (n < 1 || n == form_.dvr.channels) return;      // being typed
        Harvest();
        form_.dvr.channels = n;
        Build();
        SetFocus(Item(IDC_CHANNELS));
        SendMessageW(Item(IDC_CHANNELS), EM_SETSEL, 9, 9);
    }

    static LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        auto* d = reinterpret_cast<Dialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        switch (msg) {
        case WM_NCCREATE:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            break;
        case WM_COMMAND:
            // Later: the control that sends this must not be destroyed while it does.
            PostMessageW(hwnd, WM_LATER, wp, 0);
            return 0;
        case WM_LATER:
            d->OnCommand(LOWORD(wp), HIWORD(wp));
            return 0;
        case WM_RELAY: {
            const std::unique_ptr<RelayAnswer> a(reinterpret_cast<RelayAnswer*>(lp));
            d->OnRelay(*a);
            return 0;
        }
        case WM_CLOSE:
            d->done_ = true;
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    static constexpr UINT WM_LATER = WM_APP + 2;

    HWND owner_, hwnd_ = nullptr;
    SourceForm& form_;
    HFONT font_ = nullptr;
    int dpi_ = 96, margin_ = 0, inner_ = 0, y_ = 0;
    bool canGoBack_ = false, done_ = false;
    bool shown_[16] = {};
    IpCamKind kind_ = IpCamKind::Tapo;
    std::wstring link_;            // of the stream, as typed
    bool saved_ = false;
};

// ---------------------------------------------------------------- the list

class Manager {
public:
    Manager(HWND owner, const CameraActions& actions) : owner_(owner), do_(actions) {}

    void Run() {
        static bool registered = false;
        HINSTANCE inst = GetModuleHandleW(nullptr);
        if (!registered) {
            WNDCLASSEXW wc = {sizeof(wc)};
            wc.lpfnWndProc = Proc;
            wc.hInstance = inst;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
            wc.lpszClassName = L"HibouCameras";
            RegisterClassExW(&wc);
            registered = true;
        }
        const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
        RECT o;
        GetWindowRect(owner_, &o);
        hwnd_ = CreateWindowExW(WS_EX_DLGMODALFRAME, L"HibouCameras", L"Gestion des caméras", style, o.left, o.top, 100, 100, owner_, nullptr, inst, this);
        const int dpi = int(GetDpiForWindow(hwnd_));
        auto S = [&](int v) { return Scaled(hwnd_, v); };
        NONCLIENTMETRICSW ncm = {sizeof(ncm)};
        SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi);
        HFONT font = CreateFontIndirectW(&ncm.lfMessageFont);
        const int margin = S(16), gap = S(8), bw = S(100), bh = S(30), listH = S(290), inner = 5 * bw + 4 * gap;
        int y = margin;
        auto make = [&](const wchar_t* cls, const wchar_t* t, DWORD s, int id, int x, int w, int h, DWORD ex = 0) {
            HWND c = CreateWindowExW(ex, cls, t, WS_CHILD | WS_VISIBLE | s, x, y, w, h, hwnd_, (HMENU)(INT_PTR)id, inst, nullptr);
            SendMessageW(c, WM_SETFONT, (WPARAM)font, TRUE);
            return c;
        };
        list_ = make(L"LISTBOX", L"", WS_TABSTOP | WS_CLIPSIBLINGS | WS_VSCROLL | LBS_NOTIFY | LBS_EXTENDEDSEL | LBS_USETABSTOPS | LBS_NOINTEGRALHEIGHT, ID_LIST, margin, inner, listH, WS_EX_CLIENTEDGE);
        SendMessageW(list_, LB_SETITEMHEIGHT, 0, S(22));
        const int tab = 110;                                            // in quarters of the average character
        SendMessageW(list_, LB_SETTABSTOPS, 1, (LPARAM)&tab);
        empty_ = CreateWindowExW(0, L"STATIC", L"Aucune caméra pour l'instant.\nClique sur « Ajouter » pour commencer.", WS_CHILD | SS_CENTER | SS_NOPREFIX,
                                 margin + S(10), y + listH / 2 - S(20), inner - S(20), S(40), hwnd_, (HMENU)ID_EMPTY, inst, nullptr);
        SendMessageW(empty_, WM_SETFONT, (WPARAM)font, TRUE);
        SetWindowPos(empty_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        y += listH + S(10);
        int x = margin;
        HWND add = nullptr;
        for (auto [id, text] : {std::pair(int(ID_ADD), L"Ajouter…"), std::pair(int(ID_SETTINGS), L"Éditer…"), std::pair(int(ID_REMOVE), L"Supprimer"), std::pair(int(ID_RENAME), L"Renommer…"), std::pair(int(ID_HIDE), L"Cacher")}) {
            HWND b = make(L"BUTTON", text, WS_TABSTOP, id, x, bw, bh);
            if (id == ID_ADD) add = b;
            x += bw + gap;
        }
        y += bh + S(16);
        make(L"BUTTON", L"Fermer", WS_TABSTOP, IDCANCEL, margin + inner - bw, bw, bh);
        y += bh + margin;
        RECT r = {0, 0, inner + 2 * margin, y};
        AdjustWindowRectExForDpi(&r, style, FALSE, WS_EX_DLGMODALFRAME, dpi);
        const int w = r.right - r.left, h = r.bottom - r.top;
        MONITORINFO mi = {sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(owner_, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowPos(hwnd_, nullptr, std::max(mi.rcWork.left, std::min(mi.rcWork.right - w, o.left + (o.right - o.left - w) / 2)),
                     std::max(mi.rcWork.top, std::min(mi.rcWork.bottom - h, o.top + (o.bottom - o.top - h) / 2)), w, h, SWP_NOZORDER);
        Fill();
        SetTimer(hwnd_, 1, 1000, nullptr);
        EnableWindow(owner_, FALSE);
        ShowWindow(hwnd_, SW_SHOW);
        SetForegroundWindow(hwnd_);
        SetFocus(rows_.empty() ? add : list_);
        MSG m;
        while (!done_ && GetMessageW(&m, nullptr, 0, 0) > 0) {
            if (m.message == WM_KEYDOWN && m.wParam == VK_ESCAPE) { done_ = true; continue; }
            if (m.message == WM_KEYDOWN && m.hwnd == list_ && (m.wParam == VK_DELETE || m.wParam == VK_F2)) {
                Do(m.wParam == VK_DELETE ? ID_REMOVE : ID_RENAME);
                continue;
            }
            if (!IsDialogMessageW(hwnd_, &m)) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
        }
        EnableWindow(owner_, TRUE);
        DestroyWindow(hwnd_);
        DeleteObject(font);
        SetForegroundWindow(owner_);
    }

private:
    enum { ID_LIST = 800, ID_EMPTY, ID_ADD, ID_REMOVE, ID_RENAME, ID_HIDE, ID_SETTINGS };

    std::vector<int> Selected() const {
        std::vector<int> v;
        for (size_t i = 0; i < rows_.size(); i++) if (SendMessageW(list_, LB_GETSEL, i, 0) > 0) v.push_back(rows_[i].id);
        return v;
    }

    // The list again, with the same lines selected.
    void Fill() {
        const std::vector<int> selected = Selected();
        const LRESULT top = SendMessageW(list_, LB_GETTOPINDEX, 0, 0);
        rows_ = do_.rows();
        SendMessageW(list_, WM_SETREDRAW, FALSE, 0);
        SendMessageW(list_, LB_RESETCONTENT, 0, 0);
        for (CameraRow r : rows_) {
            std::replace(r.name.begin(), r.name.end(), L'\t', L' ');
            if (const size_t room = r.hidden ? 22 : 30; r.name.size() > room) r.name = r.name.substr(0, room - 1) + L"…";     // the title of a video
            SendMessageW(list_, LB_ADDSTRING, 0, (LPARAM)(r.name + (r.hidden ? L" (cachée)" : L"") + L"\t" + r.origin).c_str());
        }
        for (size_t i = 0; i < rows_.size(); i++)
            if (std::find(selected.begin(), selected.end(), rows_[i].id) != selected.end()) SendMessageW(list_, LB_SETSEL, TRUE, LPARAM(i));
        SendMessageW(list_, LB_SETTOPINDEX, WPARAM(top), 0);
        SendMessageW(list_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(list_, nullptr, TRUE);
        ShowWindow(empty_, rows_.empty() ? SW_SHOW : SW_HIDE);
        Buttons();
    }

    void Buttons() {
        const std::vector<int> s = Selected();
        const bool cameras = !s.empty() && s.back() != kRelayRow;       // the relay is the last line
        const bool on[] = {!s.empty(), s.size() == 1 && cameras, cameras, s.size() == 1};
        SetWindowTextW(GetDlgItem(hwnd_, ID_HIDE), cameras && !AnyShown(s) ? L"Afficher" : L"Cacher");
        for (int i = 0; i < 4; i++) {
            HWND b = GetDlgItem(hwnd_, ID_REMOVE + i);
            if (!on[i] && GetFocus() == b) SetFocus(list_);     // a button that goes grey must not keep the keyboard
            EnableWindow(b, on[i]);
        }
    }

    bool AnyShown(const std::vector<int>& ids) const {
        return std::any_of(rows_.begin(), rows_.end(), [&](const CameraRow& r) { return !r.hidden && std::find(ids.begin(), ids.end(), r.id) != ids.end(); });
    }

    void Do(int id) {
        const std::vector<int> s = Selected();
        if (id == ID_ADD) do_.add(hwnd_);
        else if (id == ID_REMOVE && !s.empty()) do_.remove(hwnd_, s);
        else if (id == ID_RENAME && s.size() == 1 && s[0] != kRelayRow) do_.rename(hwnd_, s[0]);
        else if (id == ID_HIDE && !s.empty() && s.back() != kRelayRow) do_.hide(s, AnyShown(s));
        else if (id == ID_SETTINGS && s.size() == 1) do_.settings(hwnd_, s[0]);
        else return;
        Fill();
    }

    static LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        auto* d = reinterpret_cast<Manager*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        switch (msg) {
        case WM_NCCREATE:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            break;
        case WM_COMMAND:
            if (LOWORD(wp) == IDCANCEL) d->done_ = true;
            else if (LOWORD(wp) != ID_LIST) d->Do(LOWORD(wp));
            else if (HIWORD(wp) == LBN_SELCHANGE || HIWORD(wp) == LBN_SELCANCEL) d->Buttons();
            else if (HIWORD(wp) == LBN_DBLCLK) d->Do(ID_SETTINGS);
            return 0;
        case WM_TIMER: {                                        // the title of a new stream comes a little later
            const std::vector<CameraRow> now = d->do_.rows();
            if (!std::equal(now.begin(), now.end(), d->rows_.begin(), d->rows_.end(), [](const CameraRow& a, const CameraRow& b) { return a.id == b.id && a.name == b.name; })) d->Fill();
            return 0;
        }
        case WM_CTLCOLORSTATIC:
            if (HWND(lp) == d->empty_) {                        // over the list
                SetTextColor(HDC(wp), GetSysColor(COLOR_GRAYTEXT));
                SetBkColor(HDC(wp), GetSysColor(COLOR_WINDOW));
                return LRESULT(GetSysColorBrush(COLOR_WINDOW));
            }
            break;
        case WM_CLOSE:
            d->done_ = true;
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    HWND owner_, hwnd_ = nullptr, list_ = nullptr, empty_ = nullptr;
    const CameraActions& do_;
    std::vector<CameraRow> rows_;
    bool done_ = false;
};

}  // namespace

bool ShowSourceDialog(HWND owner, SourceForm& form) { return Dialog(owner, form).Run(); }
void ShowCameraManager(HWND owner, const CameraActions& actions) { Manager(owner, actions).Run(); }

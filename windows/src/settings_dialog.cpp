#include "settings_dialog.h"
#include "util.h"

#include <commctrl.h>
#include <vector>

namespace {

enum { IDC_HOST = 100, IDC_PORT, IDC_USER, IDC_PASS, IDC_CHANNELS, IDC_UPDATES, IDC_CHECK0 = 200, IDC_LABEL0 = 300 };

struct DialogState {
    AppSettings* settings = nullptr;
    AppSettings edited;
    bool saved = false;
    bool done = false;
    HFONT font = nullptr;
    int dpi = 96;
    HWND hwnd = nullptr;
    HWND host = nullptr, port = nullptr, user = nullptr, pass = nullptr, channels = nullptr, updates = nullptr;
    HWND checksLabel = nullptr, save = nullptr, cancel = nullptr;
    std::vector<HWND> checks;
    bool enabled[16];
};

int S(const DialogState* st, int v) { return MulDiv(v, st->dpi, 96); }

HWND Make(DialogState* st, const wchar_t* cls, const wchar_t* text, DWORD style, int id, DWORD exStyle = 0) {
    HWND h = CreateWindowExW(exStyle, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, st->hwnd,
                             (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(h, WM_SETFONT, (WPARAM)st->font, TRUE);
    return h;
}

std::wstring Text(HWND h) {
    int n = GetWindowTextLengthW(h);
    std::wstring s(size_t(n) + 1, L'\0');
    GetWindowTextW(h, s.data(), n + 1);
    s.resize(size_t(n));
    return s;
}

int ChannelCount(DialogState* st) {
    int n = _wtoi(Text(st->channels).c_str());
    return n < 0 ? 0 : n > 16 ? 16 : n;
}

void Layout(DialogState* st);

void RebuildChecks(DialogState* st) {
    for (HWND h : st->checks) DestroyWindow(h);
    st->checks.clear();
    int n = ChannelCount(st);
    for (int ch = 0; ch < n; ch++) {
        HWND c = Make(st, L"BUTTON", std::to_wstring(ch + 1).c_str(), WS_TABSTOP | BS_AUTOCHECKBOX, IDC_CHECK0 + ch);
        SendMessageW(c, BM_SETCHECK, st->enabled[ch] ? BST_CHECKED : BST_UNCHECKED, 0);
        st->checks.push_back(c);
    }
    Layout(st);
}

// Places the controls and resizes the window to fit them.
void Layout(DialogState* st) {
    const int margin = S(st, 16), labelH = S(st, 18), editH = S(st, 24), gap = S(st, 8), width = S(st, 380);
    int y = margin;
    struct Field { HWND label; HWND edit; };
    HWND labels[5];
    for (int i = 0; i < 5; i++) labels[i] = GetDlgItem(st->hwnd, IDC_LABEL0 + i);
    HWND edits[5] = {st->host, st->port, st->user, st->pass, st->channels};
    for (int i = 0; i < 5; i++) {
        MoveWindow(labels[i], margin, y, width - 2 * margin, labelH, TRUE);
        y += labelH;
        MoveWindow(edits[i], margin, y, width - 2 * margin, editH, TRUE);
        y += editH + gap;
    }
    MoveWindow(st->checksLabel, margin, y, width - 2 * margin, labelH, TRUE);
    y += labelH + S(st, 2);
    int colW = (width - 2 * margin) / 4;
    for (size_t i = 0; i < st->checks.size(); i++) {
        MoveWindow(st->checks[i], margin + int(i % 4) * colW, y + int(i / 4) * S(st, 24), colW, S(st, 22), TRUE);
    }
    y += int((st->checks.size() + 3) / 4) * S(st, 24) + gap;
    MoveWindow(st->updates, margin, y, width - 2 * margin, S(st, 22), TRUE);
    y += S(st, 22) + gap * 2;
    int bw = S(st, 100), bh = S(st, 28);
    MoveWindow(st->cancel, width - margin - bw, y, bw, bh, TRUE);
    MoveWindow(st->save, width - margin - 2 * bw - gap, y, bw, bh, TRUE);
    y += bh + margin;

    RECT r = {0, 0, width, y};
    AdjustWindowRectExForDpi(&r, GetWindowLongW(st->hwnd, GWL_STYLE), FALSE, GetWindowLongW(st->hwnd, GWL_EXSTYLE), st->dpi);
    SetWindowPos(st->hwnd, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
}

void Save(DialogState* st) {
    AppSettings& e = st->edited;
    e.dvr.host = Text(st->host);
    while (!e.dvr.host.empty() && iswspace(e.dvr.host.back())) e.dvr.host.pop_back();
    while (!e.dvr.host.empty() && iswspace(e.dvr.host.front())) e.dvr.host.erase(0, 1);
    int port = _wtoi(Text(st->port).c_str());
    e.dvr.port = port > 0 && port < 65536 ? port : 9000;
    e.dvr.user = Text(st->user);
    e.dvr.password = Text(st->pass);
    int n = ChannelCount(st);
    e.dvr.channels = n < 1 ? 8 : n;
    e.dvr.disabled.clear();
    for (int ch = 0; ch < e.dvr.channels; ch++) if (!st->enabled[ch]) e.dvr.disabled.insert(ch);
    e.checkUpdates = SendMessageW(st->updates, BM_GETCHECK, 0, 0) == BST_CHECKED;
    e.configured = true;
    *st->settings = e;
    st->saved = true;
    st->done = true;
}

LRESULT CALLBACK DialogProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<DialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_NCCREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        break;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (id == IDOK) { Save(st); return 0; }
        if (id == IDCANCEL) { st->done = true; return 0; }
        if (id == IDC_CHANNELS && code == EN_CHANGE) { RebuildChecks(st); return 0; }
        if (id >= IDC_CHECK0 && id < IDC_CHECK0 + 16 && code == BN_CLICKED) {
            st->enabled[id - IDC_CHECK0] = SendMessageW((HWND)lp, BM_GETCHECK, 0, 0) == BST_CHECKED;
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        st->done = true;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

bool ShowSettingsDialog(HWND owner, AppSettings& settings) {
    static bool registered = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = DialogProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
        wc.lpszClassName = L"HibouSettings";
        RegisterClassExW(&wc);
        registered = true;
    }
    DialogState st;
    st.settings = &settings;
    st.edited = settings;
    for (int i = 0; i < 16; i++) st.enabled[i] = settings.dvr.disabled.count(i) == 0;
    st.dpi = owner ? int(GetDpiForWindow(owner)) : 96;

    NONCLIENTMETRICSW ncm = {sizeof(ncm)};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, st.dpi);
    st.font = CreateFontIndirectW(&ncm.lfMessageFont);

    st.hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"HibouSettings", L"Réglages du DVR",
                              WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 400, 600,
                              owner, nullptr, inst, &st);
    const wchar_t* labelText[5] = {L"Adresse IP ou nom", L"Port", L"Identifiant", L"Mot de passe", L"Nombre de caméras"};
    for (int i = 0; i < 5; i++) Make(&st, L"STATIC", labelText[i], 0, IDC_LABEL0 + i);
    st.host = Make(&st, L"EDIT", settings.dvr.host.c_str(), WS_TABSTOP | ES_AUTOHSCROLL, IDC_HOST, WS_EX_CLIENTEDGE);
    st.port = Make(&st, L"EDIT", std::to_wstring(settings.dvr.port).c_str(), WS_TABSTOP | ES_NUMBER, IDC_PORT, WS_EX_CLIENTEDGE);
    st.user = Make(&st, L"EDIT", settings.dvr.user.c_str(), WS_TABSTOP | ES_AUTOHSCROLL, IDC_USER, WS_EX_CLIENTEDGE);
    st.pass = Make(&st, L"EDIT", settings.dvr.password.c_str(), WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL, IDC_PASS, WS_EX_CLIENTEDGE);
    st.channels = Make(&st, L"EDIT", std::to_wstring(settings.dvr.channels).c_str(), WS_TABSTOP | ES_NUMBER, IDC_CHANNELS, WS_EX_CLIENTEDGE);
    st.checksLabel = Make(&st, L"STATIC", L"Caméras actives (décocher pour ne rien recevoir)", 0, IDC_LABEL0 + 5);
    st.updates = Make(&st, L"BUTTON", L"Vérifier les mises à jour au démarrage", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_UPDATES);
    SendMessageW(st.updates, BM_SETCHECK, settings.checkUpdates ? BST_CHECKED : BST_UNCHECKED, 0);
    st.save = Make(&st, L"BUTTON", L"Enregistrer", WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK);
    st.cancel = Make(&st, L"BUTTON", L"Annuler", WS_TABSTOP, IDCANCEL);
    RebuildChecks(&st);

    // Center on the owner.
    RECT ro, rd;
    if (owner) GetWindowRect(owner, &ro); else SystemParametersInfoW(SPI_GETWORKAREA, 0, &ro, 0);
    GetWindowRect(st.hwnd, &rd);
    int w = rd.right - rd.left, h = rd.bottom - rd.top;
    SetWindowPos(st.hwnd, nullptr, ro.left + (ro.right - ro.left - w) / 2, ro.top + (ro.bottom - ro.top - h) / 2,
                 0, 0, SWP_NOSIZE | SWP_NOZORDER);

    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(st.hwnd, SW_SHOW);
    SetForegroundWindow(st.hwnd);
    SetFocus(settings.configured ? st.host : st.pass);
    MSG m;
    while (!st.done && GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (m.message == WM_KEYDOWN && m.wParam == VK_ESCAPE) { st.done = true; continue; }
        if (!IsDialogMessageW(st.hwnd, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    if (owner) EnableWindow(owner, TRUE);
    DestroyWindow(st.hwnd);
    DeleteObject(st.font);
    if (owner) SetForegroundWindow(owner);
    return st.saved;
}

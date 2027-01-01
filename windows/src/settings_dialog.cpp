#include "settings_dialog.h"
#include "util.h"

#include <commctrl.h>
#include <commdlg.h>
#include <functional>
#include <vector>

namespace {

enum { IDC_HOST = 100, IDC_PORT, IDC_USER, IDC_PASS, IDC_CHANNELS, IDC_UPDATES, IDC_DOUBLECLICK, IDC_PERF, IDC_HIDETEXT, IDC_CHECK0 = 200, IDC_LABEL0 = 300 };

struct DialogState {
    AppSettings* settings = nullptr;
    AppSettings edited;
    bool saved = false;
    bool done = false;
    HFONT font = nullptr;
    int dpi = 96;
    HWND hwnd = nullptr;
    HWND host = nullptr, port = nullptr, user = nullptr, pass = nullptr, channels = nullptr, updates = nullptr, doubleClick = nullptr, perf = nullptr, hideText = nullptr;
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
    MoveWindow(st->perf, margin, y, width - 2 * margin, S(st, 22), TRUE);
    y += S(st, 22) + S(st, 4);
    MoveWindow(st->hideText, margin, y, width - 2 * margin, S(st, 22), TRUE);
    y += S(st, 22) + S(st, 4);
    MoveWindow(st->doubleClick, margin, y, width - 2 * margin, S(st, 22), TRUE);
    y += S(st, 22) + S(st, 4);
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
    e.hideText = SendMessageW(st->hideText, BM_GETCHECK, 0, 0) == BST_CHECKED;
    e.focusDoubleClick = SendMessageW(st->doubleClick, BM_GETCHECK, 0, 0) == BST_CHECKED;
    e.perf.enabled = SendMessageW(st->perf, BM_GETCHECK, 0, 0) == BST_CHECKED;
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
    st.perf = Make(&st, L"BUTTON", L"Widget « Performances » (état de l'ordinateur)", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_PERF);
    SendMessageW(st.perf, BM_SETCHECK, settings.perf.enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    st.hideText = Make(&st, L"BUTTON", L"Masquer les textes sur les images (nom, images/s)", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_HIDETEXT);
    SendMessageW(st.hideText, BM_SETCHECK, settings.hideText ? BST_CHECKED : BST_UNCHECKED, 0);
    st.doubleClick = Make(&st, L"BUTTON", L"Double-clic pour afficher une caméra seule (sinon un seul clic)",
                          WS_TABSTOP | BS_AUTOCHECKBOX, IDC_DOUBLECLICK);
    SendMessageW(st.doubleClick, BM_SETCHECK, settings.focusDoubleClick ? BST_CHECKED : BST_UNCHECKED, 0);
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

// ---------------------------------------------------------------- "Performances" widget

namespace {

enum { IDC_PERF_LIST = 400, IDC_PERF_UP, IDC_PERF_DOWN, IDC_PERF_COLOR, IDC_PERF_BLACK, IDC_PERF_SWATCH };

struct PerfDialogState {
    bool done = false, ok = false;
    HWND list = nullptr;
    int dragged = -1;   // row being dragged, -1 = none
    HWND swatch = nullptr;
    HBRUSH brush = nullptr;             // color of the swatch
    unsigned background = 0;            // 0xRRGGBB
};

void SetPerfBackground(PerfDialogState* st, unsigned rgb) {
    st->background = rgb;
    if (st->brush) DeleteObject(st->brush);
    st->brush = CreateSolidBrush(RGB(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255));
    if (st->swatch) InvalidateRect(st->swatch, nullptr, TRUE);
}

void ChoosePerfBackground(HWND owner, PerfDialogState* st) {
    static COLORREF custom[16] = {RGB(0, 0, 0), RGB(19, 22, 28), RGB(16, 28, 48), RGB(18, 40, 26), RGB(48, 18, 22)};
    unsigned c = st->background;
    CHOOSECOLORW cc = {sizeof(cc)};
    cc.hwndOwner = owner;
    cc.rgbResult = RGB(c >> 16 & 255, c >> 8 & 255, c & 255);
    cc.lpCustColors = custom;
    cc.Flags = CC_FULLOPEN | CC_RGBINIT;
    if (ChooseColorW(&cc))
        SetPerfBackground(st, unsigned(GetRValue(cc.rgbResult)) << 16 | unsigned(GetGValue(cc.rgbResult)) << 8 | GetBValue(cc.rgbResult));
}

int PerfRowItem(HWND list, int row) {
    LVITEMW it = {};
    it.mask = LVIF_PARAM;
    it.iItem = row;
    ListView_GetItem(list, &it);
    return int(it.lParam);
}

void SetPerfRow(HWND list, int row, int item, bool checked) {
    LVITEMW it = {};
    it.mask = LVIF_PARAM | LVIF_TEXT;
    it.iItem = row;
    it.lParam = item;
    it.pszText = const_cast<wchar_t*>(PerfItemName(item));
    ListView_SetItem(list, &it);
    ListView_SetCheckState(list, row, checked);
}

// Moves a row to another position, one step at a time so that the others keep their order.
void MovePerfRow(HWND list, int row, int to) {
    if (row < 0 || to < 0 || to >= ListView_GetItemCount(list)) return;
    while (row != to) {
        int next = row + (to > row ? 1 : -1);
        int a = PerfRowItem(list, row), b = PerfRowItem(list, next);
        bool ca = ListView_GetCheckState(list, row) != 0, cb = ListView_GetCheckState(list, next) != 0;
        SetPerfRow(list, row, b, cb);
        SetPerfRow(list, next, a, ca);
        row = next;
    }
    ListView_SetItemState(list, to, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
}

LRESULT CALLBACK PerfProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<PerfDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
    } else if (msg == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
        st->ok = LOWORD(wp) == IDOK;
        st->done = true;
        return 0;
    } else if (msg == WM_COMMAND && (LOWORD(wp) == IDC_PERF_UP || LOWORD(wp) == IDC_PERF_DOWN)) {
        int row = ListView_GetNextItem(st->list, -1, LVNI_SELECTED);
        MovePerfRow(st->list, row, row + (LOWORD(wp) == IDC_PERF_UP ? -1 : 1));
        return 0;
    } else if (msg == WM_COMMAND && LOWORD(wp) == IDC_PERF_COLOR) {
        ChoosePerfBackground(hwnd, st);
        return 0;
    } else if (msg == WM_COMMAND && LOWORD(wp) == IDC_PERF_BLACK) {
        SetPerfBackground(st, 0);
        return 0;
    } else if (msg == WM_CTLCOLORSTATIC && GetDlgCtrlID(HWND(lp)) == IDC_PERF_SWATCH) {
        return LRESULT(st->brush);
    } else if (msg == WM_NOTIFY && reinterpret_cast<NMHDR*>(lp)->code == LVN_BEGINDRAG) {
        st->dragged = reinterpret_cast<NMLISTVIEW*>(lp)->iItem;
        SetCapture(hwnd);
        SetCursor(LoadCursorW(nullptr, IDC_SIZENS));
        return 0;
    } else if (msg == WM_MOUSEMOVE && st->dragged >= 0) {
        // The dragged line follows the mouse; above or below the list, it goes to the end.
        POINT p = {short(LOWORD(lp)), short(HIWORD(lp))};
        MapWindowPoints(hwnd, st->list, &p, 1);
        RECT first = {};
        ListView_GetItemRect(st->list, 0, &first, LVIR_BOUNDS);
        int rowH = first.bottom > first.top ? first.bottom - first.top : 1;
        int row = p.y < first.top ? 0 : int((p.y - first.top) / rowH);
        int last = ListView_GetItemCount(st->list) - 1;
        if (row > last) row = last;
        MovePerfRow(st->list, st->dragged, row);
        st->dragged = row;
        return 0;
    } else if (msg == WM_LBUTTONUP && st->dragged >= 0) {
        ReleaseCapture();
        return 0;
    } else if (msg == WM_CAPTURECHANGED && st) {
        st->dragged = -1;
        return 0;
    } else if (msg == WM_CLOSE) {
        st->done = true;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

bool ShowPerfDialog(HWND owner, PerfConfig& config) {
    static bool registered = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = PerfProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"HibouPerf";
        RegisterClassExW(&wc);
        registered = true;
    }
    int dpi = owner ? int(GetDpiForWindow(owner)) : 96;
    auto S = [&](int v) { return MulDiv(v, dpi, 96); };
    NONCLIENTMETRICSW ncm = {sizeof(ncm)};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi);
    HFONT font = CreateFontIndirectW(&ncm.lfMessageFont);

    PerfDialogState st;
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    const int width = S(360), margin = S(16), rowH = S(25), noteH = S(50), bw = S(100), bh = S(28);
    const int listH = PERF_ITEM_COUNT * rowH + S(4);
    const int height = margin + S(22) + listH + S(8) + bh + S(12) + rowH + S(4) + bh + S(12) + noteH + S(8) + bh + margin;
    RECT r = {0, 0, width, height};
    AdjustWindowRectExForDpi(&r, style, FALSE, WS_EX_DLGMODALFRAME, dpi);
    RECT ro;
    if (owner) GetWindowRect(owner, &ro); else SystemParametersInfoW(SPI_GETWORKAREA, 0, &ro, 0);
    int w = r.right - r.left, h = r.bottom - r.top;
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"HibouPerf", L"Widget Performances", style,
                                ro.left + (ro.right - ro.left - w) / 2, ro.top + (ro.bottom - ro.top - h) / 2, w, h,
                                owner, nullptr, inst, &st);
    int y = margin;
    auto make = [&](const wchar_t* cls, const wchar_t* t, DWORD s, int id, int x, int cw, int ch) {
        HWND c = CreateWindowExW(0, cls, t, WS_CHILD | WS_VISIBLE | s, x, y, cw, ch, hwnd, (HMENU)(INT_PTR)id, inst, nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)font, TRUE);
        return c;
    };
    auto check = [&](const wchar_t* t, int id, bool on) {
        HWND c = make(L"BUTTON", t, WS_TABSTOP | BS_AUTOCHECKBOX, id, margin, width - 2 * margin, S(22));
        SendMessageW(c, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
        y += rowH;
        return c;
    };
    make(L"STATIC", L"Informations à afficher (glisser une ligne pour l'ordre) :", 0, 300, margin, width - 2 * margin, S(20));
    y += S(22);
    INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&icc);
    HWND list = make(WC_LISTVIEWW, L"", WS_TABSTOP | WS_BORDER | LVS_REPORT | LVS_NOCOLUMNHEADER | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                     IDC_PERF_LIST, margin, width - 2 * margin, listH);
    st.list = list;
    ListView_SetExtendedListViewStyle(list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    LVCOLUMNW col = {};
    col.mask = LVCF_WIDTH;
    col.cx = width - 2 * margin - S(4);
    ListView_InsertColumn(list, 0, &col);
    for (int row = 0; row < int(config.order.size()); row++) {
        LVITEMW it = {};
        it.iItem = row;
        ListView_InsertItem(list, &it);
        SetPerfRow(list, row, config.order[size_t(row)], (config.items >> config.order[size_t(row)]) & 1);
    }
    ListView_SetItemState(list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    y += listH + S(8);
    make(L"BUTTON", L"▲ Monter", WS_TABSTOP, IDC_PERF_UP, margin, bw, bh);
    make(L"BUTTON", L"▼ Descendre", WS_TABSTOP, IDC_PERF_DOWN, margin + bw + S(8), bw, bh);
    y += bh + S(12);
    HWND bars = check(L"Barres de progression (0 à 100 %)", 450, config.bars);
    y += S(4);
    SetPerfBackground(&st, config.background);
    make(L"BUTTON", L"Couleur du fond…", WS_TABSTOP, IDC_PERF_COLOR, margin, S(130), bh);
    st.swatch = make(L"STATIC", L"", WS_BORDER, IDC_PERF_SWATCH, margin + S(138), S(40), bh);
    make(L"BUTTON", L"Noir", WS_TABSTOP, IDC_PERF_BLACK, margin + S(186), S(70), bh);
    y += bh + S(12);
    make(L"STATIC", L"La température du CPU n'est lisible sous Windows que si HWiNFO (option « Shared Memory Support ») ou Core Temp est ouvert.", 0, 301,
         margin, width - 2 * margin, noteH);
    y += noteH + S(8);
    make(L"BUTTON", L"Enregistrer", WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK, width - margin - 2 * bw - S(8), bw, bh);
    make(L"BUTTON", L"Annuler", WS_TABSTOP, IDCANCEL, width - margin - bw, bw, bh);

    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    SetFocus(list);
    MSG m;
    while (!st.done && GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (m.message == WM_KEYDOWN && m.wParam == VK_ESCAPE) { st.done = true; continue; }
        if (!IsDialogMessageW(hwnd, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    if (st.ok) {
        config.items = 0;
        config.order.clear();
        for (int row = 0; row < ListView_GetItemCount(list); row++) {
            int i = PerfRowItem(list, row);
            config.order.push_back(i);
            if (ListView_GetCheckState(list, row)) config.items |= 1u << i;
        }
        config.bars = SendMessageW(bars, BM_GETCHECK, 0, 0) == BST_CHECKED;
        config.background = st.background;
    }
    if (owner) EnableWindow(owner, TRUE);
    DestroyWindow(hwnd);
    DeleteObject(st.brush);
    DeleteObject(font);
    if (owner) SetForegroundWindow(owner);
    return st.ok;
}

// ---------------------------------------------------------------- IP camera

namespace {

enum { ID_IP_KIND = 507, ID_IP_REMOVE = 508 };

struct IpCamDialogState {
    bool done = false;
    IpCamAnswer answer = IpCamAnswer::Cancel;
    HWND host = nullptr;
    std::function<void()> onKind;
};

const wchar_t* IpCamNote(IpCamKind kind) {
    switch (kind) {
    case IpCamKind::Tapo: return L"Tape le compte créé dans la caméra elle-même, pas celui de TP-Link.";
    case IpCamKind::XiongMai: return L"Le mot de passe est celui de la caméra elle-même, pas forcément celui du compte de l'application du fabricant.";
    default: return L"Le chemin RTSP est donné par le fabricant. Par exemple : /live/ch0";
    }
}

LRESULT CALLBACK IpCamProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<IpCamDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
    } else if (msg == WM_COMMAND && LOWORD(wp) == IDOK) {
        if (Text(st->host).find_first_not_of(L" \t") == std::wstring::npos) {
            MessageBoxW(hwnd, L"Il manque l'adresse de la caméra. Par exemple : 192.168.1.50", L"Caméra IP", MB_ICONWARNING);
            SetFocus(st->host);
            return 0;
        }
        st->answer = IpCamAnswer::Save;
        st->done = true;
        return 0;
    } else if (msg == WM_COMMAND && (LOWORD(wp) == IDCANCEL || LOWORD(wp) == ID_IP_REMOVE)) {
        st->answer = LOWORD(wp) == IDCANCEL ? IpCamAnswer::Cancel : IpCamAnswer::Remove;
        st->done = true;
        return 0;
    } else if (msg == WM_COMMAND && LOWORD(wp) == ID_IP_KIND && HIWORD(wp) == CBN_SELCHANGE) {
        st->onKind();
        return 0;
    } else if (msg == WM_CLOSE) {
        st->done = true;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

std::string Trimmed(std::wstring s) {
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    while (!s.empty() && iswspace(s.front())) s.erase(0, 1);
    return ToUtf8(s);
}

}  // namespace

IpCamAnswer ShowIpCamDialog(HWND owner, IpCamConfig& config, bool isNew) {
    static bool registered = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = IpCamProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"HibouIpCam";
        RegisterClassExW(&wc);
        registered = true;
    }
    int dpi = owner ? int(GetDpiForWindow(owner)) : 96;
    auto S = [&](int v) { return MulDiv(v, dpi, 96); };
    NONCLIENTMETRICSW ncm = {sizeof(ncm)};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi);
    HFONT font = CreateFontIndirectW(&ncm.lfMessageFont);

    IpCamDialogState st;
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    const int width = S(380), margin = S(16), rowH = S(26), fieldH = S(50), noteH = S(50), bw = S(100), bh = S(28);
    const int height = margin + 6 * fieldH + 2 * rowH + S(6) + noteH + S(8) + bh + margin;
    RECT r = {0, 0, width, height};
    AdjustWindowRectExForDpi(&r, style, FALSE, WS_EX_DLGMODALFRAME, dpi);
    RECT ro;
    if (owner) GetWindowRect(owner, &ro); else SystemParametersInfoW(SPI_GETWORKAREA, 0, &ro, 0);
    int w = r.right - r.left, h = r.bottom - r.top;
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"HibouIpCam", isNew ? L"Ajouter une caméra IP" : L"Caméra IP", style,
                                ro.left + (ro.right - ro.left - w) / 2, ro.top + (ro.bottom - ro.top - h) / 2, w, h,
                                owner, nullptr, inst, &st);
    int y = margin;
    auto make = [&](const wchar_t* cls, const wchar_t* t, DWORD s, int id, int x, int cw, int ch, DWORD ex = 0) {
        HWND c = CreateWindowExW(ex, cls, t, WS_CHILD | WS_VISIBLE | s, x, y, cw, ch, hwnd, (HMENU)(INT_PTR)id, inst, nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)font, TRUE);
        return c;
    };
    auto check = [&](const wchar_t* t, int id, bool on) {
        HWND c = make(L"BUTTON", t, WS_TABSTOP | BS_AUTOCHECKBOX, id, margin, width - 2 * margin, S(22));
        SendMessageW(c, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
        y += rowH;
        return c;
    };
    auto field = [&](const wchar_t* t, int id, const std::wstring& v, DWORD s) {
        make(L"STATIC", t, 0, id + 50, margin, width - 2 * margin, S(18));
        y += S(18);
        HWND c = make(L"EDIT", v.c_str(), WS_TABSTOP | ES_AUTOHSCROLL | s, id, margin, width - 2 * margin, S(24), WS_EX_CLIENTEDGE);
        y += fieldH - S(18);
        return c;
    };
    HWND name = field(L"Nom", 509, FromUtf8(config.name), 0);
    SendMessageW(name, EM_SETCUEBANNER, TRUE, (LPARAM)L"Par exemple : Salon");
    SendMessageW(name, EM_SETLIMITTEXT, 40, 0);
    make(L"STATIC", L"Marque", 0, 557, margin, width - 2 * margin, S(18));
    y += S(18);
    HWND kind = make(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, ID_IP_KIND, margin, width - 2 * margin, S(120));
    for (const wchar_t* k : {L"Tapo (TP-Link)", L"iCSee, XMEye", L"Autre marque"}) SendMessageW(kind, CB_ADDSTRING, 0, (LPARAM)k);
    SendMessageW(kind, CB_SETCURSEL, WPARAM(config.Kind()), 0);
    y += fieldH - S(18);
    // The address and the port on the same line.
    const int portW = S(70), hostW = width - 2 * margin - portW - S(8);
    make(L"STATIC", L"Adresse IP ou nom", 0, 551, margin, hostW, S(18));
    make(L"STATIC", L"Port", 0, 552, margin + hostW + S(8), portW, S(18));
    y += S(18);
    HWND host = make(L"EDIT", FromUtf8(config.host).c_str(), WS_TABSTOP | ES_AUTOHSCROLL, 501, margin, hostW, S(24), WS_EX_CLIENTEDGE);
    HWND port = make(L"EDIT", std::to_wstring(config.port).c_str(), WS_TABSTOP | ES_AUTOHSCROLL | ES_NUMBER, 502, margin + hostW + S(8), portW, S(24), WS_EX_CLIENTEDGE);
    y += fieldH - S(18);
    HWND user = field(L"Identifiant", 503, FromUtf8(config.user), 0);
    HWND pass = field(L"Mot de passe", 504, FromUtf8(config.password), ES_PASSWORD);
    HWND path = field(L"Chemin RTSP (autre marque)", 505, config.Kind() == IpCamKind::Other ? FromUtf8(config.path) : L"", 0);
    HWND low = check(L"Image réduite (moins de travail pour l'ordinateur)", 506, config.lowRes);
    HWND enabled = check(L"Afficher cette caméra", 500, config.enabled);
    y += S(6);
    HWND note = make(L"STATIC", L"", 0, 560, margin, width - 2 * margin, noteH);
    y += noteH + S(8);
    make(L"BUTTON", L"Enregistrer", WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK, width - margin - 2 * bw - S(8), bw, bh);
    make(L"BUTTON", L"Annuler", WS_TABSTOP, IDCANCEL, width - margin - bw, bw, bh);
    if (!isNew) make(L"BUTTON", L"Retirer…", WS_TABSTOP, ID_IP_REMOVE, margin, bw, bh);
    auto chosen = [&] { return IpCamKind(SendMessageW(kind, CB_GETCURSEL, 0, 0)); };
    st.host = host;
    st.onKind = [&] {
        const IpCamKind k = chosen();
        EnableWindow(path, k == IpCamKind::Other);
        SetWindowTextW(note, IpCamNote(k));
        // The account every iCSee camera comes with.
        if (k == IpCamKind::XiongMai && Text(user).empty()) SetWindowTextW(user, L"admin");
        else if (k == IpCamKind::Tapo && Text(user) == L"admin") SetWindowTextW(user, L"");
    };
    st.onKind();

    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    SetFocus(isNew ? name : host);
    MSG m;
    while (!st.done && GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (m.message == WM_KEYDOWN && m.wParam == VK_ESCAPE) { st.done = true; continue; }
        if (!IsDialogMessageW(hwnd, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    if (st.answer == IpCamAnswer::Save) {
        config.name = Trimmed(Text(name));
        config.host = Trimmed(Text(host));
        config.enabled = SendMessageW(enabled, BM_GETCHECK, 0, 0) == BST_CHECKED;
        int n = _wtoi(Text(port).c_str());
        config.port = n > 0 && n < 65536 ? n : 554;
        config.user = Trimmed(Text(user));
        config.password = ToUtf8(Text(pass));
        config.path = chosen() == IpCamKind::Tapo ? IpCamConfig::kTapoPath : chosen() == IpCamKind::XiongMai ? "" : Trimmed(Text(path));
        if (chosen() == IpCamKind::Other && config.path.empty()) config.path = "/";
        config.lowRes = SendMessageW(low, BM_GETCHECK, 0, 0) == BST_CHECKED;
    }
    if (owner) EnableWindow(owner, TRUE);
    DestroyWindow(hwnd);
    DeleteObject(font);
    if (owner) SetForegroundWindow(owner);
    return st.answer;
}

// ---------------------------------------------------------------- the user's own DVR

namespace {

struct RelayDialogState {
    bool done = false, save = false;
    HWND enabled = nullptr, host = nullptr;
};

LRESULT CALLBACK RelayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<RelayDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
    } else if (msg == WM_COMMAND && LOWORD(wp) == IDOK) {
        if (SendMessageW(st->enabled, BM_GETCHECK, 0, 0) == BST_CHECKED && Trimmed(Text(st->host)).empty()) {
            MessageBoxW(hwnd, L"Il manque l'adresse de ton DVR. Par exemple : 192.168.1.60", L"Mon DVR", MB_ICONWARNING);
            SetFocus(st->host);
            return 0;
        }
        st->save = st->done = true;
        return 0;
    } else if ((msg == WM_COMMAND && LOWORD(wp) == IDCANCEL) || msg == WM_CLOSE) {
        st->done = true;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

bool ShowRelayDialog(HWND owner, RelayConfig& config) {
    static bool registered = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = RelayProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"HibouRelay";
        RegisterClassExW(&wc);
        registered = true;
    }
    int dpi = owner ? int(GetDpiForWindow(owner)) : 96;
    auto S = [&](int v) { return MulDiv(v, dpi, 96); };
    NONCLIENTMETRICSW ncm = {sizeof(ncm)};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi);
    HFONT font = CreateFontIndirectW(&ncm.lfMessageFont);

    RelayDialogState st;
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    const int width = S(380), margin = S(16), rowH = S(30), fieldH = S(50), noteH = S(68), bw = S(100), bh = S(28);
    const int height = margin + rowH + 3 * fieldH + S(6) + noteH + S(8) + bh + margin;
    RECT r = {0, 0, width, height};
    AdjustWindowRectExForDpi(&r, style, FALSE, WS_EX_DLGMODALFRAME, dpi);
    RECT ro;
    if (owner) GetWindowRect(owner, &ro); else SystemParametersInfoW(SPI_GETWORKAREA, 0, &ro, 0);
    int w = r.right - r.left, h = r.bottom - r.top;
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"HibouRelay", L"Mon DVR", style,
                                ro.left + (ro.right - ro.left - w) / 2, ro.top + (ro.bottom - ro.top - h) / 2, w, h,
                                owner, nullptr, inst, &st);
    int y = margin;
    auto make = [&](const wchar_t* cls, const wchar_t* t, DWORD s, int id, int x, int cw, int ch, DWORD ex = 0) {
        HWND c = CreateWindowExW(ex, cls, t, WS_CHILD | WS_VISIBLE | s, x, y, cw, ch, hwnd, (HMENU)(INT_PTR)id, inst, nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)font, TRUE);
        return c;
    };
    st.enabled = make(L"BUTTON", L"Passer par mon DVR pour les caméras IP", WS_TABSTOP | BS_AUTOCHECKBOX, 600, margin, width - 2 * margin, S(22));
    SendMessageW(st.enabled, BM_SETCHECK, config.enabled || config.host.empty() ? BST_CHECKED : BST_UNCHECKED, 0);
    y += rowH;
    const int portW = S(70), hostW = width - 2 * margin - portW - S(8);
    make(L"STATIC", L"Adresse du DVR", 0, 651, margin, hostW, S(18));
    make(L"STATIC", L"Port", 0, 652, margin + hostW + S(8), portW, S(18));
    y += S(18);
    st.host = make(L"EDIT", FromUtf8(config.host).c_str(), WS_TABSTOP | ES_AUTOHSCROLL, 601, margin, hostW, S(24), WS_EX_CLIENTEDGE);
    HWND port = make(L"EDIT", std::to_wstring(config.port).c_str(), WS_TABSTOP | ES_AUTOHSCROLL | ES_NUMBER, 602, margin + hostW + S(8), portW, S(24), WS_EX_CLIENTEDGE);
    y += fieldH - S(18);
    auto field = [&](const wchar_t* t, int id, const std::string& v, DWORD s) {
        make(L"STATIC", t, 0, id + 50, margin, width - 2 * margin, S(18));
        y += S(18);
        HWND c = make(L"EDIT", FromUtf8(v).c_str(), WS_TABSTOP | ES_AUTOHSCROLL | s, id, margin, width - 2 * margin, S(24), WS_EX_CLIENTEDGE);
        y += fieldH - S(18);
        return c;
    };
    HWND user = field(L"Identifiant du DVR", 603, config.user, 0);
    HWND pass = field(L"Mot de passe du DVR", 604, config.password, ES_PASSWORD);
    y += S(6);
    make(L"STATIC", L"L'identifiant et le mot de passe choisis sur le DVR, pas ceux d'une caméra. Si le DVR ne répond pas, "
                    L"l'application va directement aux caméras, puis revient au DVR dès qu'il répond.", 0, 660, margin, width - 2 * margin, noteH);
    y += noteH + S(8);
    make(L"BUTTON", L"Enregistrer", WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK, width - margin - 2 * bw - S(8), bw, bh);
    make(L"BUTTON", L"Annuler", WS_TABSTOP, IDCANCEL, width - margin - bw, bw, bh);

    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    SetFocus(st.host);
    MSG m;
    while (!st.done && GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (m.message == WM_KEYDOWN && m.wParam == VK_ESCAPE) { st.done = true; continue; }
        if (!IsDialogMessageW(hwnd, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    if (st.save) {
        config.enabled = SendMessageW(st.enabled, BM_GETCHECK, 0, 0) == BST_CHECKED;
        config.host = Trimmed(Text(st.host));
        const int n = _wtoi(Text(port).c_str());
        config.port = n > 0 && n < 65536 ? n : 8554;
        config.user = Trimmed(Text(user));
        config.password = ToUtf8(Text(pass));
    }
    if (owner) EnableWindow(owner, TRUE);
    DestroyWindow(hwnd);
    DeleteObject(font);
    if (owner) SetForegroundWindow(owner);
    return st.save;
}

// ---------------------------------------------------------------- one-line text prompt

namespace {

struct PromptState {
    HWND hwnd = nullptr, edit = nullptr;
    bool done = false, ok = false;
    std::wstring text;
};

LRESULT CALLBACK PromptProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<PromptState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_NCCREATE:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        break;
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK) {
            st->text = Text(st->edit);
            while (!st->text.empty() && iswspace(st->text.back())) st->text.pop_back();
            while (!st->text.empty() && iswspace(st->text.front())) st->text.erase(0, 1);
            st->ok = !st->text.empty();
            st->done = true;
            return 0;
        }
        if (LOWORD(wp) == IDCANCEL) { st->done = true; return 0; }
        break;
    case WM_CLOSE:
        st->done = true;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

bool PromptText(HWND owner, const wchar_t* title, const wchar_t* label, std::wstring& text) {
    static bool registered = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = PromptProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"HibouPrompt";
        RegisterClassExW(&wc);
        registered = true;
    }
    int dpi = owner ? int(GetDpiForWindow(owner)) : 96;
    auto S = [&](int v) { return MulDiv(v, dpi, 96); };
    NONCLIENTMETRICSW ncm = {sizeof(ncm)};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi);
    HFONT font = CreateFontIndirectW(&ncm.lfMessageFont);

    PromptState st;
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    const int width = S(360), margin = S(16), bw = S(100), bh = S(28);
    const int height = margin + S(20) + S(26) + S(16) + bh + margin;
    RECT r = {0, 0, width, height};
    AdjustWindowRectExForDpi(&r, style, FALSE, WS_EX_DLGMODALFRAME, dpi);
    st.hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"HibouPrompt", title, style, 0, 0, r.right - r.left,
                              r.bottom - r.top, owner, nullptr, inst, &st);
    auto make = [&](const wchar_t* cls, const wchar_t* t, DWORD s, int id, int x, int y, int w, int h, DWORD ex = 0) {
        HWND c = CreateWindowExW(ex, cls, t, WS_CHILD | WS_VISIBLE | s, x, y, w, h, st.hwnd, (HMENU)(INT_PTR)id, inst, nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)font, TRUE);
        return c;
    };
    int y = margin;
    make(L"STATIC", label, 0, 300, margin, y, width - 2 * margin, S(20));
    y += S(20);
    st.edit = make(L"EDIT", text.c_str(), WS_TABSTOP | ES_AUTOHSCROLL, 301, margin, y, width - 2 * margin, S(26), WS_EX_CLIENTEDGE);
    y += S(26) + S(16);
    make(L"BUTTON", L"OK", WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK, width - margin - 2 * bw - S(8), y, bw, bh);
    make(L"BUTTON", L"Annuler", WS_TABSTOP, IDCANCEL, width - margin - bw, y, bw, bh);

    RECT ro, rd;
    if (owner) GetWindowRect(owner, &ro); else SystemParametersInfoW(SPI_GETWORKAREA, 0, &ro, 0);
    GetWindowRect(st.hwnd, &rd);
    SetWindowPos(st.hwnd, nullptr, ro.left + (ro.right - ro.left - (rd.right - rd.left)) / 2,
                 ro.top + (ro.bottom - ro.top - (rd.bottom - rd.top)) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(st.hwnd, SW_SHOW);
    SetForegroundWindow(st.hwnd);
    SetFocus(st.edit);
    SendMessageW(st.edit, EM_SETSEL, 0, -1);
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
    DeleteObject(font);
    if (owner) SetForegroundWindow(owner);
    if (st.ok) text = st.text;
    return st.ok;
}

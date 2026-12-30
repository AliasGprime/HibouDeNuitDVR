#include "stream_view.h"
#include "streams.h"
#include "util.h"

#include <dcomp.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl.h>
#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>
#include <algorithm>
#include <map>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;

namespace {

// Address of our pages (player/*.html, see there). Never looked up: the page is given for it.
#define PAGE_ORIGIN L"https://net.dvrlive"

// The pages are resources of the program.
std::string PageFor(const std::wstring& video) {
    HRSRC res = FindResourceW(nullptr, IsAngelcam(video) ? L"ANGELCAM_PAGE" : L"YOUTUBE_PAGE", RT_RCDATA);
    HGLOBAL data = res ? LoadResource(nullptr, res) : nullptr;
    if (!data) return "";
    std::string page(static_cast<const char*>(LockResource(data)), SizeofResource(nullptr, res));
    if (const size_t at = page.rfind("'%VIDEO%'"); at != std::string::npos) page.replace(at + 1, 7, ToUtf8(video));
    return page;
}

std::wstring ErrorText(int code) {
    switch (code) {
    case 0: return L"Le site du stream est injoignable — nouvelle tentative…";
    case 2: return L"Lien YouTube invalide";
    case 100: return L"Vidéo introuvable ou privée";
    case 101: case 150: return L"Vidéo introuvable, ou que son propriétaire ne permet pas de lire hors de YouTube";
    default: return L"Erreur YouTube " + std::to_wstring(code) + L" — nouvelle tentative…";
    }
}

}  // namespace

struct StreamViews::Impl : std::enable_shared_from_this<StreamViews::Impl> {
    struct View {
        Place place = {};
        int serial = 0;           // tells the callbacks of a closed view from those of its successor
        bool creating = false, ready = false;
        std::wstring status = L"Chargement…", title;
        std::wstring sent;        // zoom last given to the page
        ComPtr<ICoreWebView2CompositionController> composition;
        ComPtr<ICoreWebView2Controller> controller;
        ComPtr<ICoreWebView2> web;
        ComPtr<IDCompositionVisual> visual;
    };

    HWND hwnd = nullptr;
    std::function<void()> changed;
    bool closed = false;
    int serials = 0;
    ComPtr<IDCompositionDevice> device;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> root;
    ComPtr<ICoreWebView2Environment> env;
    bool envAsked = false;
    ULONGLONG retryAt = 0;
    std::wstring envError;
    std::map<int, View> views;

    View* Find(int channel, int serial) {
        auto it = views.find(channel);
        return !closed && it != views.end() && it->second.serial == serial ? &it->second : nullptr;
    }

    bool Compose() {
        if (root) return true;
        // Not "topmost": child windows (the gear button) stay above the pictures.
        return SUCCEEDED(DCompositionCreateDevice(nullptr, IID_PPV_ARGS(&device))) &&
               SUCCEEDED(device->CreateTargetForHwnd(hwnd, FALSE, &target)) &&
               SUCCEEDED(device->CreateVisual(&root)) && SUCCEEDED(target->SetRoot(root.Get()));
    }

    void AskEnvironment() {
        if (env || envAsked) return;
        envAsked = true;
        std::wstring folder;
        PWSTR local = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) folder = std::wstring(local) + L"\\" APP_NAME L"\\WebView2";
        CoTaskMemFree(local);
        auto options = Make<CoreWebView2EnvironmentOptions>();
        options->put_AdditionalBrowserArguments(L"--autoplay-policy=no-user-gesture-required");
        auto self = shared_from_this();
        HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, folder.c_str(), options.Get(),
            Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([self](HRESULT result, ICoreWebView2Environment* e) -> HRESULT {
                if (self->closed) return S_OK;
                if (FAILED(result) || !e) { self->EnvironmentFailed(result); return S_OK; }
                self->env = e;
                self->envError.clear();
                self->CreateMissing();
                return S_OK;
            }).Get());
        if (FAILED(hr)) EnvironmentFailed(hr);
    }

    void EnvironmentFailed(HRESULT hr) {
        DebugLog("WebView2 environment failed 0x%08lx", hr);
        envError = hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)
                       ? L"Il manque « Microsoft Edge WebView2 Runtime » sur ce PC (gratuit, sur le site de Microsoft)"
                       : L"Impossible de démarrer le lecteur vidéo (WebView2)";
        changed();
    }

    void CreateMissing() {
        if (!env) return;
        ComPtr<ICoreWebView2Environment3> env3;
        if (FAILED(env.As(&env3)) || !Compose()) { EnvironmentFailed(E_NOINTERFACE); return; }
        auto self = shared_from_this();
        std::vector<int> wanted;
        for (auto& v : views) if (!v.second.creating && !v.second.controller) wanted.push_back(v.first);
        for (int channel : wanted) {
            View* v = views.count(channel) ? &views[channel] : nullptr;
            if (!v) continue;
            v->creating = true;
            const int serial = v->serial;
            env3->CreateCoreWebView2CompositionController(hwnd,
                Callback<ICoreWebView2CreateCoreWebView2CompositionControllerCompletedHandler>(
                    [self, channel, serial](HRESULT hr, ICoreWebView2CompositionController* c) -> HRESULT {
                        View* v = self->Find(channel, serial);
                        if (FAILED(hr) || !c) {
                            DebugLog("WebView2 controller failed 0x%08lx", hr);
                            if (v) { v->status = L"Impossible de démarrer le lecteur vidéo (WebView2)"; self->changed(); }
                            return S_OK;
                        }
                        if (v) self->Created(channel, serial, c);
                        else {
                            ComPtr<ICoreWebView2Controller> late;
                            if (SUCCEEDED(c->QueryInterface(IID_PPV_ARGS(&late)))) late->Close();   // closed meanwhile
                        }
                        return S_OK;
                    }).Get());
        }
    }

    void Created(int channel, int serial, ICoreWebView2CompositionController* c) {
        View& v = *Find(channel, serial);
        v.composition = c;
        v.composition.As(&v.controller);
        v.controller->get_CoreWebView2(&v.web);
        device->CreateVisual(&v.visual);
        root->AddVisual(v.visual.Get(), FALSE, nullptr);
        v.composition->put_RootVisualTarget(v.visual.Get());
        ComPtr<ICoreWebView2Controller2> c2;
        if (SUCCEEDED(v.controller.As(&c2))) c2->put_DefaultBackgroundColor({255, 0, 0, 0});
        ComPtr<ICoreWebView2_8> w8;
        if (SUCCEEDED(v.web.As(&w8))) w8->put_IsMuted(TRUE);
        ComPtr<ICoreWebView2Settings> s;
        if (SUCCEEDED(v.web->get_Settings(&s))) {
            s->put_AreDefaultContextMenusEnabled(FALSE);
            s->put_AreDevToolsEnabled(FALSE);
            s->put_AreHostObjectsAllowed(FALSE);
            s->put_AreDefaultScriptDialogsEnabled(FALSE);
            s->put_IsStatusBarEnabled(FALSE);
            s->put_IsZoomControlEnabled(FALSE);
        }
        auto self = shared_from_this();
        EventRegistrationToken token;
        // Our page, given without any network access.
        v.web->AddWebResourceRequestedFilter(PAGE_ORIGIN L"/*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
        v.web->add_WebResourceRequested(Callback<ICoreWebView2WebResourceRequestedEventHandler>(
            [self, page = PageFor(v.place.video)](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                if (self->closed || !self->env) return S_OK;
                ComPtr<IStream> body;
                body.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(page.data()), UINT(page.size())));
                ComPtr<ICoreWebView2WebResourceResponse> response;
                if (SUCCEEDED(self->env->CreateWebResourceResponse(body.Get(), 200, L"OK", L"Content-Type: text/html; charset=utf-8", &response)))
                    args->put_Response(response.Get());
                return S_OK;
            }).Get(), &token);
        // Nothing else is opened: no other page, window or permission.
        v.web->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                LPWSTR uri = nullptr;
                if (SUCCEEDED(args->get_Uri(&uri)) && uri && wcsncmp(uri, PAGE_ORIGIN L"/", wcslen(PAGE_ORIGIN) + 1) != 0) args->put_Cancel(TRUE);
                CoTaskMemFree(uri);
                return S_OK;
            }).Get(), &token);
        v.web->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT { return args->put_Handled(TRUE); }).Get(), &token);
        v.web->add_PermissionRequested(Callback<ICoreWebView2PermissionRequestedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args) -> HRESULT {
                return args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
            }).Get(), &token);
        v.web->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [self, channel, serial](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                LPWSTR text = nullptr;
                if (SUCCEEDED(args->TryGetWebMessageAsString(&text)) && text) self->Message(channel, serial, text);
                CoTaskMemFree(text);
                return S_OK;
            }).Get(), &token);
        v.web->add_ProcessFailed(Callback<ICoreWebView2ProcessFailedEventHandler>(
            [self, channel, serial](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                COREWEBVIEW2_PROCESS_FAILED_KIND kind;
                args->get_ProcessFailedKind(&kind);
                DebugLog("WebView2 process failed, kind %d", int(kind));
                if (kind != COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED && kind != COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED &&
                    kind != COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE) return S_OK;   // repaired by WebView2 itself
                if (View* v = self->Find(channel, serial)) {
                    // Made again a little later by Show(): not from inside this event, nor in a tight loop.
                    v->status = L"Le lecteur vidéo s'est arrêté — nouvelle tentative…";
                    v->ready = false;
                    self->retryAt = GetTickCount64() + 3000;
                    if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) { self->env.Reset(); self->envAsked = false; }
                    self->changed();
                }
                return S_OK;
            }).Get(), &token);
        Apply(v);
        // The page is opened once the script is in place.
        v.web->AddScriptToExecuteOnDocumentCreated(L"" STREAM_FRAME_SCRIPT, Callback<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler>(
            [self, channel, serial](HRESULT, LPCWSTR) -> HRESULT {
                View* v = self->Find(channel, serial);
                if (v && v->web) v->web->Navigate(PAGE_ORIGIN L"/player");
                return S_OK;
            }).Get());
    }

    void Message(int channel, int serial, const std::wstring& m) {
        View* v = Find(channel, serial);
        if (!v || !v->controller) return;
        if (m == L"ready") {
            v->ready = true;
            v->sent = L"";
            v->status.clear();
        } else if (m.rfind(L"title:", 0) == 0) {
            std::wstring t = m.substr(6, 200);
            // The settings file cannot hold emoji.
            t.erase(std::remove_if(t.begin(), t.end(), [](wchar_t c) { return c < L' ' || (c >= 0xD800 && c < 0xE000) || c == 0xFE0F; }), t.end());
            t.erase(0, std::min(t.size(), t.find_first_not_of(L' ')));
            if (t == v->title) return;
            v->title = t;
        } else if (m.rfind(L"error:", 0) == 0) {
            v->ready = false;
            v->status = ErrorText(_wtoi(m.c_str() + 6));
        } else if (m == L"reload") {
            v->web->Reload();
            return;
        }
        Apply(*v);
        changed();
    }

    void Apply(View& v) {
        if (!v.controller) return;
        const RECT& r = v.place.rect;
        const LONG w = std::max(LONG(1), r.right - r.left), h = std::max(LONG(1), r.bottom - r.top);
        v.controller->put_Bounds({0, 0, w, h});
        const bool shown = v.place.active && !v.place.covered && v.ready;
        v.visual->SetOffsetX(shown ? float(r.left) : -100000.f);
        v.visual->SetOffsetY(float(r.top));
        v.controller->put_IsVisible(v.place.active);
        wchar_t zoom[96];
        swprintf_s(zoom, L"view(%.4f, %.5f, %.5f)", v.place.scale, v.place.x, v.place.y);
        if (v.ready && v.sent != zoom) {
            v.sent = zoom;
            v.web->ExecuteScript(zoom, nullptr);
        }
        device->Commit();
    }

    void CloseView(View& v) {
        if (v.visual && root) root->RemoveVisual(v.visual.Get());
        if (v.controller) v.controller->Close();
        v = {};
    }
};

StreamViews::StreamViews(HWND hwnd, std::function<void()> changed) : impl_(std::make_shared<Impl>()) {
    impl_->hwnd = hwnd;
    impl_->changed = std::move(changed);
}

StreamViews::~StreamViews() {
    impl_->closed = true;
    for (auto& v : impl_->views) impl_->CloseView(v.second);
    impl_->views.clear();
    if (impl_->device) impl_->device->Commit();
    impl_->env.Reset();
}

void StreamViews::Show(const std::vector<Place>& places) {
    Impl& m = *impl_;
    const bool retry = m.retryAt && GetTickCount64() >= m.retryAt;
    if (retry) m.retryAt = 0;
    for (auto it = m.views.begin(); it != m.views.end();) {
        auto p = std::find_if(places.begin(), places.end(), [&](const Place& q) { return q.channel == it->first && q.video == it->second.place.video; });
        if (p != places.end() && !(retry && it->second.controller && !it->second.ready)) { ++it; continue; }
        m.CloseView(it->second);
        it = m.views.erase(it);
    }
    for (const Place& p : places) {
        auto [it, added] = m.views.try_emplace(p.channel);
        if (added) it->second.serial = ++m.serials;
        else if (it->second.place == p) continue;
        it->second.place = p;
        m.Apply(it->second);
    }
    if (m.device) m.device->Commit();
    if (places.empty()) return;
    if (!m.retryAt) m.AskEnvironment();
    if (!m.retryAt) m.CreateMissing();
}

void StreamViews::Refresh(int channel) {
    Impl& m = *impl_;
    if (!m.envError.empty()) { m.envError.clear(); m.env.Reset(); m.envAsked = false; }   // WebView2 did not start: tried again
    auto it = m.views.find(channel);
    if (it == m.views.end()) return;
    m.CloseView(it->second);
    m.views.erase(it);
}

std::wstring StreamViews::Status(int channel) const {
    if (!impl_->envError.empty()) return impl_->envError;
    auto it = impl_->views.find(channel);
    return it == impl_->views.end() ? L"" : it->second.status;
}

std::wstring StreamViews::Title(int channel) const {
    auto it = impl_->views.find(channel);
    return it == impl_->views.end() ? L"" : it->second.title;
}

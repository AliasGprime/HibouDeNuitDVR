#include "tapo_client.h"

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;

// TP-Link documents none of this. Names and values were read on a C110 (firmware 1.2.7); a value is taken as accepted
// only when the camera gives it back. Left out on purpose: the exposure (exp_type "manual" leaves the picture dark, also
// back in "auto", until the camera starts again) and H.265 (its RTSP server then answers 406), and what it
// keeps without doing anything or refuses: brightness (made by the app instead), hue, highlights, backlight.
const std::vector<TapoSetting>& TapoSettings() {
    using S = TapoSetting;
    static const std::vector<TapoChoice> yesNo = {{"off", "Non"}, {"on", "Oui"}};
    static const std::vector<S> all = {
        {"Image envoyée", "Images par seconde", "frame_rate", S::Main, S::Buttons, {}, nullptr},
        {"Image envoyée", "Débit", "bitrate", S::Main, S::Buttons, {}, nullptr},
        {"Image envoyée", "Taille", "resolution", S::Main, S::Buttons, {}, nullptr},
        {"Image envoyée", "Type de débit", "bitrate_type", S::Main, S::Buttons, {{"vbr", "Variable"}, {"cbr", "Constant"}}, nullptr},
        {"Image envoyée", "Qualité", "quality", S::Main, S::Buttons, {{"1", "Basse"}, {"3", "Moyenne"}, {"5", "Haute"}}, nullptr},
        {"Image envoyée", "Débit intelligent", "smart_codec", S::Main, S::Buttons, yesNo, nullptr},

        {"Image", "Luminosité", kTapoLight, S::App, S::Slider, {}, "50"},
        {"Image", "Contraste", "contrast", S::Common, S::Slider, {}, "50"},
        {"Image", "Netteté", "sharpness", S::Common, S::Slider, {}, "50"},
        {"Image", "Couleur", "saturation", S::Common, S::Slider, {}, "50"},

        {"Lumière difficile", "Plage WDR", "wide_dynamic", S::Common, S::Buttons, yesNo, "off"},
        {"Lumière difficile", "Force du WDR", "wd_gain", S::Common, S::Slider, {}, "50"},
        {"Lumière difficile", "Enlever la brume", "dehaze", S::Common, S::Buttons, yesNo, "off"},

        {"Balance des blancs", "Balance", "wb_type", S::Common, S::Buttons, {{"auto", "Auto"}, {"manual", "Manuelle"}}, "auto"},
        {"Balance des blancs", "Rouge", "wb_R_gain", S::Common, S::Slider, {}, "50"},
        {"Balance des blancs", "Vert", "wb_G_gain", S::Common, S::Slider, {}, "50"},
        {"Balance des blancs", "Bleu", "wb_B_gain", S::Common, S::Slider, {}, "50"},

        {"Caméra", "Jour ou nuit", "inf_type", S::Common, S::Buttons, {{"auto", "Auto"}, {"off", "Jour"}, {"on", "Nuit"}}, nullptr},
        {"Caméra", "Fixée à l'envers", "flip_type", S::Switch, S::Buttons, {{"off", "Non"}, {"center", "Oui"}}, nullptr},
    };
    return all;
}

namespace {

using Fields = std::map<std::string, std::string>;

struct Wrong : std::runtime_error { using std::runtime_error::runtime_error; };   // password: never tried again
struct Expired : std::runtime_error { using std::runtime_error::runtime_error; };

std::string Hex(const std::string& s) {
    std::string out;
    for (unsigned char c : s) { out += "0123456789ABCDEF"[c >> 4]; out += "0123456789ABCDEF"[c & 15]; }
    return out;
}
std::string Sha(const std::string& s) { return Hex(tapo_sys::Sha256(s)); }

const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
std::string ToB64(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i += 3) {
        const size_t left = s.size() - i;
        const unsigned v = unsigned((unsigned char)s[i]) << 16 | (left > 1 ? unsigned((unsigned char)s[i + 1]) << 8 : 0) | (left > 2 ? (unsigned char)s[i + 2] : 0);
        out += kB64[v >> 18]; out += kB64[v >> 12 & 63];
        out += left > 1 ? kB64[v >> 6 & 63] : '='; out += left > 2 ? kB64[v & 63] : '=';
    }
    return out;
}
std::string FromB64(const std::string& s) {
    std::string out;
    unsigned v = 0;
    int bits = 0;
    const std::string table = kB64;
    for (char c : s) {
        const size_t i = table.find(c);
        if (i == std::string::npos) continue;
        v = v << 6 | unsigned(i);
        if ((bits += 6) >= 8) out += char(v >> (bits -= 8) & 255);
    }
    return out;
}

std::string Quote(const std::string& s) {
    std::string out = "\"";
    for (char c : s) { if (c == '"' || c == '\\') out += '\\'; out += c; }
    return out + '"';
}

size_t Blank(const std::string& t, size_t i) { while (i < t.size() && (t[i] == ' ' || t[i] == '\n' || t[i] == '\r' || t[i] == '\t')) i++; return i; }
// The string that starts at the quote t[i]; i ends after it.
std::string ReadString(const std::string& t, size_t& i) {
    std::string out;
    for (i++; i < t.size() && t[i] != '"'; i++) {
        if (t[i] == '\\' && i + 1 < t.size()) { i++; out += t[i] == 'n' ? '\n' : t[i]; }
        else out += t[i];
    }
    i++;
    return out;
}
// Position of the value of the first "name": that starts with this character (0 = any).
size_t Find(const std::string& t, const std::string& name, char start) {
    const std::string q = '"' + name + '"';
    for (size_t at = t.find(q); at != std::string::npos; at = t.find(q, at + 1)) {
        size_t i = Blank(t, at + q.size());
        if (i >= t.size() || t[i] != ':') continue;
        i = Blank(t, i + 1);
        if (i < t.size() && (!start || t[i] == start)) return i;
    }
    return std::string::npos;
}
std::string Text(const std::string& t, const std::string& name) {
    size_t i = Find(t, name, '"');
    return i == std::string::npos ? std::string() : ReadString(t, i);
}
// The first error code that is not 0, 0 if there is none.
int Error(const std::string& t) {
    for (size_t at = t.find("\"error_code\""); at != std::string::npos; at = t.find("\"error_code\"", at + 1)) {
        const size_t i = t.find(':', at);
        if (i == std::string::npos) break;
        if (const int code = std::atoi(t.c_str() + i + 1)) return code;
    }
    return 0;
}
// The texts and numbers of the first object with this name; a list gives its texts with commas between.
Fields Object(const std::string& t, const std::string& name) {
    Fields out;
    size_t i = Find(t, name, '{');
    if (i == std::string::npos) return out;
    for (i = Blank(t, i + 1); i < t.size() && t[i] == '"'; i = Blank(t, i + 1)) {
        const std::string key = ReadString(t, i);
        i = Blank(t, i);
        if (i >= t.size() || t[i] != ':') break;
        i = Blank(t, i + 1);
        if (i >= t.size()) break;
        std::string v;
        if (t[i] == '"') v = ReadString(t, i);
        else if (t[i] == '[' || t[i] == '{') {
            const bool list = t[i] == '[';
            int depth = 0;
            do {
                if (t[i] == '"') { const std::string s = ReadString(t, i); if (list) v += (v.empty() ? "" : ",") + s; continue; }
                if (t[i] == '[' || t[i] == '{') depth++;
                if (t[i] == ']' || t[i] == '}') depth--;
                i++;
            } while (depth && i < t.size());
        } else while (i < t.size() && t[i] != ',' && t[i] != '}') v += t[i++];
        out[key] = v;
        i = Blank(t, i);
        if (i >= t.size() || t[i] != ',') break;
    }
    return out;
}

std::vector<TapoChoice> Announced(const std::string& key, const std::string& list) {
    std::vector<TapoChoice> out;
    for (size_t i = 0; i < list.size();) {
        const size_t end = std::min(list.find(',', i), list.size());
        const std::string v = list.substr(i, end - i);
        std::string label = v;
        if (key == "frame_rate") label = std::to_string(std::atoi(v.c_str()) & 0xFFFF);     // 65551 = 65536 + 15
        if (key == "resolution") label = v.substr(v.find('*') + 1) + "p";
        if (!v.empty()) out.push_back({v, label});
        i = end + 1;
    }
    return out;
}

constexpr const char* kRestore = "*restore";      // orders, among the settings to send
constexpr const char* kReboot = "*reboot";

const char* PlaceName(TapoSetting::Place p) { return p == TapoSetting::Common ? "common" : p == TapoSetting::Switch ? "switch" : "main"; }
const TapoSetting* FindSetting(const std::string& key) {
    for (const auto& s : TapoSettings()) if (key == s.key) return &s;
    return nullptr;
}
// The camera may have its own word for "manual".
std::string Shown(const std::string& key, const std::string& v) { return key == "wb_type" && v != "auto" ? "manual" : v; }

}  // namespace

struct TapoClient::Worker {
    std::string host, password;
    std::function<void(bool)> onChange;    // cleared when the client goes away
    std::mutex notify;                     // held while onChange runs
    std::mutex lock;
    std::condition_variable wake;
    TapoState state;
    std::vector<std::pair<std::string, std::string>> wanted;
    bool open = false, quit = false;

    // worker thread only
    std::string cnonce, hash, key, iv, token;
    long seq = 0;

    void Changed(bool restart = false) {
        std::lock_guard<std::mutex> g(notify);
        if (onChange) onChange(restart);
    }

    void Login() {
        token.clear();
        cnonce = Hex(tapo_sys::Random(8));
        const std::string head = "{\"method\":\"login\",\"params\":{\"cnonce\":\"" + cnonce + "\",\"encrypt_type\":\"3\",";
        const std::string hello = tapo_sys::Post(host, "/", "", head + "\"username\":\"admin\"}}");
        const std::string nonce = Text(hello, "nonce"), proof = Text(hello, "device_confirm");
        if (nonce.empty() || proof.empty()) throw std::runtime_error("cette caméra ne donne pas accès à ses réglages");
        hash = Sha(password);
        // Compared here: the camera locks itself after a few wrong passwords, and this way none is ever sent.
        const std::string k = Sha(cnonce + hash + nonce);
        if (proof != k + nonce + cnonce) throw Wrong("le mot de passe de la caméra n'ouvre pas ses réglages");
        const std::string r = tapo_sys::Post(host, "/", "", head + "\"digest_passwd\":\"" + Sha(hash + cnonce + nonce) + cnonce + nonce + "\",\"username\":\"admin\"}}");
        const std::string stok = Text(r, "stok");
        const size_t s = Find(r, "start_seq", 0);
        if (stok.empty() || s == std::string::npos) throw std::runtime_error("la caméra refuse la connexion (code " + std::to_string(Error(r)) + ")");
        seq = std::atol(r.c_str() + s + (r[s] == '"' ? 1 : 0));
        key = tapo_sys::Sha256("lsk" + cnonce + nonce + k).substr(0, 16);
        iv = tapo_sys::Sha256("ivb" + cnonce + nonce + k).substr(0, 16);
        token = stok;
    }

    std::string Ask(const std::string& request) {
        const std::string body = "{\"method\":\"securePassthrough\",\"params\":{\"request\":\"" + ToB64(tapo_sys::Aes128Cbc(true, key, iv, request)) + "\"}}";
        const std::string n = std::to_string(seq++);
        const std::string r = tapo_sys::Post(host, "/stok=" + token + "/ds", "Seq: " + n + "\r\nTapo_tag: " + Sha(Sha(hash + cnonce) + body + n) + "\r\n", body);
        const std::string answer = Text(r, "response");
        if (!answer.empty()) return tapo_sys::Aes128Cbc(false, key, iv, FromB64(answer));
        if (r.empty() || Error(r) == -40401) throw Expired("la caméra a fermé la session (code " + std::to_string(Error(r)) + ")");
        return r;
    }
    // A session ends by itself after a while: opened again once.
    std::string Request(const std::string& request) {
        if (token.empty()) Login();
        try { return Ask(request); }
        catch (const Expired&) { Login(); return Ask(request); }
    }
    std::string Call(const std::string& method, const std::string& params) {
        return Request("{\"method\":\"multipleRequest\",\"params\":{\"requests\":[{\"method\":\"" + method + "\",\"params\":" + params + "}]}}");
    }

    Fields Read(TapoSetting::Place p) {
        const std::string t = p == TapoSetting::Common ? Call("getLightFrequencyInfo", "{\"image\":{\"name\":\"common\"}}")
                            : p == TapoSetting::Switch ? Call("getRotationStatus", "{\"image\":{\"name\":[\"switch\"]}}")
                                                       : Call("getVideoQualities", "{\"video\":{\"name\":[\"main\"]}}");
        return Object(t, PlaceName(p));
    }

    void ReadAll() {
        const Fields can = Object(Call("getVideoCapability", "{\"video_capability\":{\"name\":[\"main\"]}}"), "main");
        Fields now[3];
        for (int p = 0; p < 3; p++) now[p] = Read(TapoSetting::Place(p));
        std::lock_guard<std::mutex> g(lock);
        for (const auto& s : TapoSettings()) {
            if (s.place == TapoSetting::App) continue;
            const auto v = now[s.place].find(s.key);
            if (v == now[s.place].end()) continue;
            TapoValue& out = state.values[s.key];
            if (!out.waiting) out.value = Shown(s.key, v->second);
            const auto list = can.find(std::string(s.key) + "s");
            out.choices = s.choices.empty() && list != can.end() ? Announced(s.key, list->second) : s.choices;
        }
        if (state.values.empty()) throw std::runtime_error("cette caméra ne donne pas ses réglages");
        state.ready = true;
    }

    void Apply(const std::string& k, const std::string& value) {
        const TapoSetting* s = FindSetting(k);
        if (!s) return;
        const char* object = s->place == TapoSetting::Main ? "video" : "image";
        const char* method = k == "inf_type" ? "setDayNightModeConfig" : s->place == TapoSetting::Common ? "setLightFrequencyInfo"
                           : s->place == TapoSetting::Switch ? "setRotationStatus" : "";
        std::vector<std::string> words = {value};
        if (k == "wb_type" && value == "manual") words = {"manual", "custom"};
        bool kept = false;
        Fields now;
        for (const auto& word : words) {
            const std::string body = "\"" + std::string(object) + "\":{\"" + PlaceName(s->place) + "\":{" + Quote(k) + ":" + Quote(word) + "}}";
            // Two ways to ask, by firmware and by setting; the named one first where it is known to work.
            const bool named = k == "inf_type" || s->place == TapoSetting::Switch;
            for (int way = 0; way < 2 && !kept; way++) {
                const bool byName = (way == 0) == named;
                if (byName && !*method) continue;
                const std::string r = byName ? Call(method, "{" + body + "}") : Request("{\"method\":\"set\"," + body + "}");
                if (Error(r)) continue;
                for (int i = 0; i < 4 && !kept; i++) {         // the video settings take a moment
                    if (i) std::this_thread::sleep_for(500ms);
                    now = Read(s->place);
                    kept = now[k] == word;
                    std::lock_guard<std::mutex> g(lock);
                    if (quit) return;
                }
            }
            if (kept) break;
        }
        if (now.empty()) now = Read(s->place);
        std::lock_guard<std::mutex> g(lock);
        TapoValue& v = state.values[k];
        for (const auto& w : wanted) if (w.first == k) return;      // already changed again
        v.waiting = false;
        v.refused = !kept;
        v.value = Shown(k, now[k]);
    }

    void RestoreAll() {
        std::string all;
        for (const auto& s : TapoSettings()) if (s.original && s.place == TapoSetting::Common) all += (all.empty() ? "" : ",") + Quote(s.key) + ":" + Quote(s.original);
        const std::string body = "\"image\":{\"common\":{" + all + "}}";
        if (Error(Request("{\"method\":\"set\"," + body + "}"))) Call("setLightFrequencyInfo", "{" + body + "}");
        std::this_thread::sleep_for(700ms);
        const Fields now = Read(TapoSetting::Common);           // what did not follow is sent alone
        for (const auto& s : TapoSettings()) {
            const auto v = now.find(s.key);
            if (s.original && s.place == TapoSetting::Common && v != now.end() && v->second != s.original) Apply(s.key, s.original);
        }
    }

    void Run() {
        auto retry = std::chrono::steady_clock::now();
        bool wrong = false;
        for (;;) {
            std::string k, value;
            bool read = false;
            {
                std::unique_lock<std::mutex> g(lock);
                wake.wait(g, [&] { return quit || (!wrong && (open || !wanted.empty())); });
                while (!quit && std::chrono::steady_clock::now() < retry) wake.wait_until(g, retry);
                if (quit) return;
                if (open || !state.ready) read = true;
                else { k = wanted.front().first; value = wanted.front().second; wanted.erase(wanted.begin()); }
                open = false;
            }
            bool restart = false;
            int pause = 5;
            try {
                if (read) ReadAll();
                else if (k == kRestore) {
                    RestoreAll();
                    ReadAll();
                } else if (k == kReboot) {
                    Call("rebootDevice", "{\"system\":{\"reboot\":\"null\"}}");
                    pause = 40;
                    throw std::runtime_error("La caméra redémarre, environ une minute…");
                } else {
                    Apply(k, value);
                    restart = k == "resolution" || k == "encode_type";
                }
                std::lock_guard<std::mutex> g(lock);
                state.error.clear();
            } catch (const std::exception& e) {
                wrong = dynamic_cast<const Wrong*>(&e) != nullptr;
                retry = std::chrono::steady_clock::now() + std::chrono::seconds(pause);
                token.clear();
                std::lock_guard<std::mutex> g(lock);
                state.error = e.what();
                if (read || k[0] == '*') open = !wrong;
                else {
                    TapoValue& v = state.values[k];
                    v.waiting = false;
                    v.refused = true;
                    open = true;                                    // shows again what the camera really has
                }
            }
            Changed(restart);
        }
    }
};

TapoClient::TapoClient(const IpCamConfig& config, std::function<void(bool)> onChange) : w_(std::make_shared<Worker>()) {
    w_->host = config.host;
    w_->password = config.password;
    w_->onChange = std::move(onChange);
    std::thread([w = w_] { w->Run(); }).detach();
}

TapoClient::~TapoClient() {
    { std::lock_guard<std::mutex> g(w_->notify); w_->onChange = nullptr; }
    { std::lock_guard<std::mutex> g(w_->lock); w_->quit = true; }
    w_->wake.notify_all();
}

void TapoClient::Open() {
    { std::lock_guard<std::mutex> g(w_->lock); w_->open = true; }
    w_->wake.notify_all();
}

void TapoClient::Set(const std::string& key, const std::string& value) {
    {
        std::lock_guard<std::mutex> g(w_->lock);
        const auto v = w_->state.values.find(key);
        if (v == w_->state.values.end() || (v->second.value == value && !v->second.refused)) return;
        v->second.value = value;
        v->second.waiting = true;
        v->second.refused = false;
        bool known = false;
        for (auto& w : w_->wanted) if (w.first == key) { w.second = value; known = true; }
        if (!known) w_->wanted.push_back({key, value});
    }
    w_->wake.notify_all();
}

void TapoClient::Do(const char* order) {
    {
        std::lock_guard<std::mutex> g(w_->lock);
        w_->wanted = {{order, ""}};                     // instead of what was still to be sent
        for (auto& v : w_->state.values) v.second.waiting = v.second.refused = false;
    }
    w_->wake.notify_all();
}
void TapoClient::Restore() { Do(kRestore); }
void TapoClient::Reboot() { Do(kReboot); }

TapoState TapoClient::State() const {
    std::lock_guard<std::mutex> g(w_->lock);
    return w_->state;
}

#include "config.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>

namespace {

std::string Trim(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

int Port(const std::string& s, int def) {
    const int n = std::atoi(s.c_str());
    return n > 0 && n < 65536 ? n : def;
}

}  // namespace

IpCamConfig CameraConfig::Stream(bool low) const {
    IpCamConfig c;
    c.name = name;
    c.enabled = true;
    c.host = host;
    c.port = port;
    c.user = user;
    c.password = password;
    c.lowRes = low;
    if (brand == "tapo") c.path = IpCamConfig::kTapoPath;
    else if (brand == "autre") c.path = low ? lowPath : path;
    return c;
}

DvrConfig CameraConfig::Dvr() const {
    DvrConfig c;
    c.host = host;
    c.port = port;
    c.user = user;
    c.password = password;
    c.channels = channels;
    return c;
}

bool LoadConfig(const std::string& path, ServerConfig& config, std::string& error) {
    std::ifstream f(path);
    if (!f) { error = "impossible de lire " + path; return false; }
    config = {};
    std::string line;
    CameraConfig* cam = nullptr;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string t = Trim(line);
        if (t.empty() || t[0] == '#') continue;
        if (t[0] == '[') {
            cam = nullptr;
            if (t == "[camera]") { config.cameras.emplace_back(); cam = &config.cameras.back(); }
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = Trim(line.substr(0, eq)), v = Trim(line.substr(eq + 1));
        if (!cam) {
            if (key == "port") config.port = Port(v, 8554);
            else if (key == "identifiant") config.user = v;
            else if (key == "empreinte") config.key = v;
        } else if (key == "nom") cam->name = v;
        else if (key == "marque") cam->brand = v;
        else if (key == "adresse") cam->host = v;
        else if (key == "port") cam->port = Port(v, 554);
        else if (key == "identifiant") cam->user = v;
        else if (key == "mot_de_passe") cam->password = line.substr(eq + 1);      // as typed, spaces included
        else if (key == "canaux") cam->channels = std::atoi(v.c_str());
        else if (key == "chemin") cam->path = v;
        else if (key == "chemin_reduit") cam->lowPath = v;
    }
    for (const auto& c : config.cameras)
        if (c.host.empty() || c.channels < 1 || c.channels > 16 || (c.brand != "tapo" && c.brand != "swann" && c.brand != "xiongmai" && (c.brand != "autre" || c.path.empty()))) {
            error = "caméra incomplète dans " + path;
            return false;
        }
    if (config.user.empty() || config.key.size() != 32) { error = "identifiant du DVR absent de " + path; return false; }
    return true;
}

bool SaveConfig(const std::string& path, const ServerConfig& config, std::string& error) {
    std::string s = "# Réglages du DVR HibouDeNuit. Contient des mots de passe : ne pas copier ni partager.\n";
    s += "port=" + std::to_string(config.port) + "\nidentifiant=" + config.user + "\nempreinte=" + config.key + "\n";
    for (const auto& c : config.cameras) {
        s += "\n[camera]\nnom=" + c.name + "\nmarque=" + c.brand + "\nadresse=" + c.host + "\nport=" + std::to_string(c.port) +
             "\nidentifiant=" + c.user + "\nmot_de_passe=" + c.password + "\n";
        if (c.IsDvr()) s += "canaux=" + std::to_string(c.channels) + "\n";
        if (c.brand == "autre") s += "chemin=" + c.path + "\nchemin_reduit=" + c.lowPath + "\n";
    }
    // A new file put in place at once: a power cut never leaves half a file.
    const std::string tmp = path + ".nouveau";
    unlink(tmp.c_str());
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    bool ok = fd >= 0;
    for (size_t off = 0; ok && off < s.size();) {
        const ssize_t n = write(fd, s.data() + off, s.size() - off);
        if (n <= 0) ok = false; else off += size_t(n);
    }
    struct stat st = {};
    const std::string dir = path.substr(0, path.rfind('/') + 1);
    if (ok && geteuid() == 0 && stat(dir.c_str(), &st) == 0) ok = fchown(fd, st.st_uid, st.st_gid) == 0;
    if (ok) ok = fsync(fd) == 0;
    if (fd >= 0) close(fd);
    if (ok) ok = rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok) { error = "impossible d'écrire " + path + " : " + std::strerror(errno); unlink(tmp.c_str()); }
    return ok;
}

// ---------------------------------------------------------------- questions

namespace {

struct EndOfInput {};

std::string Ask(const std::string& label, const std::string& def = "") {
    std::cout << label;
    if (!def.empty()) std::cout << " [" << def << "]";
    std::cout << " : " << std::flush;
    std::string s;
    if (!std::getline(std::cin, s)) throw EndOfInput();
    s = Trim(s);
    return s.empty() ? def : s;
}

std::string AskSecret(const std::string& label) {
    std::cout << label << " (rien ne s'affiche) : " << std::flush;
    termios old = {};
    const bool tty = tcgetattr(0, &old) == 0;
    if (tty) { termios t = old; t.c_lflag &= ~tcflag_t(ECHO); tcsetattr(0, TCSAFLUSH, &t); }
    std::string s;
    const bool ok = bool(std::getline(std::cin, s));
    if (tty) tcsetattr(0, TCSAFLUSH, &old);
    std::cout << "\n";
    if (!ok) throw EndOfInput();
    if (!s.empty() && s.back() == '\r') s.pop_back();
    return s;
}

bool Yes(const std::string& question, bool def) {
    const std::string a = Ask(question + (def ? " (O/n)" : " (o/N)"));
    return a.empty() ? def : a[0] == 'o' || a[0] == 'O' || a[0] == 'y' || a[0] == 'Y';
}

// Opens the camera for a moment: empty = its picture arrives, otherwise what went wrong.
std::string TryCamera(const IpCamConfig& config) {
    std::mutex lock;
    std::string message = "pas de réponse";
    std::atomic<int> result{0};
    RtspClient client(config, [&](RtspClient::State state, const std::string& m) {
        if (state != RtspClient::State::Disconnected && state != RtspClient::State::AuthFailed) return;
        std::lock_guard<std::mutex> g(lock);
        message = m;
        if (!result) result = 2;
    }, [&](std::vector<uint8_t>&&, bool, bool) { result = 1; });
    client.Start();
    for (int i = 0; i < 120 && !result; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    client.Stop();
    std::lock_guard<std::mutex> g(lock);
    return result == 1 ? "" : message;
}

// The same for a Swann DVR: its first camera.
std::string TryDvr(const CameraConfig& c) {
    struct Watch : DvrClient::Listener {
        std::atomic<int> result{0};
        void OnState(DvrClient::State s, const std::string&) override { if (s == DvrClient::State::AuthFailed && !result) result = 2; }
        void OnFrame(int, std::vector<uint8_t>&&, bool) override { result = 1; }
    } watch;
    DvrClient client(c.Dvr(), &watch);
    client.StartChannel(0);
    client.Start();
    for (int i = 0; i < 120 && !watch.result; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    client.Stop();
    return watch.result == 1 ? "" : watch.result == 2 ? "identifiant ou mot de passe refusé" : "pas de réponse";
}

void AskCamera(CameraConfig& c) {
    c.name = Ask("  Nom", c.name);
    const std::string brand = Ask("  Marque : 1 = Tapo, 2 = iCSee ou XMEye, 3 = autre, 4 = DVR Swann",
                                  c.brand == "xiongmai" ? "2" : c.brand == "autre" ? "3" : c.IsDvr() ? "4" : "1");
    const bool was = c.IsDvr();
    c.brand = brand == "2" ? "xiongmai" : brand == "3" ? "autre" : brand == "4" ? "swann" : "tapo";
    if (was != c.IsDvr()) c.port = c.IsDvr() ? 9000 : 554;
    do c.host = Ask("  Adresse IP", c.host); while (c.host.empty());
    if (c.brand == "autre") {
        do c.path = Ask("  Chemin RTSP de l'image normale", c.path); while (c.path.empty());
        c.lowPath = Ask("  Chemin RTSP de l'image réduite (vide = aucune)", c.lowPath);
        c.port = Port(Ask("  Port RTSP", std::to_string(c.port)), 554);
    }
    if (c.IsDvr()) {
        do c.channels = std::atoi(Ask("  Nombre de caméras branchées dessus, 1 à 16", std::to_string(c.channels)).c_str());
        while (c.channels < 1 || c.channels > 16);
    }
    do c.user = Ask(c.IsDvr() ? "  Identifiant du Swann" : "  Identifiant de la caméra", c.user.empty() && (c.brand == "xiongmai" || c.IsDvr()) ? "admin" : c.user); while (c.user.empty());
    const std::string typed = AskSecret(std::string(c.IsDvr() ? "  Mot de passe du Swann" : "  Mot de passe de la caméra") + (c.password.empty() ? "" : ", Entrée = garder l'actuel"));
    if (!typed.empty()) c.password = typed;
    std::cout << "  Essai de la caméra…" << std::flush;
    const std::string error = c.IsDvr() ? TryDvr(c) : TryCamera(c.Stream(false));
    std::cout << (error.empty() ? " l'image arrive.\n" : " échec : " + error + ".\n");
    if (!error.empty() && !c.IsDvr())
        std::cout << "  Si tout est bien tapé, trop d'appareils sont peut-être déjà connectés à cette caméra : en fermer un et recommencer.\n";
}

}  // namespace

int Configure(const std::string& path) {
    ServerConfig config;
    std::string error;
    struct stat st = {};
    const bool existing = stat(path.c_str(), &st) == 0;
    if (existing) LoadConfig(path, config, error);
    try {
        std::cout << "Réglages du DVR HibouDeNuit\n===========================\n\n";
        if (config.key.empty() || Yes("Changer l'identifiant et le mot de passe du DVR ?", false)) {
            std::cout << "Choisis un identifiant et un mot de passe pour ton DVR. Tu les taperas une fois dans chaque application.\n"
                         "Prends un mot de passe différent de ceux des caméras.\n";
            std::string user;
            do user = Ask("  Identifiant du DVR", config.user.empty() ? "hibou" : config.user);
            while (user.find_first_of("\":") != std::string::npos);
            for (;;) {
                const std::string a = AskSecret("  Mot de passe du DVR, 8 caractères ou plus");
                if (a.size() < 8) { std::cout << "  Trop court.\n"; continue; }
                if (a != AskSecret("  Encore une fois")) { std::cout << "  Les deux sont différents.\n"; continue; }
                config.user = user;
                config.key = Md5Hex(user + ":" + kRealm + ":" + a);
                break;
            }
        }
        for (;;) {
            std::cout << "\nCaméras :\n";
            for (size_t i = 0; i < config.cameras.size(); i++)
                std::cout << "  " << i + 1 << ". " << (config.cameras[i].name.empty() ? "sans nom" : config.cameras[i].name) << " (" << config.cameras[i].host << ")\n";
            if (config.cameras.empty()) std::cout << "  aucune pour l'instant\n";
            const std::string a = Ask("\na = ajouter une caméra, un numéro = la modifier, r puis un numéro = la retirer, Entrée = terminer");
            if (a.empty()) break;
            if (a == "a" || a == "A") {
                CameraConfig c;
                AskCamera(c);
                if (Yes("  Garder cette caméra ?", true)) config.cameras.push_back(c);
                continue;
            }
            const bool remove = a[0] == 'r' || a[0] == 'R';
            const int n = std::atoi(a.c_str() + (remove ? 1 : 0));
            if (n < 1 || size_t(n) > config.cameras.size()) { std::cout << "Réponse non comprise.\n"; continue; }
            if (remove) config.cameras.erase(config.cameras.begin() + n - 1);
            else AskCamera(config.cameras[size_t(n - 1)]);
        }
    } catch (const EndOfInput&) {
        std::cout << "\nAbandon : rien n'a été changé.\n";
        return 1;
    }
    if (!SaveConfig(path, config, error)) { std::cerr << error << "\n"; return 1; }
    std::cout << "\nRéglages enregistrés.\n";
    return 0;
}

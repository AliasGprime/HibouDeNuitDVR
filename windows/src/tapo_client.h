// Reads and changes the picture settings of a Tapo camera over the local network (its own HTTPS interface).
// Shared by the Windows and Linux apps; tapo_sys_*.cpp holds what depends on the system.
#pragma once
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "rtsp_client.h"

struct TapoChoice { std::string value, label; };

struct TapoSetting {
    enum Place { Common, Switch, Main, App };   // the camera's object that holds it; App: made by the app, which adds its value
    enum Look { Buttons, Slider, Steps };  // Slider: 0 to 100; Steps: a slider along the choices
    const char* group;                     // UTF-8, as shown
    const char* label;
    const char* key;
    Place place;
    Look look;
    std::vector<TapoChoice> choices;       // empty: as announced by the camera
    const char* original;                  // factory value, nullptr = "restore" leaves it alone
};
inline constexpr const char* kTapoLight = "app_light";
const std::vector<TapoSetting>& TapoSettings();

struct TapoValue {
    std::string value;                     // asked for or in place
    std::vector<TapoChoice> choices;
    bool waiting = false;                  // being sent
    bool refused = false;                  // the camera did not keep the last one asked for
};

struct TapoState {
    bool ready = false;                    // the values have been read
    std::string error;                     // UTF-8, empty = fine
    std::map<std::string, TapoValue> values;   // by key; what the camera does not have is absent
};

class TapoClient {
public:
    // onChange runs on the worker thread; restart: the video must be opened again.
    TapoClient(const IpCamConfig& config, std::function<void(bool restart)> onChange);
    ~TapoClient();                         // never waits for the camera
    void Open();                           // connects if needed, and reads the values again
    void Set(const std::string& key, const std::string& value);   // never blocks; only the last value of each key is sent
    void Restore();                        // factory values of the picture, sent again even where they are shown
    void Reboot();                         // the camera is away for about a minute
    TapoState State() const;

private:
    void Do(const char* order);
    struct Worker;
    std::shared_ptr<Worker> w_;
};

// What depends on the system. Data is raw bytes; the functions throw std::runtime_error (UTF-8).
namespace tapo_sys {
std::string Post(const std::string& host, const std::string& path, const std::string& headers, const std::string& body);
std::string Sha256(const std::string& data);
std::string Aes128Cbc(bool encrypt, const std::string& key, const std::string& iv, const std::string& data);   // PKCS#7
std::string Random(size_t n);
}

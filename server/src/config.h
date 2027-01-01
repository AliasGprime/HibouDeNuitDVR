// Settings of the relay: one text file, readable only by the account of the service (it holds the camera passwords).
#pragma once
#include "dvr_client.h"
#include "rtsp_client.h"

#include <string>
#include <vector>

struct CameraConfig {
    std::string name;
    std::string brand;              // "tapo", "xiongmai", "autre", or "swann": a whole DVR
    std::string host;
    int port = 554;
    std::string user, password;
    std::string path, lowPath;      // brand "autre" only; no lowPath = no reduced picture

    int channels = 8;               // brand "swann" only: how many cameras it has

    bool IsDvr() const { return brand == "swann"; }
    bool HasLow() const { return brand != "autre" || !lowPath.empty(); }
    IpCamConfig Stream(bool low) const;     // how to open one of its two pictures
    DvrConfig Dvr() const;                  // the same for a DVR
};

struct ServerConfig {
    int port = 8554;
    std::string user;
    std::string key;                // MD5(user:realm:password), what the login needs: the password itself is not kept
    std::vector<CameraConfig> cameras;
};

constexpr const char* kRealm = "HibouDeNuitDVR";
constexpr const char* kConfigPath = "/etc/hibou-dvr/hibou-dvr.conf";
constexpr const char* kStatusPath = "/run/hibou-dvr/etat";

bool LoadConfig(const std::string& path, ServerConfig& config, std::string& error);
bool SaveConfig(const std::string& path, const ServerConfig& config, std::string& error);   // keeps the owner of the folder

// Questions in the terminal; the passwords are typed without being shown.
int Configure(const std::string& path);

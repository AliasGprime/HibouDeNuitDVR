// The list of the cameras a relay (server/) has, with what it takes to reach each of them directly when the relay is away.
// It travels sealed: only who knows the password of the relay can read it or make it. Shared by the relay and the viewers.
#pragma once
#include <string>
#include <vector>

struct RelayCamera {
    std::string name;
    std::string brand;              // "tapo", "xiongmai", "autre", or "swann": a whole DVR
    std::string host;
    int port = 554;
    std::string user, password;
    std::string path;               // brand "autre" only
    int channels = 0;               // brand "swann" only

    bool IsDvr() const { return brand == "swann"; }
};

std::string RelayCamerasText(const std::vector<RelayCamera>& cameras);
bool ParseRelayCameras(const std::string& text, std::vector<RelayCamera>& cameras);

// `key` is MD5(user:realm:password) in hexadecimal, which both sides have. The two numbers used once make each answer unique.
// The result of Seal is printable; Open returns false if the key is not the right one or if something was changed on the way.
std::string Seal(const std::string& text, const std::string& key, const std::string& serverNonce, const std::string& clientNonce);
bool Open(const std::string& sealed, const std::string& key, const std::string& serverNonce, const std::string& clientNonce, std::string& text);

// Exposed for tests. Both return the raw bytes.
std::string Sha256(const std::string& s);
std::string HmacSha256(std::string key, const std::string& s);

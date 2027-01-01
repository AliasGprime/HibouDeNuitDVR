#include "relay_cameras.h"

#include <cstdint>
#include <cstdlib>

std::string Sha256(const std::string& s) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
        0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
        0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
        0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
        0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
        0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::string m = s + '\x80';
    while (m.size() % 64 != 56) m += '\0';
    const uint64_t bits = uint64_t(s.size()) * 8;
    for (int i = 7; i >= 0; i--) m += char(bits >> (8 * i));
    auto rot = [](uint32_t x, int n) { return x >> n | x << (32 - n); };
    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t w[64];
        for (size_t i = 0; i < 16; i++) {
            const auto* p = reinterpret_cast<const unsigned char*>(m.data()) + off + 4 * i;
            w[i] = uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
        }
        for (size_t i = 16; i < 64; i++)
            w[i] = w[i - 16] + (rot(w[i - 15], 7) ^ rot(w[i - 15], 18) ^ w[i - 15] >> 3) + w[i - 7] + (rot(w[i - 2], 17) ^ rot(w[i - 2], 19) ^ w[i - 2] >> 10);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], z = h[7];
        for (size_t i = 0; i < 64; i++) {
            const uint32_t t1 = z + (rot(e, 6) ^ rot(e, 11) ^ rot(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            const uint32_t t2 = (rot(a, 2) ^ rot(a, 13) ^ rot(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            z = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += z;
    }
    std::string out;
    for (uint32_t v : h) for (int i = 3; i >= 0; i--) out += char(v >> (8 * i));
    return out;
}

std::string HmacSha256(std::string key, const std::string& s) {
    if (key.size() > 64) key = Sha256(key);
    key.resize(64, '\0');
    std::string in = key, out = key;
    for (char& c : in) c = char(c ^ 0x36);
    for (char& c : out) c = char(c ^ 0x5c);
    return Sha256(out + Sha256(in + s));
}

namespace {

struct Keys {
    std::string cipher, seal;
    Keys(const std::string& key, const std::string& serverNonce, const std::string& clientNonce) {
        const std::string k = HmacSha256(key, "hibou-cameras|" + serverNonce + "|" + clientNonce);
        cipher = HmacSha256(k, "chiffre");
        seal = HmacSha256(k, "sceau");
    }
};

// Counter mode: the same call hides and shows.
std::string Mask(std::string s, const std::string& key) {
    for (size_t i = 0; i < s.size(); i += 32) {
        const std::string block = HmacSha256(key, std::to_string(i / 32));
        for (size_t j = 0; j < 32 && i + j < s.size(); j++) s[i + j] = char(s[i + j] ^ block[j]);
    }
    return s;
}

std::string Hex(const std::string& s) {
    std::string h;
    for (unsigned char c : s) { h += "0123456789abcdef"[c >> 4]; h += "0123456789abcdef"[c & 15]; }
    return h;
}

bool FromHex(const std::string& h, std::string& s) {
    auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    if (h.size() % 2) return false;
    s.clear();
    for (size_t i = 0; i < h.size(); i += 2) {
        const int a = digit(h[i]), b = digit(h[i + 1]);
        if (a < 0 || b < 0) return false;
        s += char(a << 4 | b);
    }
    return true;
}

}  // namespace

std::string Seal(const std::string& text, const std::string& key, const std::string& serverNonce, const std::string& clientNonce) {
    const Keys k(key, serverNonce, clientNonce);
    const std::string hidden = Mask(text, k.cipher);
    return Hex(HmacSha256(k.seal, hidden) + hidden);
}

bool Open(const std::string& sealed, const std::string& key, const std::string& serverNonce, const std::string& clientNonce, std::string& text) {
    std::string raw;
    if (!FromHex(sealed, raw) || raw.size() < 32) return false;
    const Keys k(key, serverNonce, clientNonce);
    const std::string hidden = raw.substr(32), expected = HmacSha256(k.seal, hidden);
    unsigned char d = 0;
    for (size_t i = 0; i < 32; i++) d = static_cast<unsigned char>(d | (raw[i] ^ expected[i]));
    if (d) return false;
    text = Mask(hidden, k.cipher);
    return true;
}

// The same words as in the settings of the relay.
std::string RelayCamerasText(const std::vector<RelayCamera>& cameras) {
    std::string s = "cameras 1\n";
    for (const auto& c : cameras) {
        s += "[camera]\nnom=" + c.name + "\nmarque=" + c.brand + "\nadresse=" + c.host + "\nport=" + std::to_string(c.port) +
             "\nidentifiant=" + c.user + "\nmot_de_passe=" + c.password + "\n";
        if (!c.path.empty()) s += "chemin=" + c.path + "\n";
        if (c.IsDvr()) s += "canaux=" + std::to_string(c.channels) + "\n";
    }
    return s;
}

bool ParseRelayCameras(const std::string& text, std::vector<RelayCamera>& cameras) {
    cameras.clear();
    if (text.rfind("cameras ", 0) != 0) return false;
    for (size_t pos = 0; pos < text.size();) {
        size_t e = text.find('\n', pos);
        if (e == std::string::npos) e = text.size();
        const std::string line = text.substr(pos, e - pos);
        pos = e + 1;
        if (line == "[camera]") { cameras.emplace_back(); continue; }
        const size_t eq = line.find('=');
        if (eq == std::string::npos || cameras.empty()) continue;
        const std::string key = line.substr(0, eq), v = line.substr(eq + 1);
        RelayCamera& c = cameras.back();
        if (key == "nom") c.name = v;
        else if (key == "marque") c.brand = v;
        else if (key == "adresse") c.host = v;
        else if (key == "port") c.port = std::atoi(v.c_str());
        else if (key == "identifiant") c.user = v;
        else if (key == "mot_de_passe") c.password = v;
        else if (key == "chemin") c.path = v;
        else if (key == "canaux") c.channels = std::atoi(v.c_str());
    }
    // What cannot be used: a kind of camera this version does not know, for example.
    for (size_t i = 0; i < cameras.size();) {
        const RelayCamera& c = cameras[i];
        const bool ok = !c.host.empty() && c.port > 0 && c.port < 65536 &&
                        (c.IsDvr() ? c.channels >= 1 && c.channels <= 16
                                   : c.brand == "tapo" || c.brand == "xiongmai" || (c.brand == "autre" && !c.path.empty()));
        if (ok) i++; else cameras.erase(cameras.begin() + long(i));
    }
    return true;
}

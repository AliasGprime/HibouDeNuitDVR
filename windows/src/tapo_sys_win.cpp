#include "tapo_client.h"
#include "util.h"

#include <bcrypt.h>
#include <winhttp.h>
#include <memory>
#include <stdexcept>

namespace {
struct HttpClose { void operator()(void* h) const { WinHttpCloseHandle(h); } };
using Http = std::unique_ptr<void, HttpClose>;
void Check(bool ok) { if (!ok) throw std::runtime_error("la caméra ne répond pas"); }
void Crypto(NTSTATUS s) { if (s != 0) throw std::runtime_error("chiffrement impossible"); }
}

namespace tapo_sys {

std::string Post(const std::string& host, const std::string& path, const std::string& headers, const std::string& body) {
    // Straight to the camera, never through a proxy.
    Http session(WinHttpOpen(L"Tapo CameraClient Android", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0));
    Check(session != nullptr);
    WinHttpSetTimeouts(session.get(), 5000, 5000, 8000, 8000);
    Http connect(WinHttpConnect(session.get(), FromUtf8(host).c_str(), 443, 0));
    Check(connect != nullptr);
    Http request(WinHttpOpenRequest(connect.get(), L"POST", FromUtf8(path).c_str(), nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE));
    Check(request != nullptr);
    // The camera signs its own certificate; it proves itself with the password instead (see Login).
    DWORD ignore = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                   SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
    WinHttpSetOption(request.get(), WINHTTP_OPTION_SECURITY_FLAGS, &ignore, sizeof(ignore));
    DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof(never));
    const std::wstring head = FromUtf8("Content-Type: application/json\r\n" + headers);
    Check(WinHttpSendRequest(request.get(), head.c_str(), DWORD(-1), (void*)body.data(), DWORD(body.size()), DWORD(body.size()), 0) &&
          WinHttpReceiveResponse(request.get(), nullptr));
    std::string out;
    for (;;) {
        char buf[8192];
        DWORD n = 0;
        Check(WinHttpReadData(request.get(), buf, sizeof(buf), &n) != FALSE);
        if (!n) return out;
        out.append(buf, n);
        if (out.size() > 1 << 20) throw std::runtime_error("réponse trop longue");
    }
}

std::string Sha256(const std::string& data) {
    std::string h(32, '\0');
    Crypto(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, PUCHAR(data.data()), ULONG(data.size()), PUCHAR(h.data()), 32));
    return h;
}

std::string Aes128Cbc(bool encrypt, const std::string& key, const std::string& iv, const std::string& data) {
    BCRYPT_KEY_HANDLE k = nullptr;
    Crypto(BCryptGenerateSymmetricKey(BCRYPT_AES_CBC_ALG_HANDLE, &k, nullptr, 0, PUCHAR(key.data()), ULONG(key.size()), 0));
    std::string v = iv, out(data.size() + 16, '\0');
    ULONG n = 0;
    const NTSTATUS s = (encrypt ? BCryptEncrypt : BCryptDecrypt)(k, PUCHAR(data.data()), ULONG(data.size()), nullptr, PUCHAR(v.data()), ULONG(v.size()),
                                                                PUCHAR(out.data()), ULONG(out.size()), &n, BCRYPT_BLOCK_PADDING);
    BCryptDestroyKey(k);
    Crypto(s);
    out.resize(n);
    return out;
}

std::string Random(size_t n) {
    std::string s(n, '\0');
    Crypto(BCryptGenRandom(nullptr, PUCHAR(s.data()), ULONG(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG));
    return s;
}

}

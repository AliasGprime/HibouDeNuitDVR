#include "updater.h"
#include "util.h"

#include <winhttp.h>
#include <bcrypt.h>
#include <sstream>
#include <vector>

#ifndef APP_VERSION
#define APP_VERSION L"0.0.0"
#endif

namespace {

const wchar_t* kApiHost = L"api.github.com";
const wchar_t* kApiPath = L"/repos/AliasGprime/HibouDeNuitDVR/releases/latest";
const char* kAssetName = "HibouDeNuitDVR.exe";

bool HttpGet(const std::wstring& url, std::string& out, std::wstring& err) {
    URL_COMPONENTS uc = {sizeof(uc)};
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = DWORD(std::size(host));
    uc.lpszUrlPath = path; uc.dwUrlPathLength = DWORD(std::size(path));
    wchar_t extra[2048] = {};
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = DWORD(std::size(extra));
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) { err = L"adresse invalide"; return false; }
    std::wstring fullPath = std::wstring(path) + extra;

    HINTERNET ses = WinHttpOpen(APP_NAME L"/" APP_VERSION, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) { err = L"WinHTTP indisponible"; return false; }
    WinHttpSetTimeouts(ses, 10000, 10000, 15000, 60000);
    bool ok = false;
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    HINTERNET req = con ? WinHttpOpenRequest(con, L"GET", fullPath.c_str(), nullptr, WINHTTP_NO_REFERER,
                                             WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                        : nullptr;
    if (req) {
        const wchar_t* headers = L"Accept: application/vnd.github+json\r\n";
        if (WinHttpSendRequest(req, headers, DWORD(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(req, nullptr)) {
            DWORD status = 0, sz = sizeof(status);
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
            if (status == 200) {
                DWORD avail = 0;
                ok = true;
                while (WinHttpQueryDataAvailable(req, &avail) && avail > 0) {
                    size_t old = out.size();
                    out.resize(old + avail);
                    DWORD read = 0;
                    if (!WinHttpReadData(req, &out[old], avail, &read)) { ok = false; break; }
                    out.resize(old + read);
                }
                if (!ok) err = L"téléchargement interrompu";
            } else if (status == 404) {
                err = L"aucune version publiée";
            } else {
                err = L"réponse HTTP " + std::to_wstring(status);
            }
        } else {
            err = L"pas de connexion à GitHub";
        }
    } else {
        err = L"pas de connexion à GitHub";
    }
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    return ok;
}

// Returns the JSON string value of the first "key" found at or after `from`.
std::string JsonString(const std::string& json, const std::string& key, size_t from, size_t* at = nullptr) {
    std::string needle = "\"" + key + "\"";
    size_t k = json.find(needle, from);
    if (k == std::string::npos) return {};
    size_t colon = json.find(':', k + needle.size());
    size_t q1 = colon == std::string::npos ? colon : json.find('"', colon);
    if (q1 == std::string::npos) return {};
    std::string v;
    for (size_t i = q1 + 1; i < json.size(); i++) {
        if (json[i] == '\\' && i + 1 < json.size()) { v += json[++i]; continue; }
        if (json[i] == '"') { if (at) *at = i; return v; }
        v += json[i];
    }
    return {};
}

std::string Sha256Hex(const std::string& data) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    uint8_t h[32] = {};
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
    BCryptHash(alg, nullptr, 0, (PUCHAR)data.data(), ULONG(data.size()), h, sizeof(h));
    BCryptCloseAlgorithmProvider(alg, 0);
    static const char* hex = "0123456789abcdef";
    std::string s;
    for (uint8_t b : h) { s += hex[b >> 4]; s += hex[b & 15]; }
    return s;
}

std::vector<int> VersionParts(const std::wstring& v) {
    std::vector<int> parts;
    std::wstring cur;
    for (wchar_t c : v) {
        if (c >= L'0' && c <= L'9') cur += c;
        else if (c == L'.') { parts.push_back(cur.empty() ? 0 : std::stoi(cur)); cur.clear(); }
        else if (!parts.empty() || !cur.empty()) break;  // stop at suffixes like "-beta"
    }
    if (!cur.empty()) parts.push_back(std::stoi(cur));
    while (parts.size() < 3) parts.push_back(0);
    return parts;
}

}  // namespace

int CompareVersions(const std::wstring& a, const std::wstring& b) {
    auto pa = VersionParts(a), pb = VersionParts(b);
    for (size_t i = 0; i < 3; i++) if (pa[i] != pb[i]) return pa[i] < pb[i] ? -1 : 1;
    return 0;
}

UpdateInfo CheckForUpdate() {
    UpdateInfo info;
    std::string json;
    std::wstring api = std::wstring(L"https://") + kApiHost + kApiPath;
#ifdef HIBOU_TEST_UPDATES
    // Test builds only: read the release description from a local server.
    wchar_t testApi[512];
    if (GetEnvironmentVariableW(L"HIBOU_UPDATE_API", testApi, 512)) api = testApi;
#endif
    if (!HttpGet(api, json, info.error)) return info;
    std::string tag = JsonString(json, "tag_name", 0);
    if (tag.empty()) { info.error = L"réponse de GitHub illisible"; return info; }
    info.ok = true;
    info.version = FromUtf8(tag[0] == 'v' || tag[0] == 'V' ? tag.substr(1) : tag);
    // Find our asset; its digest and download URL come after its name in the asset object.
    size_t nameAt = json.find(std::string("\"name\":\"") + kAssetName + "\"");
    if (nameAt == std::string::npos) nameAt = json.find(std::string("\"name\": \"") + kAssetName + "\"");
    if (nameAt == std::string::npos) return info;  // release without a Windows build
    size_t urlEnd = 0;
    std::string url = JsonString(json, "browser_download_url", nameAt, &urlEnd);
    std::string digest = JsonString(json, "digest", nameAt);
    size_t digestAt = json.find("\"digest\"", nameAt);
    if (digestAt != std::string::npos && digestAt < urlEnd && digest.rfind("sha256:", 0) == 0)
        info.sha256 = digest.substr(7);
    info.url = FromUtf8(url);
    info.available = !info.url.empty() && CompareVersions(info.version, APP_VERSION) > 0;
    return info;
}

std::wstring InstallUpdate(const UpdateInfo& info, std::wstring& error) {
    std::string data;
    if (!HttpGet(info.url, data, error)) return L"";
    if (data.size() < 64 * 1024 || data[0] != 'M' || data[1] != 'Z') { error = L"fichier reçu invalide"; return L""; }
    if (!info.sha256.empty() && Sha256Hex(data) != info.sha256) { error = L"empreinte SHA-256 incorrecte"; return L""; }

    std::wstring exe = ExePath();
    std::wstring fresh = exe + L".new";
    std::wstring old = exe + L".old";
    HANDLE h = CreateFileW(fresh.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { error = L"impossible d'écrire dans le dossier de l'application"; return L""; }
    DWORD written = 0;
    BOOL wrote = WriteFile(h, data.data(), DWORD(data.size()), &written, nullptr);
    CloseHandle(h);
    if (!wrote || written != data.size()) { DeleteFileW(fresh.c_str()); error = L"écriture incomplète"; return L""; }

    DeleteFileW(old.c_str());
    if (!MoveFileExW(exe.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(fresh.c_str());
        error = L"impossible de remplacer l'application";
        return L"";
    }
    if (!MoveFileExW(fresh.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        MoveFileExW(old.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING);  // roll back
        error = L"impossible de remplacer l'application";
        return L"";
    }
    return exe;
}

void CleanupAfterUpdate() {
    std::wstring old = ExePath() + L".old";
    // The previous process may still be exiting; retry briefly.
    for (int i = 0; i < 20; i++) {
        if (DeleteFileW(old.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) return;
        Sleep(250);
    }
}

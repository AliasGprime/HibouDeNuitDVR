#include "tapo_client.h"

#include <QCryptographicHash>
#include <QNetworkProxy>
#include <QRandomGenerator>
#include <QSslConfiguration>
#include <QSslSocket>
#include <stdexcept>

extern "C" {
#include <libavutil/aes.h>
#include <libavutil/mem.h>
}

namespace tapo_sys {

// Without QNetworkAccessManager, which needs an event loop: this runs on the worker thread of TapoClient.
std::string Post(const std::string& host, const std::string& path, const std::string& headers, const std::string& body) {
    QSslSocket s;
    s.setProxy(QNetworkProxy::NoProxy);
    // The camera signs its own certificate and only knows old ciphers; it proves itself with the password instead.
    s.setPeerVerifyMode(QSslSocket::VerifyNone);
    QSslConfiguration c = s.sslConfiguration();
    c.setProtocol(QSsl::TlsV1_2OrLater);
    c.setBackendConfigurationOption("CipherString", "DEFAULT:AES256-GCM-SHA384:AES128-GCM-SHA256:AES256-SHA:AES128-SHA:@SECLEVEL=0");
    s.setSslConfiguration(c);
    s.connectToHostEncrypted(QString::fromStdString(host), 443);
    if (!s.waitForEncrypted(8000)) throw std::runtime_error("la caméra ne répond pas");
    s.write(QByteArray::fromStdString("POST " + path + " HTTP/1.1\r\nHost: " + host + "\r\nUser-Agent: Tapo CameraClient Android\r\nConnection: close\r\n"
                                      "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n" + headers + "\r\n" + body));
    QByteArray in;
    qsizetype start = -1, length = -1;
    bool chunked = false;
    for (;;) {
        in += s.readAll();
        if (in.size() > 1 << 20) throw std::runtime_error("réponse trop longue");
        if (start < 0 && (start = in.indexOf("\r\n\r\n")) >= 0) {
            start += 4;
            const QByteArray head = in.left(start).toLower();
            chunked = head.contains("transfer-encoding: chunked");
            if (const qsizetype l = head.indexOf("content-length:"); l >= 0) length = head.mid(l + 15, head.indexOf('\r', l) - l - 15).trimmed().toLongLong();
        }
        if (start >= 0 && (length >= 0 ? in.size() >= start + length : chunked && in.endsWith("0\r\n\r\n"))) break;
        if (!s.waitForReadyRead(8000)) {
            in += s.readAll();
            if (start >= 0 && s.state() != QAbstractSocket::ConnectedState) break;     // closed: that was all
            throw std::runtime_error("la caméra ne répond pas");
        }
    }
    if (!chunked) return in.mid(start, length).toStdString();
    std::string out;
    for (qsizetype at = start;;) {
        const qsizetype end = in.indexOf("\r\n", at);
        const int n = end < 0 ? 0 : in.mid(at, end - at).split(';')[0].trimmed().toInt(nullptr, 16);
        if (n <= 0) return out;
        out += in.mid(end + 2, n).toStdString();
        at = end + 2 + n + 2;
    }
}

std::string Sha256(const std::string& data) {
    return QCryptographicHash::hash(QByteArray::fromStdString(data), QCryptographicHash::Sha256).toStdString();
}

std::string Aes128Cbc(bool encrypt, const std::string& key, const std::string& iv, const std::string& data) {
    std::string in = data, v = iv;
    if (encrypt) in.append(16 - in.size() % 16, char(16 - in.size() % 16));
    if (in.empty() || in.size() % 16 || key.size() != 16 || iv.size() != 16) throw std::runtime_error("réponse chiffrée illisible");
    AVAES* a = av_aes_alloc();
    std::string out(in.size(), '\0');
    if (!a || av_aes_init(a, reinterpret_cast<const uint8_t*>(key.data()), 128, !encrypt) < 0) { av_free(a); throw std::runtime_error("chiffrement impossible"); }
    av_aes_crypt(a, reinterpret_cast<uint8_t*>(out.data()), reinterpret_cast<const uint8_t*>(in.data()), int(in.size() / 16), reinterpret_cast<uint8_t*>(v.data()), !encrypt);
    av_free(a);
    if (encrypt) return out;
    const size_t pad = size_t((unsigned char)out.back());
    if (!pad || pad > 16) throw std::runtime_error("réponse chiffrée illisible");
    out.resize(out.size() - pad);
    return out;
}

std::string Random(size_t n) {
    std::string s;
    while (s.size() < n) s += char(QRandomGenerator::system()->generate() & 255);
    return s;
}

}

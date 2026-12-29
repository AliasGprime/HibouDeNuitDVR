// The videos from the Internet (YouTube) shown as tiles: one web page per visible stream.
#pragma once
#include "stream_player.h"

#include <QRect>
#include <QString>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

class StreamViews {
public:
    struct Place {
        int channel = 0;
        std::wstring video;
        QRect rect;
        bool active = true;      // false: window minimized: paused
        bool covered = false;    // out of sight behind a tile shown alone, still playing
        double scale = 1, x = 0, y = 0;   // digital zoom, moved by fractions of `rect`
    };

    // `changed`: a status or a title is new.
    StreamViews(QWidget* parent, std::function<void()> changed) : parent_(parent), changed_(std::move(changed)) {}
    ~StreamViews();

    // Opens, moves and closes the players: those not listed are closed.
    void Show(const std::vector<Place>& places);
    // Closes one player: the next Show() starts it from scratch.
    void Refresh(int channel) { if (!installing_) views_.erase(channel); }
    void Clear() { views_.clear(); }
    bool Empty() const { return views_.empty(); }

    // Qt WebEngine is missing: Install() adds the system's package, which asks for the password in its own window.
    bool CanInstall() const;
    void Install(std::function<void(const QString& error)> done);   // empty error: installed, or cancelled

    QString Status(int channel) const;   // empty = playing
    QString Title(int channel) const;    // empty until YouTube gives it

private:
    struct View {
        Place place;
        std::unique_ptr<StreamPlayer> player;
        QString status, title, zoom;
        bool ready = false, failed = false;
    };
    void Open(View& v);
    void Load(View& v);
    void Apply(View& v);
    void OnMessage(int channel, const StreamPlayer* from, const QString& m);

    QWidget* parent_;
    std::function<void()> changed_;
    std::map<int, std::unique_ptr<View>> views_;
    bool missing_ = false, installing_ = false;
};

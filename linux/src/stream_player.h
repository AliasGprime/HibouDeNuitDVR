// Interface of the small library that shows a web page (stream_player.cpp). It is the only part that needs Qt
// WebEngine: carried inside the program and loaded when the first stream is shown, so that the application still
// starts on a system without WebEngine.
#pragma once
#include <QByteArray>
#include <QString>
#include <functional>

class QWidget;

class StreamPlayer {
public:
    virtual ~StreamPlayer() = default;
    virtual QWidget* Widget() = 0;                  // owned by the player; never takes the mouse nor the keyboard
    virtual void Load(const QByteArray& html) = 0;
    virtual void Run(const QString& script) = 0;
};

// Messages of the page (see player/youtube.html), or "gone" when its process has stopped.
using StreamMessage = std::function<void(const QString&)>;
using CreateStreamPlayer = StreamPlayer* (*)(QWidget* parent, StreamMessage message);
#define CREATE_STREAM_PLAYER "hibouCreateStreamPlayer"

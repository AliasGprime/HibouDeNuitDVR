#include "stream_player.h"
#include "streams.h"

#include <QApplication>
#include <QChildEvent>
#include <QPointer>
#include <QUrl>
#include <QWebEnginePage>
#include <QWebEngineProfile>
#include <QWebEngineScript>
#include <QWebEngineScriptCollection>
#include <QWebEngineSettings>
#include <QWebEngineView>

namespace {

// Nothing is kept on the disk: no cookies, no history.
QWebEngineProfile* Profile() {
    static QPointer<QWebEngineProfile> profile;
    if (!profile) profile = new QWebEngineProfile(qApp);
    return profile;
}

class Page : public QWebEnginePage {
public:
    Page(QObject* parent, StreamMessage message) : QWebEnginePage(Profile(), parent), message_(std::move(message)) {}

protected:
    void javaScriptConsoleMessage(JavaScriptConsoleMessageLevel, const QString& text, int, const QString&) override {
        if (text.startsWith("hibou:")) message_(text.mid(6));
    }
    // Only our own page, never another site in its place.
    bool acceptNavigationRequest(const QUrl& url, NavigationType, bool mainFrame) override {
        return !mainFrame || url.scheme() == "data";
    }

private:
    StreamMessage message_;
};

// The mouse goes to the application, also over the widgets that WebEngine adds later.
class View : public QWebEngineView {
public:
    explicit View(QWidget* parent) : QWebEngineView(parent) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setFocusPolicy(Qt::NoFocus);
        setContextMenuPolicy(Qt::NoContextMenu);
    }

protected:
    void childEvent(QChildEvent* e) override {
        if (e->type() == QEvent::ChildPolished || e->type() == QEvent::ChildAdded)
            if (auto* w = qobject_cast<QWidget*>(e->child())) {
                w->setAttribute(Qt::WA_TransparentForMouseEvents);
                w->setFocusPolicy(Qt::NoFocus);
            }
        QWebEngineView::childEvent(e);
    }
};

class Player : public StreamPlayer {
public:
    Player(QWidget* parent, const StreamMessage& message) : view_(new View(parent)) {
        auto* page = new Page(view_, message);
        page->setBackgroundColor(Qt::black);
        page->setAudioMuted(true);
        page->settings()->setAttribute(QWebEngineSettings::PlaybackRequiresUserGesture, false);
        page->settings()->setAttribute(QWebEngineSettings::ShowScrollBars, false);
        QWebEngineScript script;
        script.setSourceCode(STREAM_FRAME_SCRIPT);
        script.setInjectionPoint(QWebEngineScript::DocumentCreation);
        script.setWorldId(QWebEngineScript::MainWorld);
        script.setRunsOnSubFrames(true);
        page->scripts().insert(script);
        QObject::connect(page, &QWebEnginePage::renderProcessTerminated, view_, [message] { message("gone"); });
        view_->setPage(page);
    }
    ~Player() override { delete view_.data(); }

    QWidget* Widget() override { return view_; }
    void Load(const QByteArray& html) override { view_->setHtml(QString::fromUtf8(html), QUrl("https://net.dvrlive/")); }
    void Run(const QString& script) override { view_->page()->runJavaScript(script); }

private:
    QPointer<View> view_;
};

}  // namespace

extern "C" Q_DECL_EXPORT StreamPlayer* hibouCreateStreamPlayer(QWidget* parent, StreamMessage message) {
    return new Player(parent, message);
}

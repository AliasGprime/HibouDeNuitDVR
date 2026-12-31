// Turns a XiongMai IP camera and changes its lens over the local network (its native protocol, TCP 34567).
// Shared by the Windows and Linux apps. The camera moves from Move(x) until Move(None).
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "rtsp_client.h"

// Wide, Near: the two lenses, see Lens(). ZoomIn, ZoomOut, Speed: only buttons (the app enlarges the picture itself).
enum class PtzMove { None, Up, Down, Left, Right, ZoomIn, ZoomOut, Wide, Near, Speed };

// The arrow for the camera when its picture is shown turned (quarter turns clockwise): they follow what is on screen.
inline PtzMove TurnMove(PtzMove m, int turns) {
    static const PtzMove around[] = {PtzMove::Up, PtzMove::Right, PtzMove::Down, PtzMove::Left};
    for (int i = 0; i < 4; i++)
        if (around[i] == m) return around[(i + 4 - turns) % 4];
    return m;
}

// How the arrows turn the camera. Fine: short separate steps, to aim when zoomed in.
enum PtzSpeed { kPtzFine, kPtzSlow, kPtzFast, kPtzSpeeds };

class PtzClient {
public:
    // onError runs on the worker thread; UTF-8, empty = working again.
    PtzClient(IpCamConfig config, std::function<void(const std::string&)> onError, int port = 34567);
    ~PtzClient();                                    // stops the camera first if it is moving
    void Move(PtzMove move);                         // never blocks; a quick tap gives a small step
    // Changes to PtzMove::Wide or Near, without enlarging. Asked again once there: finds its way again from the
    // start (another app may have zoomed the camera).
    void Lens(PtzMove lens);
    void Known(PtzMove lens);                        // lens left in place last time: no need to find the way again
    PtzMove Lens() const { return shown_; }          // asked for or in place; None = not known
    bool Changing() const { return changing_; }      // a lens change is going on (up to about 10 s)
    void SetSpeed(int speed) { speed_ = speed; }     // a PtzSpeed, from the next move on
    void Ready(bool on);                             // stay logged in, so that a press acts at once

private:
    using Clock = std::chrono::steady_clock;

    void Run();
    bool Quitting();
    void Connect();                                  // connects and logs in
    void Close();
    void WaitIo(bool write, Clock::time_point end);
    void Send(int msg, const std::string& json);
    bool Reply(int msg, int ms, std::string& body);  // false: nothing came in time
    void Command(PtzMove move, bool start, int speed);

    IpCamConfig config_;
    std::function<void(const std::string&)> onError_;
    int port_;
    std::mutex lock_;
    std::condition_variable wake_;
    PtzMove want_ = PtzMove::None;                   // what the user holds now
    PtzMove tap_ = PtzMove::None;                    // last press the worker has not seen yet
    Clock::time_point tapAt_;
    PtzMove lens_ = PtzMove::None;                   // lens to go to, None = there
    PtzMove known_ = PtzMove::None;                  // from Known, not used yet
    std::atomic<PtzMove> shown_{PtzMove::None};
    std::atomic<bool> changing_{false};
    std::atomic<int> speed_{kPtzFast};
    bool ready_ = false;
    bool quit_ = false;
    bool answers_ = false;                           // this camera acknowledges the moves
    bool refused_ = false;                           // wrong password: never tried again
    int unread_ = 0;                                 // answers to starts that had not come in time
    intptr_t sock_ = -1;
    uint32_t session_ = 0, seq_ = 0;
    std::string buf_;
    std::thread thread_;
};

// On-screen buttons, for a w x h picture; `unit` is the size of one 96-dpi pixel.
struct PtzButton { PtzMove move; float x, y, size; };
std::vector<PtzButton> PtzButtons(float w, float h, float unit);

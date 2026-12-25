// Turns and zooms a XiongMai IP camera over the local network (its native protocol, TCP 34567).
// Shared by the Windows and Linux apps. The camera moves from Move(x) until Move(None).
#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "rtsp_client.h"

enum class PtzMove { None, Up, Down, Left, Right, ZoomIn, ZoomOut };

class PtzClient {
public:
    // onError runs on the worker thread; UTF-8, empty = working again.
    PtzClient(IpCamConfig config, std::function<void(const std::string&)> onError, int port = 34567);
    ~PtzClient();                                    // stops the camera first if it is moving
    void Move(PtzMove move);                         // never blocks; a quick tap gives a small step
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
    void Command(PtzMove move, bool start);

    IpCamConfig config_;
    std::function<void(const std::string&)> onError_;
    int port_;
    std::mutex lock_;
    std::condition_variable wake_;
    PtzMove want_ = PtzMove::None;                   // what the user holds now
    PtzMove tap_ = PtzMove::None;                    // last press the worker has not seen yet
    Clock::time_point tapAt_;
    bool ready_ = false;
    bool quit_ = false;
    bool answers_ = false;                           // this camera acknowledges the moves
    bool refused_ = false;                           // wrong password: never tried again
    intptr_t sock_ = -1;
    uint32_t session_ = 0, seq_ = 0;
    std::string buf_;
    std::thread thread_;
};

// On-screen buttons, for a w x h picture; `unit` is the size of one 96-dpi pixel.
struct PtzButton { PtzMove move; float x, y, size; };
std::vector<PtzButton> PtzButtons(float w, float h, float unit);

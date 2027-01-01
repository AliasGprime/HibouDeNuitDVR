// Gives the pictures of the cameras to the viewers, over RTSP (everything in one TCP connection per viewer).
// A single thread serves everybody and never waits for anyone: what a slow viewer cannot take is thrown away.
#pragma once
#include "stream.h"

#include <deque>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class RtspServer {
public:
    explicit RtspServer(const ServerConfig& config);
    ~RtspServer();
    bool Listen(std::string& error);
    void SetStreams(std::vector<Stream*> streams);
    void Publish(int index, FramePtr frame);    // from any thread
    void Wake();                                // from any thread or a signal handler: ends the wait of Poll
    void Poll(int ms);                          // one turn of the loop
    int Viewers(int index) const;
    uint64_t Skipped() const { return skipped_; }

private:
    using Clock = std::chrono::steady_clock;
    struct Item { FramePtr frame; std::string text; const std::string& Data() const { return frame ? frame->wire : text; } };
    struct Client {
        int fd = -1;
        std::string address, in, nonce, session;
        std::deque<Item> out;
        size_t sent = 0;                        // of out.front()
        bool logged = false, playing = false, waitKey = false, closing = false, dead = false, wantWrite = false;
        int stream = -1, failures = 0;
        Clock::time_point since, heard, hold;
    };
    struct Live {                               // what a new viewer starts with
        Stream* source = nullptr;
        std::string sdp;
        FramePtr key;
        std::vector<FramePtr> after;            // pictures since the key one, as long as they are few
        bool complete = false;
        Clock::time_point last;
    };

    void Accept();
    void Read(Client& c);
    void Handle(Client& c, const std::string& request);
    bool Login(Client& c, const std::string& method, const std::string& url, const std::string& headers);
    int FindStream(const std::string& url) const;
    void Reply(Client& c, const std::string& cseq, const std::string& status, const std::string& headers = "", const std::string& body = "");
    void Give(Client& c, const FramePtr& frame);
    void Flush(Client& c);
    void Watch(Client& c, bool write);
    void Sweep();

    const ServerConfig config_;
    std::vector<Live> live_;
    std::list<std::unique_ptr<Client>> clients_;
    int listen_ = -1, epoll_ = -1, event_ = -1;
    uint64_t skipped_ = 0;
    std::mutex lock_;
    std::vector<std::pair<int, FramePtr>> arrived_;
};

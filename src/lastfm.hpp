// lastfm.hpp  --  scrobbling what Custom plays to Last.fm (now playing + track.scrobble).
#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "lastfm_core.hpp"
#include "radio_engine.hpp"

namespace fm {

// Settings live in lastfm.ini in the data folder, apart from radio.ini so that keys don't travel with a
// shared settings file. All network and disk work is on one worker thread; the game tick only hands over.
class LastFm {
public:
    struct Options {
        std::wstring api_url = L"https://ws.audioscrobbler.com/2.0/";
        bool open_browser = true;
        unsigned poll_ms = 5000;
    };

    void start(LogFn log, const std::wstring& data_dir) { start(log, data_dir, Options()); }
    void start(LogFn log, const std::wstring& data_dir, const Options& opt);
    void stop();

    bool enabled() const { return enabled_.load(); }
    bool wants_apps() const { return apps_; }

    // Game tick. song == nullptr when there is nothing to scrobble.
    void tick(const lfm::Song* song, bool audible);

private:
    struct Reply {
        bool ok = false;
        int error = 0;        // Last.fm's error code; 0 with !ok = no usable answer
        std::string body;
    };
    void worker();
    Reply call(std::vector<std::pair<std::string, std::string>> params);
    void sign_in();
    void send_now_playing(const lfm::Scrobble& s);
    void send_queue();
    void save_queue();
    void load_queue();
    void handle_error(const Reply& r, const char* what);
    bool wait_ms(unsigned ms);   // false = stopping

    LogFn log_ = nullptr;
    Options opt_;
    std::wstring ini_, queue_file_;
    std::string key_, secret_, session_;
    bool apps_ = false, now_playing_on_ = true;
    bool asked_ = false, gave_up_ = false;   // worker only
    std::atomic<bool> enabled_{false};

    std::thread thread_;
    std::mutex mu_;
    std::condition_variable cv_;
    bool quit_ = false, dirty_ = false, has_now_ = false;
    lfm::Scrobble now_;
    std::deque<lfm::Scrobble> queue_;
    unsigned long long retry_at_ = 0;
    unsigned backoff_ms_ = 0;

    lfm::Tracker tracker_;          // game tick only
    unsigned long long last_tick_ = 0;
};

} // namespace fm

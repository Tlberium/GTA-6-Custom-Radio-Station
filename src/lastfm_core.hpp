// lastfm_core.hpp  --  the Last.fm rules that need no Windows: what counts as a listen, what a song is called.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace fm::lfm {

struct Song {
    std::string artist, title;
    double len_s = 0, pos_s = 0;   // 0 = unknown
    bool radio = false;            // internet radio: the listener didn't pick it
};

struct Scrobble {
    long long started = 0;         // Unix time (UTC) the song started
    int duration = 0;              // seconds, 0 = unknown
    bool radio = false;
    std::string artist, title;
};

inline std::string trim(std::string s)
{
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && space(s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && space(s[i])) ++i;
    return s.substr(i);
}

// "Song (Official Video)" -> "Song". Only endings that are clearly about the upload, never "(Live)" or "(Remix)".
inline std::string clean_title(std::string t)
{
    static const char* const junk[] = {"official video", "official music video", "official audio",
                                       "official lyric video", "lyric video", "official visualizer",
                                       "music video"};
    for (;;) {
        t = trim(t);
        if (t.size() < 2 || (t.back() != ')' && t.back() != ']')) return t;
        const size_t open = t.rfind(t.back() == ')' ? '(' : '[');
        if (open == std::string::npos) return t;
        std::string inner = trim(t.substr(open + 1, t.size() - open - 2));
        for (auto& c : inner)
            if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
        if (std::none_of(std::begin(junk), std::end(junk), [&](const char* j) { return inner == j; })) return t;
        t.erase(open);
    }
}

// Fills artist / title from what the radio shows. False = not enough to scrobble. A file without an
// artist tag is left out (Last.fm asks clients not to guess from file names); a radio stream sends
// one "Artist - Title" line, which is split.
inline bool name_song(const std::string& title, const std::string& artist, bool is_file, Song& out)
{
    std::string a = trim(artist), t = trim(title);
    if (a.empty()) {
        if (is_file) return false;
        const size_t sep = t.find(" - ");
        if (sep == std::string::npos) return false;
        a = trim(t.substr(0, sep));
        t = t.substr(sep + 3);
    }
    if (a.size() > 4 && a.compare(a.size() - 4, 4, "VEVO") == 0) a = trim(a.substr(0, a.size() - 4));
    t = clean_title(t);
    if (a.empty() || t.empty()) return false;
    out.artist = a;
    out.title = t;
    return true;
}

// Follows the song being heard. Time counts only while it is audible and moving, so pausing, muting
// and seeking forward don't earn a scrobble.
class Tracker {
public:
    static constexpr double kNowPlayingAfter = 5.0;    // skipping through songs sends nothing
    static constexpr double kUnknownLength = 60.0;     // streams: no length to take half of

    struct Out {
        bool now_playing = false, scrobble = false;
        Scrobble item;
    };

    // song == nullptr: nothing nameable on. dt: seconds since the last call. now: Unix time.
    Out tick(const Song* song, bool audible, double dt, long long now)
    {
        Out out;
        if (!song) {
            // A short gap (buffering, the next song loading) keeps the song; a longer one ends it.
            gap_ += dt;
            if (gap_ > 10.0) *this = Tracker{};
            return out;
        }
        gap_ = 0;
        const std::string key = song->artist + '\x1f' + song->title;
        const bool again = key == key_ && done_ && song->pos_s < 3.0 && last_pos_ > 30.0;   // on repeat
        if (key != key_ || again) {
            *this = Tracker{};
            key_ = key;
            last_pos_ = song->pos_s;
        }
        const bool moving = song->pos_s != last_pos_ || (song->pos_s == 0 && song->len_s == 0);
        last_pos_ = song->pos_s;
        if (!audible || !moving) return out;
        if (!started_) started_ = now;
        heard_ += std::clamp(dt, 0.0, 1.0);

        out.item = {started_, int(song->len_s + 0.5), song->radio, song->artist, song->title};
        if (!announced_ && heard_ >= kNowPlayingAfter) announced_ = out.now_playing = true;
        const bool enough = song->len_s > 0 ? song->len_s > 30.0 && heard_ >= std::min(song->len_s / 2, 240.0)
                                            : heard_ >= kUnknownLength;
        if (!done_ && enough) done_ = out.scrobble = true;
        return out;
    }

private:
    std::string key_;
    double heard_ = 0, last_pos_ = 0, gap_ = 0;
    long long started_ = 0;
    bool announced_ = false, done_ = false;
};

// One queued scrobble per line: started <tab> duration <tab> radio <tab> artist <tab> title.
inline std::string to_line(const Scrobble& s)
{
    const auto safe = [](std::string v) {
        for (auto& c : v)
            if (c == '\t' || c == '\r' || c == '\n') c = ' ';
        return v;
    };
    return std::to_string(s.started) + '\t' + std::to_string(s.duration) + '\t' + (s.radio ? "1" : "0") + '\t' +
           safe(s.artist) + '\t' + safe(s.title) + '\n';
}

inline bool from_line(const std::string& line, Scrobble& s)
{
    std::string f[5];
    size_t at = 0;
    for (int i = 0; i < 5; ++i) {
        const size_t end = i < 4 ? line.find('\t', at) : line.size();
        if (end == std::string::npos) return false;
        f[i] = line.substr(at, end - at);
        at = end + 1;
    }
    s.started = std::strtoll(f[0].c_str(), nullptr, 10);
    s.duration = std::atoi(f[1].c_str());
    s.radio = f[2] == "1";
    s.artist = f[3];
    s.title = trim(f[4]);
    return s.started > 0 && !s.artist.empty() && !s.title.empty();
}

} // namespace fm::lfm

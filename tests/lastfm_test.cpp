// Last.fm: the listening rules, and (with a URL) the real client against tests/lastfm_mock.py.
#include "../src/lastfm.hpp"   // before windows.h, whose "far" macro breaks spatial_dsp.hpp

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>


static int fails = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++fails; } } while (0)
static void log_line(const char* f, ...)
{
    va_list a; va_start(a, f); std::vprintf(f, a); va_end(a); std::printf("\n"); std::fflush(stdout);
}

using namespace fm::lfm;

// Plays `secs` seconds in 0.5 s steps; returns how many scrobbles came out.
static int play(Tracker& t, Song s, double secs, bool audible = true, bool moving = true)
{
    int n = 0;
    for (double at = 0; at < secs; at += 0.5) {
        if (moving) s.pos_s += at ? 0.5 : 0;
        n += t.tick(&s, audible, 0.5, 1000).scrobble;
        if (!moving) s.pos_s = 0.1;
    }
    return n;
}

static void rules()
{
    Song s{"A", "B", 200, 0.5, false};
    { Tracker t; CHECK(play(t, s, 99) == 0); }
    { Tracker t; CHECK(play(t, s, 150) == 1); }                       // once, at half
    { Tracker t; CHECK(play(t, s, 150, false) == 0); }                // muted
    { Tracker t; CHECK(play(t, s, 150, true, false) == 0); }          // paused
    { Tracker t; Song x = s; x.len_s = 1000; CHECK(play(t, x, 239) == 0); }
    { Tracker t; Song x = s; x.len_s = 1000; CHECK(play(t, x, 242) == 1); }   // 4 minutes
    { Tracker t; Song x = s; x.len_s = 30; CHECK(play(t, x, 30) == 0); }      // too short
    { Tracker t; Song x = s; x.len_s = 0; CHECK(play(t, x, 59) == 0); CHECK(play(t, x, 3) == 1); }
    { Tracker t; int n = play(t, s, 150); n += play(t, s, 150); CHECK(n == 2); }   // on repeat

    Song o;
    CHECK(name_song("Song (Official Video)", "ArtistVEVO", true, o) && o.title == "Song" && o.artist == "Artist");
    CHECK(name_song("Song (Live)", "A", true, o) && o.title == "Song (Live)");
    CHECK(!name_song("track01", "", true, o));
    CHECK(name_song("Band - Tune - Remix", "", false, o) && o.artist == "Band" && o.title == "Tune - Remix");
    CHECK(!name_song("Station jingle", "", false, o));
    Scrobble a{5, 6, true, "x\ty", "t"}, b;
    std::string line = to_line(a); line.pop_back();
    CHECK(from_line(line, b) && b.artist == "x y" && b.radio && b.started == 5);
    CHECK(!from_line("garbage", b));
}

int wmain(int argc, wchar_t** argv)
{
    rules();
    if (argc >= 4) {
        fm::LastFm lf;
        fm::LastFm::Options opt;
        opt.api_url = argv[1];
        opt.open_browser = false;
        opt.poll_ms = 200;
        lf.start(&log_line, argv[2], opt);
        CHECK(lf.enabled());
        const double secs = _wtof(argv[3]);
        Song s{"Bj\xc3\xb6rk & Co", "Test = Song+1", 31, 0, false};
        const unsigned long long t0 = GetTickCount64();
        for (double at = 0; at < secs; at = (GetTickCount64() - t0) / 1000.0) {
            s.pos_s = at + 0.1;
            lf.tick(&s, true);
            Sleep(100);
        }
        Sleep(1500);
        lf.stop();
    }
    std::printf(fails ? "%d FAILED\n" : "lastfm tests passed\n", fails);
    return fails ? 1 : 0;
}

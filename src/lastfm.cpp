// lastfm.cpp  --  Last.fm Scrobbling 2.0 (https://www.last.fm/api/scrobbling) over WinHTTP.
#include "lastfm.hpp"

#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <shellapi.h>

#include <chrono>
#include <cstring>
#include <ctime>
#include <map>
#include <vector>

#include "json_lite.hpp"

namespace fm {
namespace {

constexpr size_t kMaxQueue = 500;

const char* const kTemplate =
    "; Last.fm scrobbling for Custom Radio. Keep this file private.\r\n"
    "; 1. Create an API account: https://www.last.fm/api/account/create (leave the callback URL empty)\r\n"
    "; 2. Paste the API key and shared secret below and save.\r\n"
    "; 3. Start the game. Your browser opens once: choose \"Yes, allow access\".\r\n"
    "[lastfm]\r\n"
    "api_key=\r\n"
    "api_secret=\r\n"
    "; now_playing=1 also shows the current song on your profile.\r\n"
    "now_playing=1\r\n"
    "; Spotify, Apple Music, TIDAL and Media app can scrobble by themselves: leave 0 or plays count twice.\r\n"
    "scrobble_apps=0\r\n"
    "; Filled in by the mod after you allow access. Delete it to sign in again.\r\n"
    "session_key=\r\n";

std::string md5_hex(const std::string& s)
{
    BCRYPT_ALG_HANDLE alg = nullptr;
    unsigned char d[16] = {};
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_MD5_ALGORITHM, nullptr, 0) != 0) return {};
    const auto st = BCryptHash(alg, nullptr, 0, (PUCHAR)s.data(), (ULONG)s.size(), d, sizeof d);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (st != 0) return {};
    std::string out;
    for (unsigned char c : d) {
        out += "0123456789abcdef"[c >> 4];
        out += "0123456789abcdef"[c & 15];
    }
    return out;
}

std::string form_encode(const std::string& s)
{
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~')
            out += char(c);
        else {
            out += '%';
            out += "0123456789ABCDEF"[c >> 4];
            out += "0123456789ABCDEF"[c & 15];
        }
    }
    return out;
}

std::wstring widen(const std::string& s)
{
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string ini_value(const std::wstring& file, const wchar_t* key)
{
    wchar_t buf[256] = {};
    GetPrivateProfileStringW(L"lastfm", key, L"", buf, 256, file.c_str());
    std::string out;
    for (const wchar_t* p = buf; *p; ++p)
        if (*p > 32 && *p < 127) out += char(*p);   // keys are plain ASCII
    return out;
}

bool post(const std::wstring& url, const std::string& form, std::string& body)
{
    URL_COMPONENTS uc{sizeof uc};
    wchar_t host[256] = {}, path[1024] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 1024;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return false;
    HINTERNET ses = WinHttpOpen(L"GTA6CustomRadio-LastFm/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr,
                                nullptr, 0);
    if (!ses) ses = WinHttpOpen(L"GTA6CustomRadio-LastFm/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0);
    if (!ses) return false;
    WinHttpSetTimeouts(ses, 5000, 5000, 5000, 8000);   // short: closing the game waits for a request in flight
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    HINTERNET req = con ? WinHttpOpenRequest(con, L"POST", path, nullptr, nullptr, nullptr,
                                             uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                        : nullptr;
    bool ok = false;
    const wchar_t* hdr = L"Content-Type: application/x-www-form-urlencoded\r\n";
    if (req && WinHttpSendRequest(req, hdr, (DWORD)-1L, (LPVOID)form.data(), (DWORD)form.size(), (DWORD)form.size(), 0) &&
        WinHttpReceiveResponse(req, nullptr)) {
        // Read the body whatever the status: Last.fm puts its error code there.
        char buf[8192];
        for (;;) {
            DWORD got = 0;
            if (!WinHttpReadData(req, buf, sizeof buf, &got)) break;
            if (!got) { ok = true; break; }
            body.append(buf, got);
            if (body.size() > (1u << 20)) break;
        }
    }
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    return ok;
}

bool parse(const std::string& body, json::Json& root)
{
    json::JsonParser ps{body.data(), body.data() + body.size()};
    return !body.empty() && ps.value(root) && root.kind == json::Json::Obj;
}

} // namespace

void LastFm::start(LogFn log, const std::wstring& data_dir, const Options& opt)
{
    stop();
    log_ = log;
    opt_ = opt;
    ini_ = data_dir + L"\\lastfm.ini";
    queue_file_ = data_dir + L"\\lastfm-queue.txt";
    if (GetFileAttributesW(ini_.c_str()) == INVALID_FILE_ATTRIBUTES) {
        const HANDLE h = CreateFileW(ini_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD n = 0;
            WriteFile(h, kTemplate, (DWORD)strlen(kTemplate), &n, nullptr);
            CloseHandle(h);
        }
    }
    key_ = ini_value(ini_, L"api_key");
    secret_ = ini_value(ini_, L"api_secret");
    session_ = ini_value(ini_, L"session_key");
    apps_ = ini_value(ini_, L"scrobble_apps") == "1";
    now_playing_on_ = ini_value(ini_, L"now_playing") != "0";
    if (key_.empty() || secret_.empty()) {
        log_("lastfm: off (add api_key and api_secret to lastfm.ini to scrobble)");
        return;
    }
    tracker_ = {};
    asked_ = gave_up_ = false;
    last_tick_ = 0;
    quit_ = false;
    enabled_ = true;
    thread_ = std::thread([this] { worker(); });
}

void LastFm::stop()
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    enabled_ = false;
    queue_.clear();
    has_now_ = dirty_ = false;
    retry_at_ = 0;
    backoff_ms_ = 0;
}

void LastFm::tick(const lfm::Song* song, bool audible)
{
    if (!enabled_) return;
    const unsigned long long now = GetTickCount64();
    const double dt = last_tick_ ? double(now - last_tick_) / 1000.0 : 0.0;
    last_tick_ = now;
    const auto out = tracker_.tick(song, audible, dt, (long long)std::time(nullptr));
    if (!out.now_playing && !out.scrobble) return;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (out.now_playing && now_playing_on_) { now_ = out.item; has_now_ = true; }
        if (out.scrobble) {
            queue_.push_back(out.item);
            while (queue_.size() > kMaxQueue) queue_.pop_front();
            dirty_ = true;
        }
    }
    cv_.notify_all();
}

bool LastFm::wait_ms(unsigned ms)
{
    std::unique_lock<std::mutex> lk(mu_);
    return !cv_.wait_for(lk, std::chrono::milliseconds(ms), [this] { return quit_; });
}

LastFm::Reply LastFm::call(std::vector<std::pair<std::string, std::string>> params)
{
    params.emplace_back("api_key", key_);
    // api_sig: md5 of name+value in name order, then the secret. "format" is not signed.
    const std::map<std::string, std::string> sorted(params.begin(), params.end());
    std::string sig, form;
    for (const auto& [k, v] : sorted) {
        sig += k + v;
        form += form_encode(k) + '=' + form_encode(v) + '&';
    }
    form += "api_sig=" + md5_hex(sig + secret_) + "&format=json";
    Reply r;
    json::Json root;
    if (!post(opt_.api_url, form, r.body) || !parse(r.body, root)) return r;
    r.error = int(root.n("error"));
    r.ok = r.error == 0;
    return r;
}

void LastFm::handle_error(const Reply& r, const char* what)
{
    if (r.error == 9) {
        log_("lastfm: %s: the session is no longer valid, signing in again", what);
        session_.clear();
        WritePrivateProfileStringW(L"lastfm", L"session_key", L"", ini_.c_str());
    } else if (r.error == 4 || r.error == 10 || r.error == 13 || r.error == 26) {
        log_("lastfm: %s: error %d, check api_key and api_secret in lastfm.ini. Scrobbling is off.", what, r.error);
        enabled_ = false;
    } else {
        log_("lastfm: %s failed (error %d)", what, r.error);
    }
}

void LastFm::sign_in()
{
    Reply r = call({{"method", "auth.getToken"}});
    json::Json root;
    const std::string token = r.ok && parse(r.body, root) ? root.s("token") : std::string();
    if (token.empty()) {
        handle_error(r, "sign-in");
        wait_ms(60000);
        return;
    }
    const std::string url = "https://www.last.fm/api/auth/?api_key=" + form_encode(key_) + "&token=" + form_encode(token);
    log_("lastfm: allow access in your browser: %s", url.c_str());
    const bool first = !asked_;
    asked_ = true;   // one browser window per game run, never a loop of them
    if (opt_.open_browser && first) ShellExecuteW(nullptr, L"open", widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    // A token lasts 60 minutes. Error 14 = not allowed yet.
    for (unsigned i = 0; i < 120 && enabled_; ++i) {
        if (!wait_ms(opt_.poll_ms)) return;
        {
            // Songs heard meanwhile are kept on disk until the sign-in is done.
            std::unique_lock<std::mutex> lk(mu_);
            const bool save = dirty_;
            lk.unlock();
            if (save) save_queue();
        }
        r = call({{"method", "auth.getSession"}, {"token", token}});
        if (r.ok && parse(r.body, root)) {
            const json::Json* s = root.get("session");
            if (s && !s->s("key").empty()) {
                session_ = s->s("key");
                WritePrivateProfileStringW(L"lastfm", L"session_key", widen(session_).c_str(), ini_.c_str());
                log_("lastfm: signed in as %s", s->s("name").c_str());
                std::lock_guard<std::mutex> lk(mu_);
                has_now_ = false;   // whatever was "now" before the sign-in is old
                return;
            }
        }
        if (r.error && r.error != 14 && r.error != 11 && r.error != 16) {
            handle_error(r, "sign-in");
            break;
        }
    }
    log_("lastfm: not signed in. Restart the game to try again; songs stay queued.");
    gave_up_ = true;
}

void LastFm::send_now_playing(const lfm::Scrobble& s)
{
    std::vector<std::pair<std::string, std::string>> p{
        {"method", "track.updateNowPlaying"}, {"sk", session_}, {"artist", s.artist}, {"track", s.title}};
    if (s.duration > 0) p.emplace_back("duration", std::to_string(s.duration));
    const Reply r = call(std::move(p));
    if (!r.ok) handle_error(r, "now playing");   // never retried (Last.fm's rule)
}

void LastFm::send_queue()
{
    std::vector<lfm::Scrobble> batch;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (size_t i = 0; i < queue_.size() && i < 50; ++i) batch.push_back(queue_[i]);
    }
    if (batch.empty()) return;
    std::vector<std::pair<std::string, std::string>> p{{"method", "track.scrobble"}, {"sk", session_}};
    for (size_t i = 0; i < batch.size(); ++i) {
        const auto& s = batch[i];
        const std::string n = "[" + std::to_string(i) + "]";
        p.emplace_back("artist" + n, s.artist);
        p.emplace_back("track" + n, s.title);
        p.emplace_back("timestamp" + n, std::to_string(s.started));
        if (s.duration > 0) p.emplace_back("duration" + n, std::to_string(s.duration));
        if (s.radio) p.emplace_back("chosenByUser" + n, "0");
    }
    const Reply r = call(std::move(p));
    // Keep them for later: no answer, service trouble (8, 11, 16), rate limit (29), or a new sign-in needed.
    const bool keep = !r.ok && (r.error == 0 || r.error == 8 || r.error == 9 || r.error == 11 || r.error == 16 ||
                                r.error == 29 || r.error == 4 || r.error == 10 || r.error == 13 || r.error == 26);
    if (!r.ok) handle_error(r, "scrobble");
    if (keep) {
        if (r.error != 9) {
            backoff_ms_ = backoff_ms_ ? std::min(backoff_ms_ * 2, 900000u) : 60000u;
            retry_at_ = GetTickCount64() + backoff_ms_;
        }
        return;
    }
    backoff_ms_ = 0;
    retry_at_ = 0;
    if (r.ok)
        for (const auto& s : batch) log_("lastfm: scrobbled %s - %s", s.artist.c_str(), s.title.c_str());
    {
        std::lock_guard<std::mutex> lk(mu_);
        // Only the game tick adds (at the back) and drops the oldest when full, so match by value.
        for (const auto& s : batch)
            if (!queue_.empty() && queue_.front().started == s.started && queue_.front().title == s.title)
                queue_.pop_front();
        dirty_ = true;
    }
}

void LastFm::save_queue()
{
    std::string text;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& s : queue_) text += lfm::to_line(s);
        dirty_ = false;
    }
    const std::wstring tmp = queue_file_ + L".tmp";
    const HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD n = 0;
    const bool ok = WriteFile(h, text.data(), (DWORD)text.size(), &n, nullptr) && n == text.size();
    CloseHandle(h);
    if (ok) MoveFileExW(tmp.c_str(), queue_file_.c_str(), MOVEFILE_REPLACE_EXISTING);
}

void LastFm::load_queue()
{
    const HANDLE h = CreateFileW(queue_file_.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    std::string text;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(h, buf, sizeof buf, &got, nullptr) && got && text.size() < (1u << 20)) text.append(buf, got);
    CloseHandle(h);
    std::deque<lfm::Scrobble> old;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        lfm::Scrobble s;
        if (lfm::from_line(text.substr(at, end - at), s)) old.push_back(std::move(s));
        at = end + 1;
    }
    std::lock_guard<std::mutex> lk(mu_);
    queue_.insert(queue_.begin(), old.begin(), old.end());   // older plays go first
    while (queue_.size() > kMaxQueue) queue_.pop_front();
}

void LastFm::worker()
{
    load_queue();
    while (enabled_) {
        if (session_.empty() && !gave_up_) sign_in();
        std::unique_lock<std::mutex> lk(mu_);
        if (quit_) break;
        const bool due = !queue_.empty() && !session_.empty() && GetTickCount64() >= retry_at_;
        if (!has_now_ && !dirty_ && !due) {
            cv_.wait_for(lk, std::chrono::seconds(5));
            continue;
        }
        const bool announce = has_now_;
        const lfm::Scrobble now = now_;
        const bool save = dirty_;
        has_now_ = false;
        lk.unlock();
        if (save) save_queue();   // on disk before the network, in case the game is closed
        if (!enabled_ || session_.empty()) continue;
        if (announce) send_now_playing(now);
        if (due && !session_.empty() && enabled_) send_queue();
    }
    bool save;
    {
        std::lock_guard<std::mutex> lk(mu_);
        save = dirty_;
    }
    if (save) save_queue();
}

} // namespace fm

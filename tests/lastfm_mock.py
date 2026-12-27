"""Runs the Last.fm test program against a local stand-in that checks every signature."""
import hashlib, http.server, json, os, subprocess, sys, tempfile, threading, urllib.parse

exe = sys.argv[1]
runner = sys.argv[2:]                      # e.g. wine
SECRET = "s3cret"
seen, script = [], {}


class Handler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"])).decode()
        p = dict(urllib.parse.parse_qsl(body, keep_blank_values=True))
        sig = "".join(k + p[k] for k in sorted(p) if k not in ("api_sig", "format")) + SECRET
        good = hashlib.md5(sig.encode()).hexdigest() == p.get("api_sig")
        method = p["method"]
        seen.append((method, p, good))
        if script.get(method):
            code, reply = 403, {"error": script[method].pop(0), "message": "scripted"}
        else:
            code, reply = 200, {"auth.getToken": {"token": "tok"},
                                "auth.getSession": {"session": {"name": "tester", "key": "SK"}}}.get(method, {})
        data = json.dumps(reply).encode()
        self.send_response(code)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *a):
        pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
url = "http://127.0.0.1:%d/2.0/" % server.server_port
failed = []


def check(ok, what):
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failed.append(what)


with tempfile.TemporaryDirectory() as d:
    ini, queue = os.path.join(d, "lastfm.ini"), os.path.join(d, "lastfm-queue.txt")
    where = ("Z:" + d.replace("/", "\\")) if runner else d

    def run(secs):
        del seen[:]
        r = subprocess.run(runner + [exe, url, where, str(secs)], timeout=120)
        check(r.returncode == 0, "test program exit code")
        check(all(g for _, _, g in seen), "signatures")
        return [m for m, _, _ in seen]

    def read(path):
        return open(path, encoding="utf-8").read() if os.path.exists(path) else ""

    with open(ini, "w", newline="") as f:
        f.write("[lastfm]\r\napi_key=k\r\napi_secret=%s\r\nsession_key=\r\n" % SECRET)

    print("-- sign in, now playing, scrobble (service down)")
    script.update({"auth.getSession": [14], "track.scrobble": [11]})
    m = run(18)
    check(m.count("auth.getSession") == 2, "waits until access is allowed")
    check("session_key=SK" in read(ini), "session saved")
    check(m.count("track.updateNowPlaying") == 1, "one now playing")
    check(m.count("track.scrobble") == 1, "one scrobble attempt, then backs off")
    check("Test = Song+1" in read(queue), "failed scrobble kept on disk")

    print("-- next start: queued play is sent, expired session signs in again")
    script.update({"track.scrobble": [9]})
    m = run(2)
    sent = [p for x, p, _ in seen if x == "track.scrobble"]
    check(len(sent) == 2 and "auth.getToken" in m, "signed in again and resent")
    check(bool(sent) and sent[-1].get("artist[0]") == "Bj\u00f6rk & Co", "UTF-8 and symbols intact")
    check(read(queue) == "", "queue emptied")

    print("-- wrong key")
    os.remove(ini)
    with open(ini, "w", newline="") as f:
        f.write("[lastfm]\r\napi_key=bad\r\napi_secret=%s\r\n" % SECRET)
    script.update({"auth.getToken": [10]})
    m = run(2)
    check(m == ["auth.getToken"], "stops after a rejected key")

server.shutdown()
print("%d FAILED" % len(failed) if failed else "all passed")
sys.exit(1 if failed else 0)

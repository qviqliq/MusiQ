#!/bin/bash
# test.sh for Windows, from Git Bash with Blood and clang on the PATH: runs `Soloist` against a pretended one, every scene
# beside the others. Every line must say ok. No sound, no Spotify, no real key. With REAL=soloist_release_windows_x86_64.zip
# Spotify's own one is unpacked too, checked and given a made-up key; it is not started. Lists from a row (`row`) are not
# tried here. Each scene has a made-up key of
# its own in %LOCALAPPDATA%\MusiQ\keys, "Blood_music_test_at-.."; they are removed at the end.
here=$(cd "$(dirname "$0")" && pwd); W=$(cygpath -m "${W:-$(mktemp -d)}"); cd "$here/../.." || exit 1
mkdir -p "$W/new" "$W/old" "$W/web"; now=$(date +%s)
cc() { clang -w -O1 "$@" soloist/fake/soloist.c -lws2_32 -lbcrypt; }
cc -o "$W/new/soloist.exe" & cc -DBUILD=$((now - 80 * 86400))LL -o "$W/old/soloist.exe" &
blood build solo_fake_cli.main -o "$W/solofake.exe" > "$W/build" 2>&1 || { cat "$W/build"; exit 1; }; wait
cd "$W" || exit 1
cat > web.py <<'P'
import http.server, sys, time, zipfile
def pack(name, files):
    with zipfile.ZipFile(name, "w") as z:
        for n, b in files: z.writestr(n, b)
rest = [("CHANGELOG.md", b""), ("THIRD_PARTY_LICENSES.txt", b"")]
exe = open("new/soloist.exe", "rb").read()
pack("web/good", [("soloist.exe", exe)] + rest)
pack("web/evil", [("soloist.exe", b"nothing"), ("../../evil.txt", b"x")] + rest)
open("web/none", "wb").write(b"no archive")
def serve(what):
    class H(http.server.BaseHTTPRequestHandler):
        def log_message(*a): pass
        def do_GET(s):
            if what == "off": s.send_error(503); return
            b = open("web/" + what, "rb").read(); s.send_response(200); s.send_header("Content-Length", str(len(b))); s.end_headers()
            try:
              for i in range(0, len(b), 4000): s.wfile.write(b[i:i + 4000]); s.wfile.flush(); time.sleep(0.01)
            except OSError: pass
    return http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
import threading
all = {w: serve(w) for w in ("good", "evil", "none", "off")}
for h in all.values(): threading.Thread(target=h.serve_forever, daemon=True).start()
open("ports", "w").write("".join(f"{w} {h.server_port}\n" for w, h in all.items()))
time.sleep(150)
P
rm -f ports; py -I web.py & web=$!; trap 'kill $web 2>/dev/null; rm -f "$LOCALAPPDATA"/MusiQ/keys/Blood_music_test_at-*' EXIT
for i in $(seq 100); do [ -s ports ] && break; sleep 0.05; done; port() { awk -v w=$1 '$1 == w { print $2 }' ports; }
runs() { powershell -NoProfile -Command "(Get-Process soloist -ErrorAction SilentlyContinue | Where-Object { \$_.Path -like '$(cygpath -w "$1")\\*' }).Id"; }
# scene FOLDER NAME MANNER have|paired|- [BUILD] [SERVER] [ANSWER]
scene() {
  local at=$W/at-$1 out; rm -rf "$at"; mkdir -p "$at"
  if [ "$4" != - ]; then mkdir -p "$at/s/program" "$at/s/data"; cp "${5:-new}/soloist.exe" "$at/s/program/"; [ "$4" = paired ] && touch "$at/s/data/paired"; fi
  out=$(SOLO=$3 NOTES=$NOTES timeout 70 ./solofake.exe "$2" "$at" "$(port "${6:-good}")" 2>&1; echo "exit $?")
  case "$out" in *"${7:-good}"*) echo "ok    $1";; *) echo "BAD   $1: $out";; esac
  [ -n "$(runs "$at")" ] && echo "BAD   $1: it still runs"
}
{
scene key key "" - & scene download download "" - & scene play play "" paired & scene crash crash "" paired &
scene broken broken broken paired & scene badkey badkey badkey paired & scene passing passing passing paired & scene denied denied denied paired &
scene expired expired expired paired & scene rest rest "" paired & scene renew renew "" paired old &
scene offline offline "" - new off "HTTP 503" & scene evil unsigned "" - new evil NotSpotifys & scene none unsigned "" - new none NotSpotifys &
if [ -n "$REAL" ]; then { rm -rf at-real; mkdir -p at-real; cp "$REAL" at-real/real.zip; out=$(./solofake.exe real "$W/at-real" 0 2>&1; echo "exit $?"); case "$out" in *good*) echo "ok    Spotify's own";; *) echo "BAD   Spotify's own: $out";; esac; } & fi
wait $(jobs -p | grep -v "^$web$")
# Killed outright, we take it along.
at=$W/at-hold; rm -rf "$at"; mkdir -p "$at/s/program" "$at/s/data"; cp new/soloist.exe "$at/s/program/"; touch "$at/s/data/paired"
./solofake.exe hold "$at" 1 > pid 2>&1 & us=$!; for i in $(seq 200); do [ -s pid ] && break; sleep 0.05; done
[ -n "$(runs "$at")" ] || echo "BAD   hold: $(cat pid)"; kill -9 $us; wait $us 2>/dev/null; sleep 0.5
[ -n "$(runs "$at")" ] && echo "BAD   it outlives us" || echo "ok    ends with us, however we end"
} 2>&1 | tee result; [ -e "$W/../evil.txt" ] && echo "BAD   it unpacked beside its folder" >> result
! grep -q BAD result

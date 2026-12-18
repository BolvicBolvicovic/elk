#!/bin/sh
# Cross-compiles elk for Windows (MinGW-w64), runs the unit tests under Wine (COM ports
# included, through Wine links to a PTY pair) and checks elk.exe against Linux clients. CI and humans run the same script, on any host (or container)
# that has x86_64-w64-mingw32-gcc, make, wine, python3 and a native C compiler (the native
# elk is the --health client). Run from anywhere; it works in the repository root.
#
#   PYMODBUS=1 tools/win32_check.sh    also runs examples/interop/pymodbus_interop.py against
#                                      elk.exe (needs python3-venv and network access for pip)
#
# Variables: WINE (default: wine, else wine64), MAKE_JOBS (default nproc), WIN_MAKE_ARGS (extra make arguments).
set -eu

cd "$(dirname "$0")/.."
root=$(pwd)
# Debian ships /usr/bin/wine, Ubuntu's wine64 only /usr/lib/wine/wine64 (plus a wine launcher).
if [ -z "${WINE:-}" ]; then
	for candidate in wine wine64 /usr/lib/wine/wine64; do
		command -v "$candidate" >/dev/null 2>&1 && { WINE=$candidate; break; }
	done
fi
WINE=${WINE:-wine}
jobs=${MAKE_JOBS:-$(nproc 2>/dev/null || echo 4)}
export WINEDEBUG=${WINEDEBUG:--all}
export WINEARCH=win64
export XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-/tmp}

for tool in x86_64-w64-mingw32-gcc make python3 "$WINE"; do
	command -v "$tool" >/dev/null 2>&1 || { echo "win32_check: $tool not found" >&2; exit 1; }
done

tmp=$(mktemp -d "${TMPDIR:-/tmp}/win32_check.XXXXXX")
export WINEPREFIX=$tmp/prefix
elk_pid=''
pair_pid=''
stop_server() {
	if [ -n "$elk_pid" ]; then
		kill -INT "$elk_pid" 2>/dev/null || true
		wait "$elk_pid" 2>/dev/null || true
		elk_pid=''
	fi
}
cleanup() {
	stop_server
	[ -z "$pair_pid" ] || kill "$pair_pid" 2>/dev/null || true
	wineserver -k >/dev/null 2>&1 || true
	rm -rf "$tmp"
}
trap cleanup EXIT HUP INT TERM

step() { printf '\n== %s\n' "$*"; }
fail() { printf 'win32_check: FAIL: %s\n' "$*" >&2; exit 1; }

free_port() {
	python3 -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])'
}

# --- build -----------------------------------------------------------------------------------
step "build elk.exe, elk.dll and the test binary (PLATFORM=win32 WITH_TLS=0)"
# shellcheck disable=SC2086
make -j"$jobs" PLATFORM=win32 WITH_TLS=0 ${WIN_MAKE_ARGS:-} all lib elk-tests.exe
[ -f elk.exe ] && [ -f elk.dll ] && [ -f libelk.dll.a ] || fail "missing build output"

# The native binary is only a client here (--health); build it without TLS like the Windows one.
step "build the native elk (health client)"
make -j"$jobs" WITH_TLS=0 elk >/dev/null
native=$root/elk

step "prepare the Wine prefix"
"$WINE" wineboot --init >/dev/null 2>&1 || true

# --- unit tests --------------------------------------------------------------------------------
step "unit tests under Wine"
WINE=$WINE make PLATFORM=win32 WITH_TLS=0 tests

# --- integration -------------------------------------------------------------------------------
# Starts elk.exe on one mode and waits until the native --health sees it.
start_server() {
	mode=$1
	port=$2
	cfg=$tmp/$mode.scm
	case $mode in
	tcp) forms="" ;;
	udp) forms="(link udp)" ;;
	rtu-tcp) forms="(modbus rtu)" ;;
	ascii-tcp) forms="(modbus ascii)" ;;
	rtu-udp) forms="(link udp) (modbus rtu)" ;;
	ascii-udp) forms="(link udp) (modbus ascii)" ;;
	*) forms="" ;;
	esac
	cat >"$cfg" <<EOF
(endpoint "ep" $forms (port $port) (http (port $3)))
(device "win32-check" (id (modbus 1)) (point "proc" (id (modbus (holding 0))) (static 42)))
EOF
	"$WINE" ./elk.exe "$cfg" >"$tmp/$mode.log" 2>&1 &
	elk_pid=$!
	n=0
	until "$native" --health --timeout-ms 500 "$cfg" >/dev/null 2>&1; do
		n=$((n + 1))
		if [ "$n" -gt 40 ] || ! kill -0 "$elk_pid" 2>/dev/null; then
			cat "$tmp/$mode.log" >&2
			fail "$mode: elk.exe did not become healthy"
		fi
		sleep 0.25
	done
}

stop_checked() {
	pid=$elk_pid
	kill -INT "$pid"
	elk_pid=''
	wait "$pid" || { cat "$tmp/$1.log" >&2; fail "$1: elk.exe exited with status $? after SIGINT"; }
	grep -q 'stopped' "$tmp/$1.log" || { cat "$tmp/$1.log" >&2; fail "$1: no clean stop in the log"; }
}

for mode in tcp udp rtu-tcp rtu-udp ascii-tcp ascii-udp; do
	step "elk.exe in $mode mode: native --health, Windows --health, clean stop"
	port=$(free_port)
	http=$(free_port)
	start_server "$mode" "$port" "$http"
	"$native" --health "$tmp/$mode.scm" || fail "$mode: native --health"
	"$WINE" ./elk.exe --health "$tmp/$mode.scm" || fail "$mode: elk.exe --health"
	if [ "$mode" = tcp ]; then
		out=$(python3 tools/modbus_probe.py --port "$port" holding 0 1) || fail "tcp: modbus_probe"
		case "$out" in *42*) ;; *) fail "tcp: modbus_probe read '$out', expected 42" ;; esac
		python3 - "$http" <<'PY' || fail "tcp: HTTP endpoint"
import sys, urllib.request
base = "http://127.0.0.1:%s" % sys.argv[1]
assert urllib.request.urlopen(base + "/healthz").read() == b"ok\n"
assert b"elk_requests_total" in urllib.request.urlopen(base + "/metrics").read()
PY
	fi
	if [ "$mode" = udp ]; then
		# An oversized datagram is dropped (WSAEMSGSIZE on Windows) and the server keeps serving.
		python3 - "$port" <<'PY' || fail "udp: oversized datagram"
import socket, sys
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.sendto(b"\x00" * 600, ("127.0.0.1", int(sys.argv[1])))
PY
		"$native" --health "$tmp/$mode.scm" || fail "udp: unhealthy after an oversized datagram"
	fi
	stop_checked "$mode"
done

# The same stop through SIGTERM (what a service manager or docker stop sends): Wine ends the process.
step "SIGTERM ends elk.exe"
port=$(free_port)
start_server tcp "$port" "$(free_port)"
kill -TERM "$elk_pid"
n=0
while kill -0 "$elk_pid" 2>/dev/null; do
	n=$((n + 1))
	[ "$n" -le 40 ] || fail "elk.exe ignored SIGTERM"
	sleep 0.25
done
wait "$elk_pid" 2>/dev/null || true
elk_pid=''

step "unsupported modes fail with a clear message"
printf '(endpoint "ep" (link pty) (modbus rtu))\n(device "p" (id (modbus 1)) (point "p0" (id (modbus (holding 0))) (static 1)))\n' >"$tmp/pty.scm"
if "$WINE" ./elk.exe "$tmp/pty.scm" >"$tmp/pty.log" 2>&1; then fail "rtu-pty started on Windows"; fi
grep -q 'not available on Windows' "$tmp/pty.log" || { cat "$tmp/pty.log" >&2; fail "rtu-pty: unclear message"; }

step "COM ports: RTU and ASCII between COM5 and COM6 (Wine links to a bridged PTY pair)"
python3 tools/serial_pair.py --wine-prefix "$WINEPREFIX" --com 5,6 >"$tmp/pair.txt" </dev/null &
pair_pid=$!
for _ in 1 2 3 4 5 6 7 8 9 10; do [ -s "$tmp/pair.txt" ] && break; sleep 0.2; done
[ -s "$tmp/pair.txt" ] || fail "serial_pair.py did not start"
ELK_TEST_SERIAL_PAIR=COM5,COM6 "$WINE" ./elk-tests.exe -s tests/serial_pair.c ||
	fail "serial_pair suite over COM5/COM6"
kill "$pair_pid" 2>/dev/null || true
wait "$pair_pid" 2>/dev/null || true
pair_pid=''

# --- interop -----------------------------------------------------------------------------------
if [ -n "${PYMODBUS:-}" ]; then
	step "pymodbus interop against elk.exe"
	python3 -m venv "$tmp/venv"
	"$tmp/venv/bin/pip" install --quiet 'pymodbus==3.8.6'
	cat >"$tmp/elk-wine" <<EOF
#!/bin/sh
exec "$WINE" "$root/elk.exe" "\$@"
EOF
	chmod +x "$tmp/elk-wine"
	ELK_START_DELAY=3 ELK_BIN=$tmp/elk-wine "$tmp/venv/bin/python" examples/interop/pymodbus_interop.py \
		tcp udp rtu-tcp rtu-udp ascii-tcp ascii-udp
fi

step "win32_check: all checks passed"

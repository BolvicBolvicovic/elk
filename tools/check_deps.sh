#!/bin/sh
set -eu

# Enforce documented dependency direction:
#   endpoint -> proto -> net; proto -> modbus -> device -> util -> os (the Modbus protocol adapters:
#           mbap/rtu/ascii adapters, which know no link, the tcp/rtu/ascii/udp servers that join them to a
#           medium of net/, rtu_framer, proto_common)
#   net -> util -> os (media, pools, TLS, observability; net must not include proto/, modbus/ or device/)
#   net -> webui (a static page; webui includes only util and os)
#   config -> device -> util
#   endpoint -> proto, net; config -> endpoint (endpoint.h only)
#   mqtt -> net, device (the MQTT publisher adapter on a net_tcp_out medium; the broker adapter and server on a
#           net_tcp_stream medium: the adapter includes only net/net_proto.h and net/net_obs.h of net/)
#   client -> modbus, util, net/net_tls.h (a master over the wire; it knows no endpoint, device or other net header;
#           client_link knows no modbus, client_framing knows no os or net: the client joins them)
#   tui -> device, util, os (the live register TUI; api -> tui)
#   decode -> modbus, util (a frame decoder; no device state, endpoint or net)
#   api -> client, config, decode, device, modbus, net, proto, endpoint, tui, util
#   main.c -> elk.h only (the binary is a pure client of the public API)
#   wasm -> elk.h, device, endpoint, os (the browser playground runtime, built by `make wasm`;
#           device and endpoint only for their name tables)
# endpoint/ never uses config/, and config/ may use only endpoint.h from endpoint/ (the transport
# enum and the limits; endpoint.h includes net/ headers itself, so config sees them transitively,
# but this check looks at direct includes only), so WITH_CONFIG=0 leaves out config/ and nothing
# else changes: the api turns the config's elk_endpoint_t into endpoint options itself.
#
# os/ is the bottom layer and the only place in src/ that may include OS headers (see
# check_os_headers); every layer may include os/, and os/ includes no other module.
#
# Any internal module include not explicitly allowed is rejected.
# net->util and modbus->util are allowed as existing practical edges;
# net->modbus/device/config/proto and modbus->config remain forbidden.

check_layer() {
	root=$1
	layer=$2
	allowed=$3
	dir=$root/src/$layer
	[ -d "$dir" ] || return 0

	bad=$(grep -rnE \
		'^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]((\.\./)*(net|proto|modbus|device|config|endpoint|api|client|decode|util|os|webui|tui)/[^">]+)[">]' \
		"$dir" 2>/dev/null || true)
	[ -n "$bad" ] || return 0

	fail=0
	old_ifs=$IFS
	IFS='
'
	for line in $bad; do
		IFS=$old_ifs
		[ -n "$line" ] || continue
		include=$(printf '%s\n' "$line" | sed -nE \
			's!.*#[[:space:]]*include[[:space:]]*[<"](((\.\./)*(net|proto|modbus|device|config|endpoint|api|client|decode|util|os|webui|tui)/[^">]+))[">].*!\1!p')
		target=$(printf '%s\n' "$include" | sed -E 's!^(\.\./)*!!; s!/.*!!')
		case " $allowed " in
		*" $target "*) ;;
		*)
			printf 'Forbidden dependency includes found (%s -> %s):\n' \
				"$layer" "$target" >&2
			printf '%s\n' "$line" >&2
			fail=1
			;;
		esac
	done
	IFS=$old_ifs
	[ "$fail" -eq 0 ] || exit 1
}

check_file_forbidden_include() {
	file=$1
	pattern=$2
	reason=$3
	[ -f "$file" ] || return 0
	bad=$(grep -nE "$pattern" "$file" 2>/dev/null || true)
	[ -n "$bad" ] || return 0
	printf 'Forbidden dependency include found (%s):\n' "$reason" >&2
	printf '%s:%s\n' "$file" "$bad" >&2
	exit 1
}

check_dir_forbidden_include() {
	dir=$1
	pattern=$2
	reason=$3
	exclude=${4:-}
	[ -d "$dir" ] || return 0
	bad=$(grep -rnE ${exclude:+--exclude="$exclude"} "$pattern" "$dir" 2>/dev/null || true)
	[ -n "$bad" ] || return 0
	printf 'Forbidden dependency include found (%s):\n' "$reason" >&2
	printf '%s\n' "$bad" >&2
	exit 1
}

check_extra_rules() {
	root=$1
	# A framing adapter (proto/*_adapter.*, mqtt/*_adapter.*) knows no link: of net/ it includes only
	# net_proto.h (the medium interface) and net_obs.h; a server file (rtu_server.c, broker_server.c, ...)
	# is what joins it to a medium.
	bad=$(grep -nE '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]((\.\./)*)net/' "$root"/src/proto/*_adapter.[ch] "$root"/src/mqtt/*_adapter.[ch] 2>/dev/null |
		grep -vE 'net/net_(proto|obs)\.h' || true)
	if [ -n "$bad" ]; then
		printf 'Forbidden dependency include found (a proto/*_adapter or mqtt/*_adapter file may include only net/net_proto.h and net/net_obs.h from net/):\n' >&2
		printf '%s\n' "$bad" >&2
		exit 1
	fi
	# Tests drive the library through include/ and tests/tests_utils; tests/tests_utils/test_internal.c is the
	# one file that reaches into a context (api/elk_internal.h), and offers the tests what they need of it.
	bad=$(grep -lE '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]((\.\./)*)api/elk_internal\.h' \
		"$root"/tests/*.c "$root"/tests/*/*.[ch] 2>/dev/null |
		grep -vE '/tests/tests_utils/test_internal\.c$' || true)
	if [ -n "$bad" ]; then
		printf 'Forbidden dependency include found (of the tests only tests_utils/test_internal.c may include api/elk_internal.h):\n' >&2
		printf '%s\n' "$bad" >&2
		exit 1
	fi
	# The (link, framing) enum is internal: a test says TS_* (test_support.h), which is made of the public
	# elk_link_t and elk_framing_t. Only the test of the endpoint module takes transport_t.
	bad=$(grep -nE '\b(XPORT_[A-Z_]+|transport_t)\b|^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]((\.\./)*)util/transport\.h' \
		"$root"/tests/*.c "$root"/tests/tests_utils/*.[ch] /dev/null 2>/dev/null |
		grep -v '/tests/endpoint_facade\.c:' || true)
	if [ -n "$bad" ]; then
		printf 'Forbidden dependency include found (a test uses TS_* and ts_transport_t, not the internal transport_t):\n' >&2
		printf '%s\n' "$bad" >&2
		exit 1
	fi
	# The client link carries bytes and knows no framing: it includes nothing of modbus/ or mqtt wire.
	bad=$(grep -nE '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]((\.\./)*)(modbus|net|util/mqtt_wire)' \
		"$root"/src/client/client_link.[ch] 2>/dev/null |
		grep -v 'net/net_tls\.h' || true)
	if [ -n "$bad" ]; then
		printf 'Forbidden dependency include found (client/client_link.* knows no framing: no modbus/ or mqtt_wire):\n' >&2
		printf '%s\n' "$bad" >&2
		exit 1
	fi
	# The client framing is pure buffers: it includes nothing of os/ or net/.
	bad=$(grep -nE '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]((\.\./)*)(os|net)/' \
		"$root"/src/client/client_framing.[ch] 2>/dev/null || true)
	if [ -n "$bad" ]; then
		printf 'Forbidden dependency include found (client/client_framing.* knows no link: no os/ or net/):\n' >&2
		printf '%s\n' "$bad" >&2
		exit 1
	fi
	# config/ takes only endpoint.h from endpoint/.
	bad=$(grep -rnE '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]((\.\./)*)endpoint/' "$root/src/config" 2>/dev/null |
		grep -v 'endpoint/endpoint\.h' || true)
	if [ -n "$bad" ]; then
		printf 'Forbidden dependency include found (config/ may include only endpoint.h from endpoint/):\n' >&2
		printf '%s\n' "$bad" >&2
		exit 1
	fi
	# The client talks TLS through net_tls (and nothing else of net/).
	bad=$(grep -rnE '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]((\.\./)*)net/' "$root/src/client" 2>/dev/null |
		grep -v 'net/net_tls\.h' || true)
	if [ -n "$bad" ]; then
		printf 'Forbidden dependency include found (client/ may include only net/net_tls.h from net/):\n' >&2
		printf '%s\n' "$bad" >&2
		exit 1
	fi
}

# Headers that belong to the OS: only src/os/ may include them (ISO C headers such as stdio.h,
# string.h, stdint.h, math.h and time.h stay allowed everywhere; errno.h is not, errors are
# classified by os_error.h).
OS_HEADERS='poll|errno|signal|fcntl|unistd|pty|termios|netdb|strings|sched|pthread|dirent|dlfcn|sys/[a-z_]+|netinet/[a-z_]+|arpa/[a-z_]+|net/[a-z_]+'

check_os_headers() {
	root=$1
	[ -d "$root/src" ] || return 0
	bad=$(grep -rnE --exclude-dir=os \
		"^[[:space:]]*#[[:space:]]*include[[:space:]]*<($OS_HEADERS)\\.h>" "$root/src" 2>/dev/null || true)
	[ -n "$bad" ] || return 0
	printf 'Forbidden OS header include found (only src/os/ may include OS headers):\n' >&2
	printf '%s\n' "$bad" >&2
	exit 1
}

check_main() {
	root=$1
	file=$root/src/main.c
	[ -f "$file" ] || return 0
	bad=$(grep -nE '^[[:space:]]*#[[:space:]]*include[[:space:]]*"' "$file" 2>/dev/null |
		grep -vE '#[[:space:]]*include[[:space:]]*"elk\.h"' || true)
	[ -n "$bad" ] || return 0
	printf 'Forbidden dependency include found (main.c may include only "elk.h"):\n' >&2
	printf '%s:%s\n' "$file" "$bad" >&2
	exit 1
}

check_tree() {
	root=$1
	check_layer "$root" proto  "proto net modbus device util os"
	check_layer "$root" mqtt   "mqtt net device util os"
	check_layer "$root" net    "net util os webui"
	check_layer "$root" webui  "webui util os"
	check_layer "$root" modbus "modbus device util os"
	check_layer "$root" device "device util os"
	check_layer "$root" config "config device endpoint util os"
	check_layer "$root" endpoint "endpoint mqtt proto net modbus device util os"
	check_layer "$root" client "client modbus net util os"
	check_layer "$root" tui   "tui device util os"
	check_layer "$root" decode "decode modbus util os"
	check_layer "$root" api    "api client config decode device modbus mqtt net proto endpoint tui util os"
	check_layer "$root" util   "util os"
	check_layer "$root" os     "os"
	check_layer "$root" wasm   "wasm device endpoint os"
	check_extra_rules "$root"
	check_os_headers "$root"
	check_main "$root"
}

self_test() {
	tmp=$(mktemp -d)
	trap 'rm -rf "$tmp"' EXIT HUP INT TERM

	clean=$tmp/clean
	mkdir -p "$clean/src/config" "$clean/src/device" "$clean/src/endpoint" "$clean/src/api" \
		 "$clean/src/modbus" "$clean/src/net" "$clean/src/proto" "$clean/src/util" "$clean/src/os"
	printf '#include "endpoint/endpoint.h"\n' >"$clean/src/config/ok-endpoint.c"
	printf '#include "proto/proto_common.h"\n' >"$clean/src/endpoint/ok.c"
	printf '#include "endpoint/endpoint.h"\n#include "config/config.h"\n' >"$clean/src/api/ok.c"
	printf '#include "device/device.h"\n' >"$clean/src/config/ok.c"
	printf '#include "util/log.h"\n'       >"$clean/src/config/ok-util.c"
	printf '#include "util/log.h"\n'       >"$clean/src/device/ok.c"
	printf '#include "device/device.h"\n'  >"$clean/src/modbus/ok.c"
	printf '#include "util/log.h"\n'       >"$clean/src/modbus/ok-util.c"
	printf '#include "os/os_wait.h"\n'     >"$clean/src/net/ok.c"
	printf '#include "util/log.h"\n'       >"$clean/src/net/ok-util.c"
	mkdir -p "$clean/src/webui"
	printf '#include "webui/webui.h"\n'    >"$clean/src/net/ok-webui.c"
	printf '#include "vlib/c_types.h"\n'   >"$clean/src/webui/ok.c"
	printf '#include "util/rng.h"\n'       >"$clean/src/util/ok.c"
	printf '#include "proto/rtu_framer.h"\n' >"$clean/src/api/ok-net.c"
	mkdir -p "$clean/src/client"
	printf '#include "modbus/mbap.h"\n#include "os/os_wait.h"\n#include "util/log.h"\n' >"$clean/src/client/ok.c"
	printf '#include "net/net_tls.h"\n' >>"$clean/src/client/ok.c"
	printf '#include "client/client.h"\n' >>"$clean/src/api/ok-net.c"
	printf '#include "elk.h"\n#include <stdio.h>\n' >"$clean/src/main.c"
	printf '#include "os/os_socket.h"\n#include <poll.h>\n' >"$clean/src/os/ok.c" 2>/dev/null || true
	check_tree "$clean"

	expect_fail() {
		name=$1
		dir=$2
		include=$3

		mkdir -p "$tmp/$name/src/$dir"
		printf '#include "%s"\n' "$include" >"$tmp/$name/src/$dir/bad.c"
		if ( check_tree "$tmp/$name" ) >/dev/null 2>&1; then
			printf 'check_deps.sh self-test: %s did not fail\n' "$name" >&2
			exit 1
		fi
	}

	# Issue 36 acceptance fixtures.
	expect_fail client-net      client "net/net_bind.h"
	expect_fail net-device      net    "device/device.h"
	expect_fail net-modbus      net    "modbus/pdu.h"
	expect_fail modbus-config   modbus "config/config.h"

	expect_fail config-net      config "net/net_bind.h"
	expect_fail config-modbus   config "modbus/pdu.h"
	expect_fail device-config   device "config/config.h"
	expect_fail device-modbus   device "modbus/pdu.h"
	expect_fail device-net      device "net/net_bind.h"
	expect_fail modbus-net      modbus "net/net_bind.h"
	expect_fail net-config      net    "config/config.h"
	expect_fail util-device     util   "device/device.h"
	expect_fail util-net        util   "net/net_bind.h"
	expect_fail util-modbus     util   "modbus/pdu.h"
	expect_fail util-config     util   "config/config.h"
	expect_fail util-relative   util   "../modbus/rtu.h"

	expect_fail webui-net       webui  "net/net_obs.h"
	expect_fail webui-modbus    webui  "modbus/pdu.h"
	expect_fail webui-device    webui  "device/device.h"
	expect_fail webui-config    webui  "config/config.h"
	expect_fail webui-endpoint    webui  "endpoint/endpoint.h"
	expect_fail webui-api       webui  "api/x.h"
	expect_fail util-webui      util   "webui/webui.h"
	expect_fail device-webui    device "webui/webui.h"
	expect_fail net-endpoint      net    "endpoint/endpoint.h"
	expect_fail device-api      device "api/x.h"
	expect_fail config-endpoint   config "endpoint/endpoint_x.h"
	expect_fail endpoint-config endpoint "config/config.h"
	expect_fail client-net      client "net/net_bind.h"
	expect_fail client-device   client "device/device.h"
	expect_fail client-endpoint   client "endpoint/endpoint.h"
	expect_fail client-api      client "api/x.h"
	expect_fail net-client      net    "client/client.h"
	expect_fail endpoint-client endpoint "client/client.h"

	for hdr in poll.h errno.h signal.h unistd.h sys/socket.h termios.h arpa/inet.h; do
		mkdir -p "$tmp/oshdr/src/device"
		printf '#include <%s>\n' "$hdr" >"$tmp/oshdr/src/device/bad.c"
		if ( check_tree "$tmp/oshdr" ) >/dev/null 2>&1; then
			printf 'check_deps.sh self-test: <%s> outside os/ did not fail\n' "$hdr" >&2
			exit 1
		fi
	done
	expect_fail os-util         os     "util/log.h"
	expect_fail tui-net        tui   "net/net_bind.h"
	expect_fail tui-endpoint     tui   "endpoint/endpoint.h"
	expect_fail tui-api        tui   "api/x.h"
	expect_fail device-tui     device "tui/tui.h"
	expect_fail net-tui        net    "tui/tui.h"
	expect_fail decode-net      decode "net/net_bind.h"
	expect_fail decode-config   decode "config/config.h"
	expect_fail decode-api      decode "api/x.h"
	expect_fail modbus-decode   modbus "decode/decode.h"
	expect_fail net-decode      net    "decode/decode.h"
	expect_fail net-proto       net    "proto/proto_common.h"
	expect_fail proto-config    proto  "config/config.h"
	expect_fail proto-endpoint    proto  "endpoint/endpoint.h"
	expect_fail proto-api       proto  "api/x.h"
	expect_fail modbus-proto    modbus "proto/proto_common.h"
	expect_fail device-proto    device "proto/proto_common.h"
	expect_fail client-proto    client "proto/proto_common.h"

	mkdir -p "$tmp/main-internal/src"
	printf '#include "elk.h"\n#include "util/log.h"\n' >"$tmp/main-internal/src/main.c"
	if ( check_tree "$tmp/main-internal" ) >/dev/null 2>&1; then
		printf 'check_deps.sh self-test: main-internal did not fail\n' >&2
		exit 1
	fi

	# The client link must not know a framing, the client framing must not know a link.
	mkdir -p "$tmp/link-framing/src/client"
	printf '#include "modbus/mbap.h"\n' >"$tmp/link-framing/src/client/client_link.c"
	if ( check_tree "$tmp/link-framing" ) >/dev/null 2>&1; then
		printf 'self-test failed: client_link including modbus/ was accepted\n' >&2
		exit 1
	fi
	mkdir -p "$tmp/framing-link/src/client"
	printf '#include "os/os_socket.h"\n' >"$tmp/framing-link/src/client/client_framing.c"
	if ( check_tree "$tmp/framing-link" ) >/dev/null 2>&1; then
		printf 'self-test failed: client_framing including os/ was accepted\n' >&2
		exit 1
	fi
	# A framing adapter must not name a medium.
	mkdir -p "$tmp/adapter-medium/src/proto"
	printf '#include "net/net_tcp_stream.h"\n' >"$tmp/adapter-medium/src/proto/rtu_adapter.c"
	if ( check_tree "$tmp/adapter-medium" ) >/dev/null 2>&1; then
		printf 'check_deps.sh self-test: adapter-medium did not fail\n' >&2
		exit 1
	fi
	# The same for the adapter of the MQTT broker.
	mkdir -p "$tmp/mqtt-adapter-medium/src/mqtt"
	printf '#include "net/net_tcp_stream.h"\n' >"$tmp/mqtt-adapter-medium/src/mqtt/broker_adapter.c"
	if ( check_tree "$tmp/mqtt-adapter-medium" ) >/dev/null 2>&1; then
		printf 'check_deps.sh self-test: mqtt-adapter-medium did not fail\n' >&2
		exit 1
	fi
	# A test outside the list must not reach into the api internals.
	mkdir -p "$tmp/test-internal/tests"
	printf '#include "api/elk_internal.h"\n' >"$tmp/test-internal/tests/new_suite.c"
	if ( check_tree "$tmp/test-internal" ) >/dev/null 2>&1; then
		printf 'check_deps.sh self-test: test-internal did not fail\n' >&2
		exit 1
	fi
	# A test says TS_*, not the internal transport enum.
	mkdir -p "$tmp/test-transport/tests"
	printf 'int m = XPORT_TCP;\n' >"$tmp/test-transport/tests/new_suite.c"
	if ( check_tree "$tmp/test-transport" ) >/dev/null 2>&1; then
		printf 'check_deps.sh self-test: test-transport did not fail\n' >&2
		exit 1
	fi
	printf 'check_deps.sh self-test: ok\n'
}

case "${1:-}" in
--self-test) self_test ;;
"") check_tree "." ;;
*)
	printf 'usage: %s [--self-test]\n' "$0" >&2
	exit 2
	;;
esac

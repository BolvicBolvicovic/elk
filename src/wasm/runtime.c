/**
 * @file
 * @brief Browser playground runtime: steps the contexts of the page, also while a call blocks.
 *
 * The page attaches its contexts and drives them with wasm_step() from its own loop. While a
 * blocking call (a client request, a probe) waits, os_wait() runs the idle callback below, which
 * steps the attached contexts once: the call then gets its reply from an endpoint of the same
 * instance. A blocking call made from inside a step (a hook, a callback) cannot step again and
 * waits until its timeout, as it would on a desktop where the step holds the thread.
 */
#include "elk.h"
#include "device/device.h"
#include "device/fault.h"
#include "os/os_error.h"
#include "os/os_socket.h"
#include "os/os_time.h"
#include "os/os_wait.h"
#include "os/os_wasm.h"
#include "endpoint/endpoint.h"
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>

#define WASM_EXPORT __attribute__((used, visibility("default")))

typedef struct layout_t layout_t;

/** @brief Limits of the runtime. */
enum
{
	WASM_MAX_CONTEXTS = 8,
	WASM_LAYOUT_SIZE  = 4096,
	WASM_HTTP_TIMEOUT_MS = 2000,	/**< how long wasm_http() waits for its reply */
};

/** @brief The JSON text wasm_layout() builds once. */
struct layout_t
{
	char	text[WASM_LAYOUT_SIZE];
	size_t	len;
};

static elk_t*	g_contexts[WASM_MAX_CONTEXTS];
static bool		g_stepping;
static layout_t		g_layout;

/** @brief One nonblocking step of every attached context; false when already inside one. */
static inline bool
step_all(void* user)
{
	(void)user;
	if (g_stepping)
		return false;
	g_stepping = true;
	for (int i = 0; i < WASM_MAX_CONTEXTS; i++)
	{
		if (g_contexts[i])
			(void)elk_step(g_contexts[i], 0);
	}
	g_stepping = false;
	return true;
}

/** @brief Adds a context to the ones the page steps; false when all slots are taken. */
WASM_EXPORT bool
wasm_attach(elk_t* ctx)
{
	for (int i = 0; i < WASM_MAX_CONTEXTS; i++)
	{
		if (!g_contexts[i])
		{
			g_contexts[i] = ctx;
			os_wasm_set_idle(step_all, NULL);
			return true;
		}
	}
	return false;
}

/** @brief Removes a context; call before elk_destroy(). */
WASM_EXPORT void
wasm_detach(elk_t* ctx)
{
	for (int i = 0; i < WASM_MAX_CONTEXTS; i++)
	{
		if (g_contexts[i] == ctx)
			g_contexts[i] = NULL;
	}
}

/** @brief The page loop's step: one nonblocking step of every attached context. */
WASM_EXPORT void
wasm_step(void)
{
	(void)step_all(NULL);
}

/** @brief Forgets every context and closes every virtual socket (after destroying the contexts). */
WASM_EXPORT void
wasm_reset(void)
{
	for (int i = 0; i < WASM_MAX_CONTEXTS; i++)
		g_contexts[i] = NULL;
	os_wasm_reset();
}

/** @brief Waits until s is ready for `events` or the deadline passes; the wait steps the contexts. */
static bool
wait_for(os_socket_t s, short events, u64 deadline)
{
	os_wait_entry_t	entry = { .fd = s, .events = events };
	u64		now = os_now_ms();

	return now < deadline &&
	       os_wait(&entry, 1, (int)(deadline - now)) > 0;
}

/**
 * @brief Sends the request over a connected socket and reads until the server closes it.
 *
 * Returns the reply length, -1 on any failure and -2 when the reply does not fit in `cap`.
 */
static int
http_exchange(os_socket_t s, const char* request, unsigned len, char* out, unsigned cap, u64 deadline)
{
	unsigned	sent = 0;
	unsigned	got = 0;

	while (sent < len)
	{
		s64	n;

		if (!wait_for(s, OS_WAIT_OUT, deadline))
			return -1;
		n = os_socket_send(s, request + sent, len - sent);
		if (n < 0 &&
		    !os_retry())
			return -1;
		if (n > 0)
			sent += (unsigned)n;
	}
	for (;;)
	{
		s64	n;

		if (got == cap)
			return -2;
		if (!wait_for(s, OS_WAIT_IN, deadline))
			return -1;
		n = os_socket_recv(s, out + got, cap - got);
		if (n == 0)
			return (int)got;
		if (n < 0 &&
		    !os_retry())
			return -1;
		if (n > 0)
			got += (unsigned)n;
	}
}

/**
 * @brief One HTTP exchange with a server of this instance: connects to 127.0.0.1:`port` on the
 *        virtual network, sends `request` (raw bytes, headers included) and reads the reply until the
 *        server closes the connection. The contexts are stepped while it waits, so the server of the
 *        same page answers. Returns the reply length written to `out`, -2 when it does not fit in
 *        `cap`, -1 on any other failure (nothing listens, timeout, a call from inside a step).
 */
WASM_EXPORT int
wasm_http(unsigned port, const char* request, unsigned len, char* out, unsigned cap)
{
	os_addr_t	addr;
	os_socket_t	s;
	u64		deadline = os_now_ms() + WASM_HTTP_TIMEOUT_MS;
	int		rc;
	int		result = -1;

	if (port == 0 ||
	    port > 65535 ||
	    !os_addr_parse(&addr, "127.0.0.1", (u16)port))
		return -1;
	s = os_socket_open(&addr, false);
	if (!os_socket_valid(s))
		return -1;
	rc = os_connect(s, &addr);
	if (rc == 0 ||
	    (rc > 0 &&
	     wait_for(s, OS_WAIT_OUT, deadline) &&
	     os_connect_status(s) == 0))
		result = http_exchange(s, request, len, out, cap, deadline);
	os_socket_close(s);
	return result;
}

static void __attribute__((format(printf, 1, 2)))
emit(const char* fmt, ...)
{
	va_list args;

	va_start(args, fmt);
	if (g_layout.len < sizeof(g_layout.text))
		g_layout.len += (size_t)vsnprintf(g_layout.text + g_layout.len,
						  sizeof(g_layout.text) - g_layout.len, fmt, args);
	va_end(args);
}

/** @brief Emits `"field":offset`, comma-separated. */
#define FIELD(type, field)	emit(",\"%s\":%zu", #field, offsetof(type, field))

/** @brief Emits `"name":offset` for a member of a nested struct (the tcp and udp members start alike, so `address` and `port` serve both). */
#define FIELD_AS(type, name, member)	emit(",\"%s\":%zu", name, offsetof(type, member))

static inline const char* link_label(int i)	{ return elk_link_name((elk_link_t)i); }
static inline const char* framing_label(int i)	{ return elk_framing_name((elk_framing_t)i); }
static inline const char* space(int i)		{ return space_name((space_kind_t)i); }
static inline const char*
fault_name(int i)
{
	static const char* const NAMES[ELK_FAULT_KIND_COUNT] = {
		[ELK_FAULT_DELAY]             = "delay",
		[ELK_FAULT_DROP]              = "drop",
		[ELK_FAULT_ERROR]             = "error",
		[ELK_FAULT_CORRUPT_PDU]       = "corrupt-pdu",
		[ELK_FAULT_CORRUPT_REGISTER]  = "corrupt-register",
		[ELK_FAULT_CORRUPT_CHECKSUM]  = "corrupt-checksum",
		[ELK_FAULT_DISCONNECT]        = "disconnect",
		[ELK_FAULT_RESTART]           = "restart",
		[ELK_FAULT_SENSOR_DISCONNECT] = "sensor-disconnect",
	};

	return NAMES[i];
}

/** @brief Emits `,"key":[names...]` from the library's own name function. */
static inline void
names(const char* key, const char* (*name)(int), int count)
{
	emit(",\"%s\":[", key);
	for (int i = 0; i < count; i++)
		emit("%s\"%s\"", i ? "," : "", name(i));
	emit("]");
}

/**
 * @brief Struct offsets and enum names the page needs, as one JSON object.
 *
 * The page reads elk_* structs straight from wasm memory; taking the offsets from the compiler
 * keeps it right when include/elk.h changes, and the names come from the library's tables.
 */
WASM_EXPORT const char*
wasm_layout(void)
{
	if (g_layout.len)
		return g_layout.text;
	emit("{\"endpoint\":{\"size\":%zu", sizeof(elk_endpoint_t));
	FIELD(elk_endpoint_t, name);
	FIELD_AS(elk_endpoint_t, "link", link.kind);
	FIELD(elk_endpoint_t, framing);
	FIELD_AS(elk_endpoint_t, "address", link.tcp.address);
	FIELD_AS(elk_endpoint_t, "port", link.tcp.port);
	FIELD_AS(elk_endpoint_t, "any_port", link.tcp.any_port);
	FIELD(elk_endpoint_t, http_address);
	FIELD(elk_endpoint_t, http_port);
	FIELD(elk_endpoint_t, http_any_port);
	FIELD(elk_endpoint_t, http_control);
	emit("},\"options\":{\"size\":%zu", sizeof(elk_options_t));
	FIELD(elk_options_t, endpoints);
	FIELD(elk_options_t, endpoint_count);
	emit("},\"device\":{\"size\":%zu", sizeof(elk_device_info_t));
	FIELD(elk_device_info_t, name);
	emit(",\"protocol\":%zu,\"unit_id\":%zu", offsetof(elk_device_info_t, ids[0].protocol),
	     offsetof(elk_device_info_t, ids[0].address));
	emit("},\"point\":{\"size\":%zu", sizeof(elk_point_info_t));
	emit(",\"protocol\":%zu,\"space\":%zu,\"address\":%zu", offsetof(elk_point_t, ids[0].protocol),
	     offsetof(elk_point_t, ids[0].space), offsetof(elk_point_t, ids[0].address));
	FIELD(elk_point_t, name);
	FIELD(elk_point_t, type);
	FIELD(elk_point_t, kind);
	FIELD(elk_point_t, unwritable);
	FIELD(elk_point_t, note);
	FIELD(elk_point_t, unit);
	emit("},\"target\":{\"size\":%zu", sizeof(elk_target_t));
	emit(",\"protocol\":%zu,\"space\":%zu,\"address\":%zu", offsetof(elk_target_t, ids[0].protocol),
	     offsetof(elk_target_t, ids[0].space), offsetof(elk_target_t, ids[0].address));
	emit(",\"device_protocol\":%zu,\"device_unit\":%zu", offsetof(elk_target_t, device.protocol),
	     offsetof(elk_target_t, device.address));
	FIELD(elk_target_t, type);
	FIELD(elk_target_t, count);
	emit("},\"value\":{\"size\":%zu", sizeof(elk_value_t));
	FIELD(elk_value_t, type);
	FIELD(elk_value_t, value);
	FIELD(elk_value_t, text);
	FIELD(elk_value_t, text_capacity);
	emit("},\"fault_owner\":{\"size\":%zu", sizeof(elk_fault_owner_t));
	FIELD(elk_fault_owner_t, kind);
	FIELD(elk_fault_owner_t, name);
	emit("},\"fault\":{\"size\":%zu", sizeof(elk_fault_t));
	FIELD(elk_fault_t, kind);
	FIELD(elk_fault_t, percent);
	FIELD(elk_fault_t, delay_ms);
	FIELD(elk_fault_t, modbus_exception);
	FIELD(elk_fault_t, down_ms);
	FIELD(elk_fault_t, schedule_count);
	emit("},\"remote\":{\"size\":%zu", sizeof(elk_remote_info_t));
	FIELD(elk_remote_info_t, name);
	FIELD(elk_remote_info_t, address);
	FIELD(elk_remote_info_t, ok);
	FIELD(elk_remote_info_t, sent);
	FIELD(elk_remote_info_t, failed);
	FIELD(elk_remote_info_t, last_error);
	emit("},\"client\":{\"size\":%zu", sizeof(elk_client_options_t));
	FIELD_AS(elk_client_options_t, "link", link.kind);
	FIELD(elk_client_options_t, framing);
	FIELD_AS(elk_client_options_t, "address", link.tcp.address);
	FIELD_AS(elk_client_options_t, "port", link.tcp.port);
	FIELD(elk_client_options_t, timeout_ms);
	emit("}");
	emit(",\"protocols\":{\"modbus\":%d,\"mqtt\":%d}", ELK_PROTOCOL_MODBUS, ELK_PROTOCOL_MQTT);
	names("links", link_label, ELK_LINK_FD + 1);
	names("framings", framing_label, ELK_FRAMING_MQTT + 1);
	names("spaces", space, ELK_MODBUS_SPACE_COUNT);
	names("faults", fault_name, ELK_FAULT_KIND_COUNT);
	emit("}");
	return g_layout.text;
}

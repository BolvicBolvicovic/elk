#ifndef TESTS_TESTS_UTILS_TEST_SUPPORT_H
#define TESTS_TESTS_UTILS_TEST_SUPPORT_H

#include "device/device.h"
#include "device/expr.h"
#include "elk.h"
#include "modbus/mbap.h"
#include "tests/tests_utils/test_os.h"
#include "vlib/bits.h"
#include "vlib/c_types.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <sys/types.h>

/**
 * The (link, framing) pairs the tests run over, as `X(constant, "name", link, framing)`. The names are
 * what a test says in a config or a failure message; only the public halves are what the library sees.
 */
#define TS_TRANSPORTS(X) \
	X(TS_TCP, "tcp", ELK_LINK_TCP, ELK_FRAMING_MODBUS_MBAP) \
	X(TS_RTU_PTY, "rtu-pty", ELK_LINK_PTY, ELK_FRAMING_MODBUS_RTU) \
	X(TS_RTU_DEVICE, "rtu-device", ELK_LINK_SERIAL, ELK_FRAMING_MODBUS_RTU) \
	X(TS_RTU_TCP, "rtu-tcp", ELK_LINK_TCP, ELK_FRAMING_MODBUS_RTU) \
	X(TS_ASCII_PTY, "ascii-pty", ELK_LINK_PTY, ELK_FRAMING_MODBUS_ASCII) \
	X(TS_ASCII_DEVICE, "ascii-device", ELK_LINK_SERIAL, ELK_FRAMING_MODBUS_ASCII) \
	X(TS_ASCII_TCP, "ascii-tcp", ELK_LINK_TCP, ELK_FRAMING_MODBUS_ASCII) \
	X(TS_RTU_FD, "rtu-fd", ELK_LINK_FD, ELK_FRAMING_MODBUS_RTU) \
	X(TS_ASCII_FD, "ascii-fd", ELK_LINK_FD, ELK_FRAMING_MODBUS_ASCII) \
	X(TS_UDP, "udp", ELK_LINK_UDP, ELK_FRAMING_MODBUS_MBAP) \
	X(TS_ASCII_UDP, "ascii-udp", ELK_LINK_UDP, ELK_FRAMING_MODBUS_ASCII) \
	X(TS_RTU_UDP, "rtu-udp", ELK_LINK_UDP, ELK_FRAMING_MODBUS_RTU) \
	X(TS_MQTT, "mqtt", ELK_LINK_TCP, ELK_FRAMING_MQTT)

typedef enum ts_transport_t ts_transport_t;
enum ts_transport_t
{
#define TS_TRANSPORT_ENUMERATOR(constant, name, link, framing) constant,
	TS_TRANSPORTS(TS_TRANSPORT_ENUMERATOR)
#undef TS_TRANSPORT_ENUMERATOR
	TS_TRANSPORT_COUNT,
};

const char*	ts_transport_name(ts_transport_t transport);
elk_link_t	ts_transport_link(ts_transport_t transport);
elk_framing_t	ts_transport_framing(ts_transport_t transport);
/* The pair of a link and framing; TS_TCP when they are none. */
ts_transport_t	ts_transport_of(elk_link_t link, elk_framing_t framing);


/* Shared infrastructure for integration tests that run the real server binary.
 * Everything here is assertion-free: suites keep their own ASSERT wrappers. */
enum
{
	TS_READY_POLL_MS	= 2,
	TS_START_TIMEOUT_MS	= 5000,
	TS_START_FALLBACK_MS	= 300,
	TS_STOP_ATTEMPTS	= 200,
	TS_STOP_POLL_US		= 10000
};

enum
{
	TS_CAPTURE_STDERR	= BIT0,
	TS_CAPTURE_STDOUT	= BIT1,
	TS_NULL_STDIN		= BIT2,
	TS_NULL_STDOUT		= BIT3,
	TS_DEATH_SIGNAL		= BIT4,
	TS_CLEAN_EXIT		= BIT5,
	TS_EXIT_IS_READY	= BIT6
};

typedef struct ts_server ts_server_t;
struct ts_server
{
	pid_t	pid;		/* the process id; on Windows the process HANDLE (32 significant bits) */
	int	master_fd;
	u16	probe_port;	/* set for network fixtures: fallback readiness probe in verbose runs */
	int	probe_family;
	u32	nofile;
	u32	flags;
	char	label[24];
	char	ready_needle[64];
	char	config[80];
	char	stderr_path[80];
	char	stdout_path[80];
};

void	ts_server_init(ts_server_t* s, const char* label);
bool	ts_temp_file(char* path, size_t cap, const char* tmpl);
bool	ts_write_config(ts_server_t* s, const char* tmpl, const char* text);
bool	ts_server_start(ts_server_t* s, char* const argv[]);
bool	ts_server_stop(ts_server_t* s);		/* asserts via the caller's return value */
void	ts_server_cleanup(ts_server_t* s);		/* best effort, never asserts */

/* Starts the binary on a free loopback port with the config
 * `(endpoint "ep" <link and modbus text for mode M> (port P) (address B))` followed by `devices` (written through the
 * mkstemp template `tmpl`); the cleanup is deferred to test end. ts_listener_stop() also
 * clears probe_port. */
bool	ts_listener_start(ts_server_t* s, const char* mode, const char* bind, int family,
			  const char* tmpl, const char* options, const char* devices);
bool	ts_listener_stop(ts_server_t* s);

/* Runs argv without a shell, `input` (may be NULL) on stdin; stdout and stderr, merged, land in
 * out (NUL-terminated, truncated at cap). Returns the exit status, or -1 when it did not run. */
int	ts_exec(char* const argv[], const char* input, char* out, size_t cap);

/* Splits line in place into argv (at most max - 1 words, NULL-terminated): words are separated by
 * blanks and a '...' group keeps its blanks (no escapes). Returns the word count. */
int	ts_split_args(char* line, char* argv[], int max);

bool	ts_verbose(void);
void	ts_dump_stderr(const ts_server_t* s);
bool	ts_file_contains(const char* path, const char* needle);
bool	ts_process_done(pid_t pid);
bool	ts_wait_startup(ts_server_t* s, pid_t pid);
bool	ts_wait_pid(pid_t pid, int* status, u32 timeout_ms);
bool	ts_wait_eof(int fd, u32 timeout_ms);

/* fd and socket I/O */
bool	ts_send_fd(int fd, const u8* buf, u32 len);
bool	ts_send_socket(int fd, const u8* buf, u32 len);
void	ts_set_recv_timeout(int fd, u32 timeout_ms);
bool	ts_recv_exact(int fd, u8* buf, u32 len, u32 timeout_ms);
bool	ts_no_data(int fd, u32 timeout_ms);

/* loopback/network */
u16	ts_free_port(void);

/* A background thread that steps `ctx` until it is stopped. */
typedef struct ts_stepper_t ts_stepper_t;
struct ts_stepper_t
{
	elk_t*		ctx;
	pthread_t	thread;
	atomic_bool	stop;
	bool		running;
	u32		step_ms;
};

bool	ts_stepper_start(ts_stepper_t* s, elk_t* ctx, u32 step_ms);
void	ts_stepper_stop(void* s);		/* DEFER-able; safe twice and on a stepper that never started */

/* Installs a fault on `dev` the way the runtime does (resetting its trigger state). */
static inline void
ts_set_fault(device_t* dev, fault_kind_t kind, u32 delay_ms, u8 error_code, u32 percent)
{
	fault_t	fault = { .delay_ms = delay_ms, .error_code = error_code, .percent = percent };

	fault_set_install(&dev->faults, &dev->fault_runtime, kind, &fault);
}

/* CPU time (user + system) of process `pid` in ms, from /proc or else `ps`; false when it cannot be read (e.g. the process is gone). */
bool	ts_process_cpu_ms(pid_t pid, u64* out_ms);

/* Ends the running TEST (void body) as skipped: prints the tag tools/run_tests.sh counts and returns. */
#define TS_SKIP(reason)	do { fprintf(stderr, "ELK_TEST_SKIP %s\n", (reason)); return; } while (0)

#ifndef _WIN32	/* no fork on Windows: the tests that use a child are compiled out there */
/* A forked child (a server run on one end of a socketpair); `fd` is the test side. */
typedef struct ts_child_t ts_child_t;
struct ts_child_t
{
	pid_t	pid;
	int	fd;
};

/* Forks a child that calls run(fd, arg) on the far end of a socketpair, then exits 0. */
bool	ts_child_start(ts_child_t* child, void (*run)(int fd, void* arg), void* arg);
/* Closes the test side and reaps the child (SIGTERM after 1 s); true when it exited cleanly or by signal. */
bool	ts_child_stop(ts_child_t* child);
void	ts_defer_child_stop(void* child);	/* DEFER adapter of ts_child_stop() */
void	ts_defer_child_kill(void* child);	/* DEFER: kills and reaps at once; a no-op after ts_child_stop() */
#endif

/* A client of `transport` on 127.0.0.1:port; NULL on failure. */
elk_client_t*	ts_client_open(ts_transport_t transport, u16 port, u32 timeout_ms, u32 retries);

/* The binary under test: $ELK_BIN, else ./elk. */
const char*	ts_elk_bin(void);

/* Steps `ctx` (1 ms at a time) until `fd` is readable; false after 2 s. */
bool	ts_pump_until_readable(elk_t* ctx, int fd);

/* Sends `request` to 127.0.0.1:port and reads the whole response (head and body) into `out`, NUL-terminated.
 * While waiting it calls `step(arg)` (the single-threaded drivers), or sleeps when `step` is NULL (another
 * thread drives the server). True when anything came back; gives up after 2 s. */
bool	ts_http_request(u16 port, const char* request, void (*step)(void*), void* arg, char* out, u32 cap);

/* ts_http_request() of `GET path`; `ctx` is stepped with elk_step() when not NULL. */
bool	ts_http_get(elk_t* ctx, u16 port, const char* path, char* out, u32 cap);
/** @brief The number of devices of the context, through elk_list(). */
size_t	ts_device_count(elk_t* ctx);
/** @brief The name of the device at @p index of the elk_list() order, or NULL when out of range. */
const char*	ts_device_at(elk_t* ctx, size_t index);

/** @brief The owner of a fault, for elk_set_fault(), elk_clear_fault() and elk_get_fault(). */
#define TS_DEVICE(name)		(&(elk_fault_owner_t){ ELK_OBJECT_DEVICE, (name) })
#define TS_ENDPOINT(name)	(&(elk_fault_owner_t){ ELK_OBJECT_ENDPOINT, (name) })
/** @brief Describes the named point at @p index of the elk_list() order of the device; false when there is none. */
bool	ts_point_at(elk_t* ctx, const char* device, size_t index, elk_point_t* out);
bool	ts_point_info_at(elk_t* ctx, const char* device, size_t index, elk_point_info_t* out);
/** @brief The id of the endpoint at @p index of the elk_list() order, or NULL when there is none. */
const char*	ts_endpoint_at(elk_t* ctx, size_t index);
/** @brief The id of the endpoint the device is assigned to at @p index, or NULL when there is none. */
const char*	ts_device_endpoint_at(elk_t* ctx, const char* device, size_t index);
/** @brief The device the endpoint serves at @p index, or NULL when there is none. */
const char*	ts_endpoint_device_at(elk_t* ctx, const char* endpoint, size_t index);
/** @brief The number of remotes of the context, through elk_list(). */
size_t	ts_remote_count(elk_t* ctx);
/** @brief Reads the remote at @p index of the elk_list() order; ELK_ERR_INVALID when there is none. */
elk_result_t	ts_remote_info_at(elk_t* ctx, size_t index, elk_remote_info_t* out);
/** @brief Reads the health of the endpoint or remote at @p index of the elk_list() order; ELK_ERR_INVALID when there is none. */
elk_result_t	ts_health_at(elk_t* ctx, elk_object_kind_t kind, size_t index, elk_health_t* out);
size_t	ts_custom_fault_count(elk_t* ctx, const char* device);
/** @brief Reads the custom fault at @p index of the elk_list() order; false when there is none. */
bool	ts_custom_fault_at(elk_t* ctx, const char* device, size_t index, elk_custom_fault_t* out);
u16	ts_refused_port(void);	/* bound for the test, never listening: every connect is refused */
bool	ts_ipv6_loopback_available(void);
int	ts_connect_loopback(u16 port, int family, u32 timeout_ms);

/* UDP: a connected datagram socket to the loopback port; one datagram per recv */
int	ts_udp_loopback(u16 port, int family, u32 timeout_ms);
s32	ts_udp_recv(int fd, u8* buf, u32 cap, u32 timeout_ms);	/* length, or -1 on timeout */
bool	ts_udp_mbap_recv(int fd, u8 unit, u16 tid, u8* pdu, u32* pdu_len, u32 timeout_ms);

/* wire frames; `on_socket` selects send()/recv() instead of write()/poll() */
u16	ts_next_tid(void);
u32	ts_mbap_encode(u8* frame, u8 unit, u16 tid, const u8* pdu, u32 pdu_len);
bool	ts_mbap_reply_header(const u8* raw, u8 unit, u16 tid, u32* pdu_len);
bool	ts_mbap_send(int fd, u8 unit, u16 tid, const u8* pdu, u32 pdu_len);
bool	ts_mbap_recv(int fd, u8 unit, u16 tid, u8* pdu, u32* pdu_len, u32 timeout_ms);
bool	ts_rtu_send(int fd, u8 addr, const u8* pdu, u32 pdu_len, bool on_socket);
bool	ts_rtu_recv(int fd, u8* addr, u8* pdu, u32* pdu_len, u32 timeout_ms, bool on_socket);
bool	ts_ascii_send(int fd, u8 addr, const u8* pdu, u32 pdu_len, bool on_socket);
bool	ts_ascii_recv_frame(int fd, u8* frame, u32* len, u32 timeout_ms, bool on_socket);
/* Reads one RTU response from `fd` into `buf` (MODBUS_RTU_MAX_FRAME bytes, `*got` bytes held); bytes after the
 * frame stay in `buf` for the next call. */
bool	ts_rtu_recv_buf(int fd, u8* buf, u32* got, u8* addr, u8* pdu, u32* pdu_len, u32 timeout_ms);
bool	ts_ascii_recv_response(int fd, u8* addr, u8* pdu, u32* pdu_len, u32 timeout_ms,
			       bool on_socket);
bool	ts_ascii_recv_frames(int fd, u32 expected, u8* addrs, u8 (*pdus)[MODBUS_MAX_PDU],
			     u32* lens, u32 timeout_ms);

/* Cleanup callbacks for vtest's DEFER(fn, arg). DEFER is bound to its enclosing block and runs
 * when the block exits, with the block's locals alive: pass the address of the variable, so the
 * cleanup sees its current value, and a test that closes early just resets it (NULL, or -1 for
 * a descriptor). Several DEFERs of one variable in one block would all see its last value:
 * close it and reset it before reassigning, or use another variable. A helper that returns the
 * resource to its caller cannot DEFER it: it registers a test-end cleanup with vtest_defer(fn,
 * arg, __LINE__), whose arg must outlive the helper (heap, arena or static object). */
/**
 * Declares the context `var` of a test file: made before every test of the file and destroyed after
 * it and after its DEFER cleanups, a failing test included. A test that needs another context (a
 * build, a second one) makes its own.
 */
#define TS_CONTEXT_PER_TEST(var)					\
	static elk_t*	var;						\
	PRE_TEST() { ASSERT_EQ(elk_create(&var), ELK_OK); }		\
	POST_TEST() { ts_defer_destroy(&var); }

/* Block reads and writes of one table with elk_client_read() and elk_client_write(), in the shape the
 * tests use: raw 16-bit registers and one byte per bit. A count of 0 is an error here (in a target it
 * means 1), and a block of one register is written with function code 06, not 16. */
static inline elk_result_t
ts_client_read(elk_client_t* client, uint8_t unit, elk_modbus_space_t space, uint16_t address, uint16_t count,
	       void* out)
{
	elk_value_t	values[2000];
	elk_target_t	target = { .ids[0] = ELK_MODBUS_POINT(space, address), .count = count };
	bool		bits = space == ELK_MODBUS_COIL || space == ELK_MODBUS_DISCRETE;
	elk_result_t	result;

	if (count == 0)
		return ELK_ERR_INVALID;
	target.type = bits ? ELK_TYPE_BOOL : ELK_TYPE_U16;
	target.device = ELK_MODBUS_UNIT(unit);
	result = elk_client_read(client, &target, values);
	for (uint16_t i = 0; result == ELK_OK && i < count; i++)
	{
		if (bits)
			((uint8_t*)out)[i] = values[i].value.as_bool;
		else
			((uint16_t*)out)[i] = values[i].value.as_u16;
	}
	return result;
}

static inline elk_result_t
ts_read_coils(elk_client_t* c, uint8_t unit, uint16_t address, uint16_t count, uint8_t* out)
{
	return ts_client_read(c, unit, ELK_MODBUS_COIL, address, count, out);
}

static inline elk_result_t
ts_read_discrete_inputs(elk_client_t* c, uint8_t unit, uint16_t address, uint16_t count, uint8_t* out)
{
	return ts_client_read(c, unit, ELK_MODBUS_DISCRETE, address, count, out);
}

static inline elk_result_t
ts_read_holding_registers(elk_client_t* c, uint8_t unit, uint16_t address, uint16_t count, uint16_t* out)
{
	return ts_client_read(c, unit, ELK_MODBUS_HOLDING, address, count, out);
}

static inline elk_result_t
ts_read_input_registers(elk_client_t* c, uint8_t unit, uint16_t address, uint16_t count, uint16_t* out)
{
	return ts_client_read(c, unit, ELK_MODBUS_INPUT, address, count, out);
}

static inline elk_result_t
ts_client_write(elk_client_t* client, uint8_t unit, elk_modbus_space_t space, uint16_t address, uint16_t count,
		const void* in)
{
	elk_value_t	values[1968];
	elk_target_t	target = { .ids[0] = ELK_MODBUS_POINT(space, address), .count = count };
	bool		bits = space == ELK_MODBUS_COIL;

	if (count == 0 ||
	    !in ||
	    count > 1968)
		return ELK_ERR_INVALID;
	target.type = bits ? ELK_TYPE_BOOL : ELK_TYPE_U16;
	for (uint16_t i = 0; i < count; i++)
	{
		values[i] = bits ? (elk_value_t)ELK_BOOL(((const uint8_t*)in)[i] != 0) :
				   (elk_value_t)ELK_U16(((const uint16_t*)in)[i]);
	}
	target.device = ELK_MODBUS_UNIT(unit);
	return elk_client_write(client, &target, values);
}

static inline elk_result_t
ts_write_coil(elk_client_t* c, uint8_t unit, uint16_t address, bool on)
{
	uint8_t bit = on;

	return ts_client_write(c, unit, ELK_MODBUS_COIL, address, 1, &bit);
}

static inline elk_result_t
ts_write_register(elk_client_t* c, uint8_t unit, uint16_t address, uint16_t value)
{
	return ts_client_write(c, unit, ELK_MODBUS_HOLDING, address, 1, &value);
}

static inline elk_result_t
ts_write_coils(elk_client_t* c, uint8_t unit, uint16_t address, uint16_t count, const uint8_t* in)
{
	return ts_client_write(c, unit, ELK_MODBUS_COIL, address, count, in);
}

static inline elk_result_t
ts_write_registers(elk_client_t* c, uint8_t unit, uint16_t address, uint16_t count, const uint16_t* in)
{
	return ts_client_write(c, unit, ELK_MODBUS_HOLDING, address, count, in);
}

void	ts_defer_destroy(void* ctx);		/* arg: a elk_t** (*arg NULL ok), reset to NULL */

/* The config forms of the transport called `name` ("rtu-tcp" -> "(link tcp) (modbus rtu)"; "tcp" -> ""), in a buffer that
 * lasts for a few calls. */
const char*	ts_transport_forms(const char* name);

/* The same with endpoint options text added: the settings of the framing (frame-gap-ms, strict-t15, char-timing,
 * broadcast-execute, and baud on a TCP link) go inside the (modbus ...) form, the others follow it. */
const char*	ts_endpoint_text(const char* name, const char* options);

/* Stepping a context under a faked clock (os_clock_fake()), for timing tests that must not depend on how
 * the machine schedules them. ts_settle() lets the context take in what was just written to it, the clock
 * standing still; ts_clock_run() moves the clock by `us`, stepping as often as a timer would wake it. */
void		ts_settle(elk_t* ctx);
void		ts_clock_run(elk_t* ctx, u32 us);

/* A server the test steps itself, under a faked clock, on one end of a socketpair (an fd link). */
typedef struct ts_line_t ts_line_t;
struct ts_line_t
{
	elk_t*	ctx;
	int	fd;		/* the test's end of the line */
	int	server_fd;
	bool	open;
};

/* Fakes the clock and serves `units` devices "unit-1".. (unit ids 1..) on the line; no points yet. */
bool		ts_line_start(ts_line_t* line, elk_framing_t framing, elk_modbus_endpoint_options_t modbus, u32 units);
/* Holding registers 0..count-1 of `unit`, holding value+address. */
bool		ts_line_holding(ts_line_t* line, u32 unit, u32 count, u16 value);
void		ts_line_stop(void* line);	/* arg: a ts_line_t*; safe on one that never started */

/* Sets the link and framing of an endpoint to the pair of @p transport. */
static inline void
ts_endpoint_transport(elk_endpoint_t* o, ts_transport_t transport)
{
	o->link.kind = ts_transport_link(transport);
	o->framing   = ts_transport_framing(transport);
}

/* The same for a client or a remote. */
static inline void
ts_client_transport(elk_client_options_t* o, ts_transport_t transport)
{
	o->link.kind = ts_transport_link(transport);
	o->framing   = ts_transport_framing(transport);
}

/* The port of the TCP or UDP link of an endpoint (the two members start alike, so a test can set it without knowing which). */
static inline void
ts_endpoint_port(elk_endpoint_t* o, uint16_t port)
{
	if (o->link.kind == ELK_LINK_UDP)
		o->link.udp.port = port;
	else
		o->link.tcp.port = port;
}

/* The id of the endpoint of `ctx` with this id, as the library owns it; NULL if there is none. */
static inline const char*
ts_endpoint_id(elk_t* ctx, const char* id)
{
	for (size_t i = 0; id && ts_endpoint_at(ctx, i); i++)
		if (strcmp(ts_endpoint_at(ctx, i), id) == 0)
			return ts_endpoint_at(ctx, i);
	return NULL;
}

/* elk_add_endpoint() that hands the id back in `*out` (NULL on failure), for tests that keep it. */
static inline elk_result_t
ts_endpoint_create(elk_t* ctx, const elk_endpoint_t* options, const char** out)
{
	elk_result_t	rc = elk_add_endpoint(ctx, options);

	*out = rc == ELK_OK ? ts_endpoint_id(ctx, options->name) : NULL;
	return rc;
}

/* The id of the last endpoint of `ctx`. */
static inline const char*
ts_last_endpoint(elk_t* ctx)
{
	const char*	last = NULL;

	for (size_t i = 0; ts_endpoint_at(ctx, i); i++)
		last = ts_endpoint_at(ctx, i);
	return last;
}

/* Starts endpoint `index` of what elk_load_config() returned; ELK_ERR_INVALID when there is none. */
static inline elk_result_t
ts_endpoint_create_from_config_at(elk_t* ctx, const elk_options_t* loaded, size_t index, const char** out)
{
	elk_result_t	rc = index < loaded->endpoint_count ? elk_add_endpoint(ctx, &loaded->endpoints[index]) : ELK_ERR_INVALID;

	*out = rc == ELK_OK ? ts_last_endpoint(ctx) : NULL;
	return rc;
}

static inline elk_result_t
ts_endpoint_create_from_config(elk_t* ctx, const elk_options_t* loaded, const char** out)
{
	return ts_endpoint_create_from_config_at(ctx, loaded, 0, out);
}
void	ts_defer_mailbox_destroy(void* mailbox);	/* arg: a elk_mailbox_t** (*arg NULL ok), reset to NULL */
void	ts_defer_client_close(void* client);	/* arg: a elk_client_t** (*arg NULL ok), reset to NULL */
void	ts_defer_close_fd(void* fd);		/* arg: an int*; closed and set to -1 when >= 0 */
void	ts_defer_server_cleanup(void* server);	/* arg: the ts_server_t* */
void	ts_defer_arena_release(void* arena);	/* arg: an arena_t** (*arg NULL ok), reset to NULL */
void	ts_defer_unlink(void* path);		/* arg: a char* path buffer; unlinked when non-empty */
/* Only for a helper that must register a test-end cleanup from a function that returns: copies
 * the path and calls vtest_defer directly. In a test body use DEFER(ts_defer_unlink, path). */
void	ts_defer_remove(const char* path);	/* NULL or "" ok */

/* A device (name "test") with one static u16 point; NULL on failure. */
device_t*	ts_make_device(arena_t* arena, u8 unit, space_kind_t space, u32 address, u16 value);
/* A config device `dev-<unit>` on Modbus unit <unit> with one readable, writable holding register 0
 * that starts at <value>; a string literal, so devices are written side by side. */
#define TS_HOLDING_DEVICE(unit, value)									\
	"(device \"dev-" #unit "\" (id (modbus " #unit ")) (point \"holding-0\" (id (modbus (holding 0))) "	\
	"(static " #value ")))\n"

#define ts_make_holding_device(arena, unit, value)	ts_make_device(arena, unit, SPACE_HOLDING, 0, value)

/* Adds `count` public-API u16 points of `space` at addresses 0.., with values base + address. */
/** @brief A point name made of a table and an address ("holding-3"), valid until 16 more calls. */
const char*	ts_point_name(elk_modbus_space_t space, uint32_t address);
/* Fills out[0 .. count) with the u16 points `space`-0 .. `space`-(count - 1), point i holding base + i;
 * their names are written to names[0 .. count), which must outlive the build that copies them. */
static inline void
ts_fill_u16_points(elk_point_t* out, char (*names)[24], elk_modbus_space_t space, uint32_t count, uint16_t base)
{
	for (uint32_t i = 0; i < count; i++)
	{
		snprintf(names[i], sizeof(names[i]), "%s", ts_point_name(space, i));
		out[i] = (elk_point_t){ .name = names[i], .ids[0] = ELK_MODBUS_POINT(space, i), .type = ELK_TYPE_U16,
					.value.as_u16 = (uint16_t)(base + i) };
	}
}

/* A u16 point (a bool one in the coil and discrete spaces) named by ts_point_name() at `address`, with `value`.
 * Names come from a ring of 16 buffers: use it only in a description built right away. */
static inline elk_point_t
ts_point(elk_modbus_space_t space, uint32_t address, double value)
{
	elk_point_t	p = { .name = ts_point_name(space, address), .ids[0] = ELK_MODBUS_POINT(space, address),
			      .type = space == ELK_MODBUS_COIL || space == ELK_MODBUS_DISCRETE ? ELK_TYPE_BOOL : ELK_TYPE_U16 };

	if (p.type == ELK_TYPE_BOOL)
		p.value.as_bool = value != 0;
	else
		p.value.as_u16 = (uint16_t)value;
	return p;
}

static inline bool
ts_add_point(elk_t* ctx, const char* device, elk_modbus_space_t space, uint32_t address, double value)
{
	elk_point_t	p = ts_point(space, address, value);

	return elk_device_add_point(ctx, device, &p) == ELK_OK;
}

/* An expression node of `kind` with no children. */
static inline expr_node_t
ts_expr_node(expr_kind_t kind)
{
	return (expr_node_t){ .kind = kind, .a = EXPR_NO_CHILD, .b = EXPR_NO_CHILD, .c = EXPR_NO_CHILD };
}

bool	ts_add_u16_points(elk_t* ctx, const char* device, elk_modbus_space_t space, u32 count, u16 base);

/* The point value calls with a plain double or a text: what most tests need of an elk_value_t. */
elk_result_t	ts_get_number(elk_t* ctx, const char* device, elk_modbus_space_t space, uint32_t address, double* out);
elk_result_t	ts_set_number(elk_t* ctx, const char* device, elk_modbus_space_t space, uint32_t address, double value);
/** Name of the point that starts at `address` in `space` of `device`, or NULL when none does. The string is the library's. */
const char*	ts_find_point(elk_t* ctx, const char* device, elk_modbus_space_t space, uint32_t address);
/** elk_set_hook() with the arguments in a row; `point` NULL is a hook on the whole device. */
elk_result_t	ts_set_hook(elk_t* ctx, const char* device, const char* point, elk_hook_phase_t phase,
			    elk_hook_fn fn, void* user);
/** The device hook for both before-phases (reads and writes). */
elk_result_t	ts_set_access_hook(elk_t* ctx, const char* device, elk_hook_fn fn, void* user);
elk_result_t	ts_get_point_number(elk_t* ctx, const char* device, const char* name, double* out);
elk_result_t	ts_set_point_number(elk_t* ctx, const char* device, const char* name, double value);
elk_result_t	ts_get_text(elk_t* ctx, const char* device, elk_modbus_space_t space, uint32_t address, char* out, size_t size);
elk_result_t	ts_set_text(elk_t* ctx, const char* device, elk_modbus_space_t space, uint32_t address, const char* text);

/** A remote write of one coil (nonzero is on) or 16-bit holding register, the shape most tests need. */
static inline elk_result_t
ts_remote_write16(elk_t* ctx, const char* name, uint8_t unit, elk_modbus_space_t space, uint32_t address, uint16_t value)
{
	elk_target_t	target = { .ids[0] = ELK_MODBUS_POINT(space, address),
				   .type = space == ELK_MODBUS_COIL ? ELK_TYPE_BOOL : ELK_TYPE_U16 };
	elk_value_t	v = space == ELK_MODBUS_COIL ? (elk_value_t)ELK_BOOL(value != 0) : (elk_value_t)ELK_U16(value);

	if (unit)
		target.device = ELK_MODBUS_UNIT(unit);
	return elk_remote_write(ctx, name, &target, &v);
}

/** A remote read of one coil, discrete input or 16-bit register into a point of `dev`. */
static inline elk_result_t
ts_remote_read16(elk_t* ctx, const char* name, uint8_t unit, elk_modbus_space_t space, uint32_t address,
		 const char* device, elk_modbus_space_t into_space, uint32_t into_address)
{
	elk_target_t	target = { .ids[0] = ELK_MODBUS_POINT(space, address),
				   .type = space == ELK_MODBUS_COIL || space == ELK_MODBUS_DISCRETE ? ELK_TYPE_BOOL : ELK_TYPE_U16 };

	if (unit)
		target.device = ELK_MODBUS_UNIT(unit);
	return elk_remote_read(ctx, name, &target, device, ts_find_point(ctx, device, into_space, into_address));
}

/* The typed Modbus requests, with the shape of the calls elk_modbus_request() replaced: each fills a request. */
static inline elk_result_t
ts_modbus_mask_write_register(elk_client_t* client, uint8_t unit, uint16_t address, uint16_t and_mask, uint16_t or_mask)
{
	elk_modbus_request_t r = { .unit = unit, .kind = ELK_MODBUS_REQUEST_MASK_WRITE_REGISTER,
				   .payload.mask_write_register = { address, and_mask, or_mask } };

	return elk_modbus_request(client, &r);
}

static inline elk_result_t
ts_modbus_read_write_registers(elk_client_t* client, uint8_t unit, uint16_t read_address, uint16_t read_count,
			       uint16_t* read_values, uint16_t write_address, uint16_t write_count,
			       const uint16_t* write_values)
{
	elk_modbus_request_t r = { .unit = unit, .kind = ELK_MODBUS_REQUEST_READ_WRITE_REGISTERS,
				   .payload.read_write_registers = { read_address, read_count, read_values,
								     write_address, write_count, write_values } };

	return elk_modbus_request(client, &r);
}

static inline elk_result_t
ts_modbus_read_device_identification(elk_client_t* client, uint8_t unit, uint8_t read_code, uint8_t object_id,
				     uint8_t* out, size_t cap, size_t* out_size, uint8_t* conformity)
{
	elk_modbus_request_t r = { .unit = unit, .kind = ELK_MODBUS_REQUEST_READ_DEVICE_IDENTIFICATION,
				   .payload.read_device_identification = { .read_code = read_code, .object_id = object_id,
									   .out = out, .out_capacity = cap } };
	elk_result_t	     err = elk_modbus_request(client, &r);

	if (out_size)
		*out_size = r.payload.read_device_identification.out_size;
	if (conformity)
		*conformity = r.payload.read_device_identification.conformity;
	return err;
}

static inline elk_result_t
ts_modbus_read_exception_status(elk_client_t* client, uint8_t unit, uint8_t* status)
{
	elk_modbus_request_t r = { .unit = unit, .kind = ELK_MODBUS_REQUEST_READ_EXCEPTION_STATUS };
	elk_result_t	     err = elk_modbus_request(client, &r);

	if (status)
		*status = r.payload.read_exception_status.status;
	return err;
}

static inline elk_result_t
ts_modbus_diagnostics(elk_client_t* client, uint8_t unit, uint16_t sub_function, const uint8_t* data, size_t data_size,
		      uint8_t* out, size_t cap, size_t* out_size)
{
	elk_modbus_request_t r = { .unit = unit, .kind = ELK_MODBUS_REQUEST_DIAGNOSTICS,
				   .payload.diagnostics = { .sub_function = sub_function, .data = data, .data_size = data_size,
							    .out = out, .out_capacity = cap } };
	elk_result_t	     err = elk_modbus_request(client, &r);

	if (out_size)
		*out_size = r.payload.diagnostics.out_size;
	return err;
}

static inline elk_result_t
ts_modbus_get_comm_event_counter(elk_client_t* client, uint8_t unit, uint16_t* status, uint16_t* event_count)
{
	elk_modbus_request_t r = { .unit = unit, .kind = ELK_MODBUS_REQUEST_GET_COMM_EVENT_COUNTER };
	elk_result_t	     err = elk_modbus_request(client, &r);

	if (status)
		*status = r.payload.get_comm_event_counter.status;
	if (event_count)
		*event_count = r.payload.get_comm_event_counter.event_count;
	return err;
}

static inline elk_result_t
ts_modbus_get_comm_event_log(elk_client_t* client, uint8_t unit, uint16_t* status, uint16_t* event_count,
			     uint16_t* message_count, uint8_t* events, size_t cap, size_t* events_size)
{
	elk_modbus_request_t r = { .unit = unit, .kind = ELK_MODBUS_REQUEST_GET_COMM_EVENT_LOG,
				   .payload.get_comm_event_log = { .events = events, .events_capacity = cap } };
	elk_result_t	     err = elk_modbus_request(client, &r);

	if (status)
		*status = r.payload.get_comm_event_log.status;
	if (event_count)
		*event_count = r.payload.get_comm_event_log.event_count;
	if (message_count)
		*message_count = r.payload.get_comm_event_log.message_count;
	if (events_size)
		*events_size = r.payload.get_comm_event_log.events_size;
	return err;
}

static inline elk_result_t
ts_modbus_report_server_id(elk_client_t* client, uint8_t unit, uint8_t* out, size_t cap, size_t* out_size)
{
	elk_modbus_request_t r = { .unit = unit, .kind = ELK_MODBUS_REQUEST_REPORT_SERVER_ID,
				   .payload.report_server_id = { .out = out, .out_capacity = cap } };
	elk_result_t	     err = elk_modbus_request(client, &r);

	if (out_size)
		*out_size = r.payload.report_server_id.out_size;
	return err;
}

static inline elk_result_t
ts_modbus_read_file_records(elk_client_t* client, uint8_t unit, const elk_modbus_client_file_record_t* records,
			    size_t count)
{
	elk_modbus_request_t r = { .unit = unit, .kind = ELK_MODBUS_REQUEST_READ_FILE_RECORDS,
				   .payload.file_records = { records, count } };

	return elk_modbus_request(client, &r);
}

static inline elk_result_t
ts_modbus_write_file_records(elk_client_t* client, uint8_t unit, const elk_modbus_client_file_record_t* records,
			     size_t count)
{
	elk_modbus_request_t r = { .unit = unit, .kind = ELK_MODBUS_REQUEST_WRITE_FILE_RECORDS,
				   .payload.file_records = { records, count } };

	return elk_modbus_request(client, &r);
}

static inline elk_result_t
ts_modbus_read_fifo(elk_client_t* client, uint8_t unit, uint16_t address, uint16_t* values, size_t cap, size_t* count)
{
	elk_modbus_request_t r = { .unit = unit, .kind = ELK_MODBUS_REQUEST_READ_FIFO,
				   .payload.read_fifo = { .address = address, .values = values, .values_capacity = cap } };
	elk_result_t	     err = elk_modbus_request(client, &r);

	if (count)
		*count = r.payload.read_fifo.count;
	return err;
}

static inline elk_result_t
ts_modbus_canopen_request(elk_client_t* client, uint8_t unit, const uint8_t* request, size_t request_size,
			  uint8_t* reply, size_t cap, size_t* reply_size)
{
	elk_modbus_request_t r = { .unit = unit, .kind = ELK_MODBUS_REQUEST_CANOPEN,
				   .payload.canopen = { .request = request, .request_size = request_size, .reply = reply, .reply_capacity = cap } };
	elk_result_t	     err = elk_modbus_request(client, &r);

	if (reply_size)
		*reply_size = r.payload.canopen.reply_size;
	return err;
}

#endif

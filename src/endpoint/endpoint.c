/**
 * @file
 * @brief Transport-independent endpoint facade: opens PTYs and serial devices and drives the selected transport.
 */
#include "endpoint/endpoint.h"
#include "os/os_error.h"
#include "os/os_time.h"
#include "util/log.h"
#include "util/serial_rts.h"
#include <stdio.h>
#include <string.h>

_Static_assert((int)NET_OBS_MAX_DEVICES == (int)ENDPOINT_MAX_DEVICES, "metrics keep one slot per device");

const char*
endpoint_check_fault(elk_transport_t transport, fault_kind_t kind, const fault_t* fault)
{
	return proto_control_check_endpoint_fault(kind, fault, transport_is(transport, TRANSPORT_TCP));
}

const char*
endpoint_set_fault(endpoint_t* endpoint, fault_kind_t kind, const fault_t* fault)
{
	return proto_control_set_endpoint_fault(&endpoint->obs.link, kind, fault, transport_is(endpoint->transport, TRANSPORT_TCP));
}

bool
endpoint_clear_fault(endpoint_t* endpoint, fault_kind_t kind)
{
	return proto_control_clear_endpoint_fault(&endpoint->obs.link, kind);
}

/** @brief Puts the opened serial device into the requested RS-485 mode; on failure closes it and says why. */
static bool
endpoint_open_rs485(endpoint_t* endpoint, const endpoint_options_t* options)
{
	if (options->rs485.mode == RS485_OFF)
		return true;
	if (options->rs485.mode == RS485_RTS ?
	    serial_rts_open(endpoint->fd, &options->rs485) :
	    os_serial_rs485(endpoint->fd, &options->rs485))
		return true;
	fprintf(stderr, "RS-485 %s refused by %s: %s\n", options->rs485.mode == RS485_RTS ? "RTS control" : "mode",
		options->path, os_last_error_text());
	os_serial_close(endpoint->fd);
	endpoint->fd = -1;
	return false;
}

static elk_result_t
endpoint_open(endpoint_t* endpoint, const endpoint_options_t* options)
{
	elk_result_t rc = ELK_OK;
	int fd = options->fd;

	memset(endpoint, 0, sizeof(*endpoint));
	if (options->id)
		snprintf(endpoint->id, sizeof(endpoint->id), "%s", options->id);
	log_set_prefix(endpoint->id);
	endpoint->transport     = options->transport;
	endpoint->fd       = -1;
	endpoint->slave_fd = -1;
	/* The endpoint opens first so a port clash fails start-up like a transport listener. */
	if (net_obs_init(&endpoint->obs, elk_transport_name(options->transport), options->http_address,
			 options->http_port) != 0)
	{
		net_obs_close(&endpoint->obs);
		return ELK_ERR_LISTEN;
	}
	net_link_seed(&endpoint->obs.link, options->seed);
	for (u32 kind = 0; options->faults && kind < FAULT_KIND_COUNT; kind++)
	{
		if ((options->faults->present & FAULT_BIT(kind)) != 0 &&
		    endpoint_set_fault(endpoint, (fault_kind_t)kind, &options->faults->by_kind[kind]))
		{
			net_obs_close(&endpoint->obs);
			return ELK_ERR_INVALID;
		}
	}
	net_obs_modbus_attach(&endpoint->obs, &endpoint->modbus, options->devices, options->device_count);
	if ((options->http_control || options->http_ui) && options->http_address)
	{
		endpoint->control.obs      = &endpoint->obs;
		endpoint->control.modbus   = &endpoint->modbus;
		endpoint->control.tcp_like = transport_is(options->transport, TRANSPORT_TCP);
		endpoint->control.mbap     = transport_is(options->transport, TRANSPORT_MBAP);
		endpoint->obs.control.handler = proto_control_handle;
		endpoint->obs.control.user    = &endpoint->control;
		endpoint->obs.control.ui      = options->http_ui;
		if (options->http_allowed_hosts)
			snprintf(endpoint->obs.control.allowed_hosts, sizeof(endpoint->obs.control.allowed_hosts), "%s",
				 options->http_allowed_hosts);
		LOG_WARN("HTTP control API enabled on %s:%u: anyone who can reach this port can change "
			 "device state and faults", options->http_address, options->http_port);
	}

	switch (options->transport)
	{
	case ELK_TRANSPORT_TCP:
	{
		tcp_server_options_t o = {
			.address             = options->address,
			.port                     = options->port,
			.seed                     = options->seed,
			.idle_timeout_ms          = options->idle_timeout_ms,
			.tls_enabled              = options->tls_enabled,
			.tls_handshake_timeout_ms = options->tls_handshake_timeout_ms,
			.tls                      = options->tls,
			.devices                  = options->devices,
			.device_count             = options->device_count,
			.obs                      = &endpoint->obs,
		};

		rc = tcp_server_init(&endpoint->tcp, &o);
	} break;
	case ELK_TRANSPORT_UDP:
	{
		udp_server_options_t o = {
			.address = options->address,
			.port         = options->port,
			.seed         = options->seed,
			.devices      = options->devices,
			.device_count = options->device_count,
			.obs          = &endpoint->obs,
		};

		rc = udp_server_init(&endpoint->udp, &o);
	} break;
	case ELK_TRANSPORT_ASCII_UDP:
	{
		ascii_udp_server_options_t o = {
			.address = options->address,
			.port         = options->port,
			.seed         = options->seed,
			.devices      = options->devices,
			.device_count = options->device_count,
			.obs          = &endpoint->obs,
		};

		rc = ascii_udp_server_init(&endpoint->ascii_udp, &o);
	} break;
	case ELK_TRANSPORT_RTU_UDP:
	{
		rtu_udp_server_options_t o = {
			.address      = options->address,
			.port              = options->port,
			.seed              = options->seed,
			.broadcast_execute = options->broadcast_execute,
			.devices           = options->devices,
			.device_count      = options->device_count,
			.obs               = &endpoint->obs,
		};

		rc = rtu_udp_server_init(&endpoint->rtu_udp, &o);
	} break;
	case ELK_TRANSPORT_RTU_TCP:
	{
		rtu_tcp_server_options_t o = {
			.address      = options->address,
			.port              = options->port,
			.seed              = options->seed,
			.idle_timeout_ms   = options->idle_timeout_ms,
			.frame_gap_ms      = options->frame_gap_ms,
			.baud              = options->baud,
			.broadcast_execute = options->broadcast_execute,
			.devices           = options->devices,
			.device_count      = options->device_count,
			.obs               = &endpoint->obs,
		};

		rc = rtu_tcp_server_init(&endpoint->rtu_tcp, &o);
	} break;
	case ELK_TRANSPORT_ASCII_TCP:
	{
		ascii_tcp_server_options_t o = {
			.address    = options->address,
			.port            = options->port,
			.seed            = options->seed,
			.idle_timeout_ms = options->idle_timeout_ms,
			.devices         = options->devices,
			.device_count    = options->device_count,
			.obs             = &endpoint->obs,
		};

		rc = ascii_tcp_server_init(&endpoint->ascii_tcp, &o);
	} break;
	case ELK_TRANSPORT_RTU_PTY:
	case ELK_TRANSPORT_RTU_DEVICE:
	case ELK_TRANSPORT_RTU_FD:
	{
		rtu_server_options_t o = {
			.seed              = options->seed,
			.frame_gap_ms      = options->frame_gap_ms,
			.baud              = options->baud,
			.strict_t15        = options->strict_t15,
			.char_timing       = options->char_timing,
			.broadcast_execute = options->broadcast_execute,
			.rs485             = options->rs485,
			.char_bits         = serial_char_bits(8, options->parity, options->stop_bits),
			.devices           = options->devices,
			.device_count      = options->device_count,
			.obs               = &endpoint->obs,
		};

		if (options->transport != ELK_TRANSPORT_RTU_FD)
		{
			fd = os_serial_open(options->transport == ELK_TRANSPORT_RTU_PTY, "RTU",
					    options->path, options->baud, 8, options->parity,
					    options->stop_bits, &endpoint->slave_fd,
					    endpoint->pty_name, sizeof(endpoint->pty_name));
			if (fd < 0)
				return ELK_ERR_SERIAL;
			endpoint->fd = fd;
			if (options->transport == ELK_TRANSPORT_RTU_DEVICE &&
			    !endpoint_open_rs485(endpoint, options))
				return ELK_ERR_SERIAL;
			/* PTY master/slave have no real UART baud; only auto-detect on real tty devices. */
			if (o.baud == 0 && options->transport == ELK_TRANSPORT_RTU_DEVICE)
				o.baud = os_serial_baud(fd);
			if (o.char_timing &&
			    options->transport == ELK_TRANSPORT_RTU_DEVICE &&
			    !os_serial_low_latency(fd))
				LOG_WARN("RTU: no low-latency mode on %s; characters are dated as late as the driver delivers them",
					 options->path);
		}
		else if (!os_serial_fd_supported())
		{
			fprintf(stderr, "RTU fd mode is not supported on this platform\n");
			return ELK_ERR_UNSUPPORTED;
		}
		if (o.char_timing &&
		    o.baud == 0)
		{
			fprintf(stderr, "RTU: character timing needs a known baud rate\n");
			return ELK_ERR_INVALID;
		}
		o.fd = fd;
		rc = rtu_server_init(&endpoint->rtu, &o);
	} break;
	case ELK_TRANSPORT_ASCII_PTY:
	case ELK_TRANSPORT_ASCII_DEVICE:
	case ELK_TRANSPORT_ASCII_FD:
	{
		ascii_server_options_t o = {
			.seed         = options->seed,
			.baud         = options->baud,
			.rs485        = options->rs485,
			.char_bits    = serial_char_bits(options->data_bits, options->parity, options->stop_bits),
			.devices      = options->devices,
			.device_count = options->device_count,
			.obs          = &endpoint->obs,
		};

		if (options->transport != ELK_TRANSPORT_ASCII_FD)
		{
			/* Baud sets only the serial line speed here; it never affects ASCII framing. */
			fd = os_serial_open(options->transport == ELK_TRANSPORT_ASCII_PTY, "ASCII",
					    options->path, options->baud, options->data_bits,
					    options->parity, options->stop_bits, &endpoint->slave_fd,
					    endpoint->pty_name, sizeof(endpoint->pty_name));
			if (fd < 0)
				return ELK_ERR_SERIAL;
			endpoint->fd = fd;
			if (options->transport == ELK_TRANSPORT_ASCII_DEVICE &&
			    !endpoint_open_rs485(endpoint, options))
				return ELK_ERR_SERIAL;
			if (o.baud == 0 && options->transport == ELK_TRANSPORT_ASCII_DEVICE)
				o.baud = os_serial_baud(fd);
		}
		else if (!os_serial_fd_supported())
		{
			fprintf(stderr, "ASCII fd mode is not supported on this platform\n");
			return ELK_ERR_UNSUPPORTED;
		}
		o.fd = fd;
		rc = ascii_server_init(&endpoint->ascii, &o);
	} break;
	default: { INVALID_CODE_PATH; } break;
	}
	if (rc != ELK_OK)
		endpoint_close(endpoint);
	else
	{
		endpoint->obs.ready = true;
		endpoint_health(endpoint, os_now_ms(), NULL, 0);
	}
	return rc;
}

u32
endpoint_arena_bytes(void)
{
	/* The transport, metrics and control state live in the struct; the listeners do not use the arena. */
	return sizeof(endpoint_t);
}

elk_result_t
endpoint_init(endpoint_t* endpoint, const endpoint_options_t* options)
{
	elk_result_t rc = endpoint_open(endpoint, options);

	log_set_prefix(NULL);
	return rc;
}

static inline s32
step_transport(endpoint_t* endpoint, s32 max_wait_ms)
{
	switch (endpoint->transport)
	{
	case ELK_TRANSPORT_TCP: { return tcp_server_step(&endpoint->tcp, max_wait_ms); } break;
	case ELK_TRANSPORT_UDP: { return udp_server_step(&endpoint->udp, max_wait_ms); } break;
	case ELK_TRANSPORT_ASCII_UDP: { return ascii_udp_server_step(&endpoint->ascii_udp, max_wait_ms); } break;
	case ELK_TRANSPORT_RTU_UDP: { return rtu_udp_server_step(&endpoint->rtu_udp, max_wait_ms); } break;
	case ELK_TRANSPORT_RTU_TCP: { return rtu_tcp_server_step(&endpoint->rtu_tcp, max_wait_ms); } break;
	case ELK_TRANSPORT_ASCII_TCP: { return ascii_tcp_server_step(&endpoint->ascii_tcp, max_wait_ms); } break;
	case ELK_TRANSPORT_RTU_PTY:
	case ELK_TRANSPORT_RTU_DEVICE:
	case ELK_TRANSPORT_RTU_FD: { return rtu_server_step(&endpoint->rtu, max_wait_ms); } break;
	case ELK_TRANSPORT_ASCII_PTY:
	case ELK_TRANSPORT_ASCII_DEVICE:
	case ELK_TRANSPORT_ASCII_FD: { return ascii_server_step(&endpoint->ascii, max_wait_ms); } break;
	default: { return ELK_STEP_ERROR; } break;
	}
}

s32
endpoint_step(endpoint_t* endpoint, s32 max_wait_ms)
{
	s32 rc;

	log_set_prefix(endpoint->id);
	rc = step_transport(endpoint, max_wait_ms);
	log_set_prefix(NULL);
	endpoint_health(endpoint, os_now_ms(), NULL, 0);
	return rc;
}

elk_state_t
endpoint_health(endpoint_t* endpoint, u64 now_ms, char* detail, u32 cap)
{
	elk_state_t	state;
	const char*	text = "";

	if (endpoint->obs.ready)
		state = ELK_STATE_UP;
	else if (endpoint->obs.link.restart.down)
	{
		state = ELK_STATE_DOWN;
		text  = "closed by a restart fault";
	}
	else if (endpoint->health.state == ELK_STATE_STARTING)
		state = ELK_STATE_STARTING;
	else
	{
		state = ELK_STATE_STOPPED;
		text  = "stopped";
	}
	health_note(&endpoint->health, state, now_ms);
	if (detail &&
	    cap > 0)
		snprintf(detail, cap, "%s", text);
	return state;
}

/* Steps every endpoint that has not finished, in the current phase of the group. */
static s32
group_pass(endpoint_t** endpoints, u32 count, net_poll_group_t* group, s32 max_wait_ms)
{
	u32	live   = 0;
	s32	result = ELK_STEP_CONTINUE;

	for (u32 i = 0; i < count; i++)
	{
		endpoint_t* s = endpoints[i];

		if (!s ||
		    s->done)
			continue;
		s->obs.group = group;
		switch (endpoint_step(s, max_wait_ms))
		{
		case ELK_STEP_DONE: { s->done = true; } break;
		case ELK_STEP_ERROR: { result = ELK_STEP_ERROR; } break;
		default: { live++; } break;
		}
		s->obs.group = NULL;
	}
	if (result == ELK_STEP_ERROR)
		return result;
	return live ? ELK_STEP_CONTINUE : ELK_STEP_DONE;
}

s32
endpoint_group_gather(endpoint_t** endpoints, u32 count, net_poll_group_t* group, s32 max_wait_ms)
{
	group->phase      = NET_POLL_GATHER;
	group->count      = 0;
	group->timeout_ms = -1;
	return group_pass(endpoints, count, group, max_wait_ms);
}

s32
endpoint_group_replay(endpoint_t** endpoints, u32 count, net_poll_group_t* group)
{
	group->phase = NET_POLL_REPLAY;
	return group_pass(endpoints, count, group, 0);
}

void
endpoint_stop(endpoint_t* endpoint)
{
	endpoint->obs.ready = false;
	switch (endpoint->transport)
	{
	case ELK_TRANSPORT_TCP: { tcp_server_stop(&endpoint->tcp); } break;
	case ELK_TRANSPORT_UDP: { udp_server_stop(&endpoint->udp); } break;
	case ELK_TRANSPORT_ASCII_UDP: { ascii_udp_server_stop(&endpoint->ascii_udp); } break;
	case ELK_TRANSPORT_RTU_UDP: { rtu_udp_server_stop(&endpoint->rtu_udp); } break;
	case ELK_TRANSPORT_RTU_TCP: { rtu_tcp_server_stop(&endpoint->rtu_tcp); } break;
	case ELK_TRANSPORT_ASCII_TCP: { ascii_tcp_server_stop(&endpoint->ascii_tcp); } break;
	case ELK_TRANSPORT_RTU_PTY:
	case ELK_TRANSPORT_RTU_DEVICE:
	case ELK_TRANSPORT_RTU_FD: { rtu_server_stop(&endpoint->rtu); } break;
	case ELK_TRANSPORT_ASCII_PTY:
	case ELK_TRANSPORT_ASCII_DEVICE:
	case ELK_TRANSPORT_ASCII_FD: { ascii_server_stop(&endpoint->ascii); } break;
	default: { INVALID_CODE_PATH; } break;
	}
}

void
endpoint_close(endpoint_t* endpoint)
{
	log_set_prefix(endpoint->id);
	switch (endpoint->transport)
	{
	case ELK_TRANSPORT_TCP: { tcp_server_close(&endpoint->tcp); } break;
	case ELK_TRANSPORT_UDP: { udp_server_close(&endpoint->udp); } break;
	case ELK_TRANSPORT_ASCII_UDP: { ascii_udp_server_close(&endpoint->ascii_udp); } break;
	case ELK_TRANSPORT_RTU_UDP: { rtu_udp_server_close(&endpoint->rtu_udp); } break;
	case ELK_TRANSPORT_RTU_TCP: { rtu_tcp_server_close(&endpoint->rtu_tcp); } break;
	case ELK_TRANSPORT_ASCII_TCP: { ascii_tcp_server_close(&endpoint->ascii_tcp); } break;
	case ELK_TRANSPORT_RTU_PTY:
	case ELK_TRANSPORT_RTU_DEVICE:
	case ELK_TRANSPORT_RTU_FD: { rtu_server_close(&endpoint->rtu); } break;
	case ELK_TRANSPORT_ASCII_PTY:
	case ELK_TRANSPORT_ASCII_DEVICE:
	case ELK_TRANSPORT_ASCII_FD: { ascii_server_close(&endpoint->ascii); } break;
	default: { INVALID_CODE_PATH; } break;
	}
	net_obs_close(&endpoint->obs);
	if (endpoint->slave_fd >= 0)
		os_serial_close(endpoint->slave_fd);
	if (endpoint->fd >= 0)
		os_serial_close(endpoint->fd);
	endpoint->slave_fd = -1;
	endpoint->fd       = -1;
	log_set_prefix(NULL);
}

u16
endpoint_port(const endpoint_t* endpoint)
{
	switch (endpoint->transport)
	{
	case ELK_TRANSPORT_TCP: { return endpoint->tcp.stream.bind.port; } break;
	case ELK_TRANSPORT_RTU_TCP: { return endpoint->rtu_tcp.stream.bind.port; } break;
	case ELK_TRANSPORT_ASCII_TCP: { return endpoint->ascii_tcp.stream.bind.port; } break;
	case ELK_TRANSPORT_UDP: { return endpoint->udp.dgram.bind.port; } break;
	case ELK_TRANSPORT_RTU_UDP: { return endpoint->rtu_udp.dgram.bind.port; } break;
	case ELK_TRANSPORT_ASCII_UDP: { return endpoint->ascii_udp.dgram.bind.port; } break;
	case ELK_TRANSPORT_RTU_PTY:
	case ELK_TRANSPORT_RTU_DEVICE:
	case ELK_TRANSPORT_RTU_FD:
	case ELK_TRANSPORT_ASCII_PTY:
	case ELK_TRANSPORT_ASCII_DEVICE:
	case ELK_TRANSPORT_ASCII_FD: { return 0; } break;
	default: { INVALID_CODE_PATH; } break;
	}
	return 0;
}

u16
endpoint_http_port(const endpoint_t* endpoint)
{
	return os_socket_valid(endpoint->obs.http.listen_fd) ? os_socket_port(endpoint->obs.http.listen_fd) : 0;
}

const char*
endpoint_pty_name(const endpoint_t* endpoint)
{
	return endpoint->slave_fd >= 0 ? endpoint->pty_name : NULL;
}

elk_result_t
endpoint_serve(endpoint_t* endpoint)
{
	s32 rc;

	while ((rc = endpoint_step(endpoint, -1)) == ELK_STEP_CONTINUE)
		;
	endpoint_close(endpoint);
	return rc == ELK_STEP_ERROR ? ELK_ERR_IO : ELK_OK;
}

elk_result_t
endpoint_run(endpoint_t* endpoint, const endpoint_options_t* options)
{
	elk_result_t rc = endpoint_init(endpoint, options);

	return rc != ELK_OK ? rc : endpoint_serve(endpoint);
}

bool
endpoint_check_tls(const endpoint_options_t* options, net_tls_ctx_t* tls)
{
	if (!options->tls_enabled)
		return true;
	memset(tls, 0, sizeof(*tls));
	if (!net_tls_ctx_init(tls, &options->tls))
		return false;
	net_tls_ctx_close(tls);
	return true;
}

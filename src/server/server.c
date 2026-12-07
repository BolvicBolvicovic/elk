/**
 * @file
 * @brief Transport-independent server facade: opens PTYs and serial devices and drives the selected transport.
 */
#include "server/server.h"
#include "os/os_error.h"
#include "os/os_time.h"
#include "os/os_wait.h"
#include "util/log.h"
#include "util/serial_rts.h"
#include <stdio.h>
#include <string.h>

_Static_assert((int)NET_OBS_MAX_DEVICES == (int)SERVER_MAX_DEVICES, "metrics keep one slot per device");

/* Link kind of a fault kind; false for kinds a link cannot have. */
static bool
link_kind(fault_kind_t kind, net_link_kind_t* out)
{
	switch (kind)
	{
	case FAULT_DELAY: { *out = NET_LINK_DELAY; } break;
	case FAULT_DROP: { *out = NET_LINK_DROP; } break;
	case FAULT_DISCONNECT: { *out = NET_LINK_DISCONNECT; } break;
	case FAULT_CORRUPT: { *out = NET_LINK_CORRUPT; } break;
	case FAULT_EXCEPTION:
	case FAULT_RESTART:
	case FAULT_SENSOR_DISCONNECT:
	case FAULT_KIND_COUNT: { return false; } break;
	default: { return false; } break;
	}
	return true;
}

const char*
server_set_fault(server_t* server, fault_kind_t kind, const fault_t* fault)
{
	net_link_fault_t link = { 0 };
	net_link_kind_t	 id;
	const char*	 error;

	if (!link_kind(kind, &id))
		return "a server fault is one of delay, drop, disconnect or corrupt";
	if (kind == FAULT_CORRUPT &&
	    fault->corrupt_mode != FAULT_CORRUPT_PDU &&
	    fault->corrupt_mode != FAULT_CORRUPT_NONE)
		return "a server fault corrupts bytes: only corrupt mode pdu applies";
	error = fault_check(kind, fault, mode_is(server->mode, MODE_TCP), false);
	if (error)
		return error;
	link.percent        = fault->percent;
	link.delay_ms       = fault->delay_ms;
	link.schedule_count = fault->schedule_count;
	link.schedule_id    = fault->schedule_id;
	memcpy(link.schedule, fault->schedule, sizeof(link.schedule));
	net_link_set(&server->obs.link, id, &link, os_now_ms());
	return NULL;
}

bool
server_clear_fault(server_t* server, fault_kind_t kind)
{
	net_link_kind_t id;

	return link_kind(kind, &id) && net_link_clear(&server->obs.link, id);
}

/** @brief Puts the opened serial device into the requested RS-485 mode; on failure closes it and says why. */
static bool
server_open_rs485(server_t* server, const server_options_t* options)
{
	if (options->rs485.mode == RS485_OFF)
		return true;
	if (options->rs485.mode == RS485_RTS ?
	    serial_rts_open(server->fd, &options->rs485) :
	    os_serial_rs485(server->fd, &options->rs485))
		return true;
	fprintf(stderr, "RS-485 %s refused by %s: %s\n", options->rs485.mode == RS485_RTS ? "RTS control" : "mode",
		options->path, os_last_error_text());
	os_serial_close(server->fd);
	server->fd = -1;
	return false;
}

static elk_result_t
server_open(server_t* server, const server_options_t* options)
{
	elk_result_t rc = ELK_OK;
	int fd = options->fd;

	memset(server, 0, sizeof(*server));
	if (options->id)
		snprintf(server->id, sizeof(server->id), "%s", options->id);
	log_set_prefix(server->id);
	server->mode     = options->mode;
	server->fd       = -1;
	server->slave_fd = -1;
	/* The endpoint opens first so a port clash fails start-up like a transport listener. */
	if (net_obs_init(&server->obs, elk_mode_name(options->mode), options->http_bind_address,
			 options->http_port) != 0)
	{
		net_obs_close(&server->obs);
		return ELK_ERR_LISTEN;
	}
	net_link_seed(&server->obs.link, options->seed);
	for (u32 kind = 0; options->faults && kind < FAULT_KIND_COUNT; kind++)
	{
		if ((options->faults->present & FAULT_BIT(kind)) != 0 &&
		    server_set_fault(server, (fault_kind_t)kind, &options->faults->by_kind[kind]))
		{
			net_obs_close(&server->obs);
			return ELK_ERR_INVALID;
		}
	}
	net_obs_modbus_attach(&server->obs, &server->modbus, options->devices, options->device_count);
	if ((options->http_control || options->http_ui) && options->http_bind_address)
	{
		server->control.obs      = &server->obs;
		server->control.modbus   = &server->modbus;
		server->control.tcp_like = mode_is(options->mode, MODE_TCP);
		server->control.mbap     = mode_is(options->mode, MODE_MBAP);
		server->obs.control.handler = proto_control_handle;
		server->obs.control.user    = &server->control;
		server->obs.control.ui      = options->http_ui;
		if (options->http_allowed_hosts)
			snprintf(server->obs.control.allowed_hosts, sizeof(server->obs.control.allowed_hosts), "%s",
				 options->http_allowed_hosts);
		LOG_WARN("HTTP control API enabled on %s:%u: anyone who can reach this port can change "
			 "device state and faults", options->http_bind_address, options->http_port);
	}

	switch (options->mode)
	{
	case ELK_MODE_TCP:
	{
		tcp_server_options_t o = {
			.bind_address             = options->bind_address,
			.port                     = options->port,
			.seed                     = options->seed,
			.idle_timeout_ms          = options->idle_timeout_ms,
			.tls_enabled              = options->tls_enabled,
			.tls_handshake_timeout_ms = options->tls_handshake_timeout_ms,
			.tls                      = options->tls,
			.devices                  = options->devices,
			.device_count             = options->device_count,
			.obs                      = &server->obs,
		};

		rc = tcp_server_init(&server->tcp, &o);
	} break;
	case ELK_MODE_UDP:
	{
		udp_server_options_t o = {
			.bind_address = options->bind_address,
			.port         = options->port,
			.seed         = options->seed,
			.devices      = options->devices,
			.device_count = options->device_count,
			.obs          = &server->obs,
		};

		rc = udp_server_init(&server->udp, &o);
	} break;
	case ELK_MODE_ASCII_UDP:
	{
		ascii_udp_server_options_t o = {
			.bind_address = options->bind_address,
			.port         = options->port,
			.seed         = options->seed,
			.devices      = options->devices,
			.device_count = options->device_count,
			.obs          = &server->obs,
		};

		rc = ascii_udp_server_init(&server->ascii_udp, &o);
	} break;
	case ELK_MODE_RTU_UDP:
	{
		rtu_udp_server_options_t o = {
			.bind_address      = options->bind_address,
			.port              = options->port,
			.seed              = options->seed,
			.broadcast_execute = options->broadcast_execute,
			.devices           = options->devices,
			.device_count      = options->device_count,
			.obs               = &server->obs,
		};

		rc = rtu_udp_server_init(&server->rtu_udp, &o);
	} break;
	case ELK_MODE_RTU_TCP:
	{
		rtu_tcp_server_options_t o = {
			.bind_address      = options->bind_address,
			.port              = options->port,
			.seed              = options->seed,
			.idle_timeout_ms   = options->idle_timeout_ms,
			.frame_gap_ms      = options->frame_gap_ms,
			.baud              = options->baud,
			.broadcast_execute = options->broadcast_execute,
			.devices           = options->devices,
			.device_count      = options->device_count,
			.obs               = &server->obs,
		};

		rc = rtu_tcp_server_init(&server->rtu_tcp, &o);
	} break;
	case ELK_MODE_ASCII_TCP:
	{
		ascii_tcp_server_options_t o = {
			.bind_address    = options->bind_address,
			.port            = options->port,
			.seed            = options->seed,
			.idle_timeout_ms = options->idle_timeout_ms,
			.devices         = options->devices,
			.device_count    = options->device_count,
			.obs             = &server->obs,
		};

		rc = ascii_tcp_server_init(&server->ascii_tcp, &o);
	} break;
	case ELK_MODE_RTU_PTY:
	case ELK_MODE_RTU_DEVICE:
	case ELK_MODE_RTU_FD:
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
			.obs               = &server->obs,
		};

		if (options->mode != ELK_MODE_RTU_FD)
		{
			fd = os_serial_open(options->mode == ELK_MODE_RTU_PTY, "RTU",
					    options->path, options->baud, 8, options->parity,
					    options->stop_bits, &server->slave_fd,
					    server->pty_name, sizeof(server->pty_name));
			if (fd < 0)
				return ELK_ERR_SERIAL;
			server->fd = fd;
			if (options->mode == ELK_MODE_RTU_DEVICE &&
			    !server_open_rs485(server, options))
				return ELK_ERR_SERIAL;
			/* PTY master/slave have no real UART baud; only auto-detect on real tty devices. */
			if (o.baud == 0 && options->mode == ELK_MODE_RTU_DEVICE)
				o.baud = os_serial_baud(fd);
			if (o.char_timing &&
			    options->mode == ELK_MODE_RTU_DEVICE &&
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
		rc = rtu_server_init(&server->rtu, &o);
	} break;
	case ELK_MODE_ASCII_PTY:
	case ELK_MODE_ASCII_DEVICE:
	case ELK_MODE_ASCII_FD:
	{
		ascii_server_options_t o = {
			.seed         = options->seed,
			.baud         = options->baud,
			.rs485        = options->rs485,
			.char_bits    = serial_char_bits(options->data_bits, options->parity, options->stop_bits),
			.devices      = options->devices,
			.device_count = options->device_count,
			.obs          = &server->obs,
		};

		if (options->mode != ELK_MODE_ASCII_FD)
		{
			/* Baud sets only the serial line speed here; it never affects ASCII framing. */
			fd = os_serial_open(options->mode == ELK_MODE_ASCII_PTY, "ASCII",
					    options->path, options->baud, options->data_bits,
					    options->parity, options->stop_bits, &server->slave_fd,
					    server->pty_name, sizeof(server->pty_name));
			if (fd < 0)
				return ELK_ERR_SERIAL;
			server->fd = fd;
			if (options->mode == ELK_MODE_ASCII_DEVICE &&
			    !server_open_rs485(server, options))
				return ELK_ERR_SERIAL;
			if (o.baud == 0 && options->mode == ELK_MODE_ASCII_DEVICE)
				o.baud = os_serial_baud(fd);
		}
		else if (!os_serial_fd_supported())
		{
			fprintf(stderr, "ASCII fd mode is not supported on this platform\n");
			return ELK_ERR_UNSUPPORTED;
		}
		o.fd = fd;
		rc = ascii_server_init(&server->ascii, &o);
	} break;
	default: { INVALID_CODE_PATH; } break;
	}
	if (rc != ELK_OK)
		server_close(server);
	else
		server->obs.ready = true;
	return rc;
}

elk_result_t
server_init(server_t* server, const server_options_t* options)
{
	elk_result_t rc = server_open(server, options);

	log_set_prefix(NULL);
	return rc;
}

static inline s32
step_transport(server_t* server, s32 max_wait_ms)
{
	switch (server->mode)
	{
	case ELK_MODE_TCP: { return tcp_server_step(&server->tcp, max_wait_ms); } break;
	case ELK_MODE_UDP: { return udp_server_step(&server->udp, max_wait_ms); } break;
	case ELK_MODE_ASCII_UDP: { return ascii_udp_server_step(&server->ascii_udp, max_wait_ms); } break;
	case ELK_MODE_RTU_UDP: { return rtu_udp_server_step(&server->rtu_udp, max_wait_ms); } break;
	case ELK_MODE_RTU_TCP: { return rtu_tcp_server_step(&server->rtu_tcp, max_wait_ms); } break;
	case ELK_MODE_ASCII_TCP: { return ascii_tcp_server_step(&server->ascii_tcp, max_wait_ms); } break;
	case ELK_MODE_RTU_PTY:
	case ELK_MODE_RTU_DEVICE:
	case ELK_MODE_RTU_FD: { return rtu_server_step(&server->rtu, max_wait_ms); } break;
	case ELK_MODE_ASCII_PTY:
	case ELK_MODE_ASCII_DEVICE:
	case ELK_MODE_ASCII_FD: { return ascii_server_step(&server->ascii, max_wait_ms); } break;
	default: { return ELK_STEP_ERROR; } break;
	}
}

s32
server_step(server_t* server, s32 max_wait_ms)
{
	s32 rc;

	log_set_prefix(server->id);
	rc = step_transport(server, max_wait_ms);
	log_set_prefix(NULL);
	return rc;
}

s32
server_group_step(server_t** servers, u32 count, net_poll_group_t* group, s32 max_wait_ms)
{
	u32	live   = 0;
	s32	result = ELK_STEP_CONTINUE;
	int	timeout;
	int	rc;

	group->phase      = NET_POLL_GATHER;
	group->count      = 0;
	group->timeout_ms = -1;
	for (u32 i = 0; i < count; i++)
	{
		server_t* s = servers[i];

		if (!s ||
		    s->done)
			continue;
		s->obs.group = group;
		switch (server_step(s, max_wait_ms))
		{
		case ELK_STEP_DONE: { s->done = true; } break;
		case ELK_STEP_ERROR: { result = ELK_STEP_ERROR; } break;
		default: { live++; } break;
		}
	}
	if (live > 0 &&
	    result == ELK_STEP_CONTINUE)
	{
		timeout = group->timeout_ms < 0 ? 1000 : group->timeout_ms;
		if (max_wait_ms >= 0 &&
		    max_wait_ms < timeout)
			timeout = max_wait_ms;
		if (group->lock)
			os_mutex_unlock(group->lock);
		rc = os_wait(group->entries, group->count, timeout);
		if (group->lock)
			os_mutex_lock(group->lock);
		if (rc < 0 &&
		    !os_interrupted())
		{
			LOG_WARN("poll failed: %s", os_last_error_text());
			result = ELK_STEP_ERROR;
		}
		else if (rc >= 0)
		{
			/* Each step runs again and reads the revents of its entries. */
			group->phase = NET_POLL_REPLAY;
			live         = 0;
			for (u32 i = 0; i < count; i++)
			{
				server_t* s = servers[i];

				if (!s ||
				    s->done)
					continue;
				switch (server_step(s, 0))
				{
				case ELK_STEP_DONE: { s->done = true; } break;
				case ELK_STEP_ERROR: { result = ELK_STEP_ERROR; } break;
				default: { live++; } break;
				}
			}
		}
	}
	for (u32 i = 0; i < count; i++)
	{
		if (servers[i])
			servers[i]->obs.group = NULL;
	}
	if (result == ELK_STEP_ERROR)
		return result;
	for (u32 i = 0; i < count; i++)
	{
		if (servers[i] &&
		    !servers[i]->done)
			return ELK_STEP_CONTINUE;
	}
	return ELK_STEP_DONE;
}

void
server_stop(server_t* server)
{
	server->obs.ready = false;
	switch (server->mode)
	{
	case ELK_MODE_TCP: { tcp_server_stop(&server->tcp); } break;
	case ELK_MODE_UDP: { udp_server_stop(&server->udp); } break;
	case ELK_MODE_ASCII_UDP: { ascii_udp_server_stop(&server->ascii_udp); } break;
	case ELK_MODE_RTU_UDP: { rtu_udp_server_stop(&server->rtu_udp); } break;
	case ELK_MODE_RTU_TCP: { rtu_tcp_server_stop(&server->rtu_tcp); } break;
	case ELK_MODE_ASCII_TCP: { ascii_tcp_server_stop(&server->ascii_tcp); } break;
	case ELK_MODE_RTU_PTY:
	case ELK_MODE_RTU_DEVICE:
	case ELK_MODE_RTU_FD: { rtu_server_stop(&server->rtu); } break;
	case ELK_MODE_ASCII_PTY:
	case ELK_MODE_ASCII_DEVICE:
	case ELK_MODE_ASCII_FD: { ascii_server_stop(&server->ascii); } break;
	default: { INVALID_CODE_PATH; } break;
	}
}

void
server_close(server_t* server)
{
	log_set_prefix(server->id);
	switch (server->mode)
	{
	case ELK_MODE_TCP: { tcp_server_close(&server->tcp); } break;
	case ELK_MODE_UDP: { udp_server_close(&server->udp); } break;
	case ELK_MODE_ASCII_UDP: { ascii_udp_server_close(&server->ascii_udp); } break;
	case ELK_MODE_RTU_UDP: { rtu_udp_server_close(&server->rtu_udp); } break;
	case ELK_MODE_RTU_TCP: { rtu_tcp_server_close(&server->rtu_tcp); } break;
	case ELK_MODE_ASCII_TCP: { ascii_tcp_server_close(&server->ascii_tcp); } break;
	case ELK_MODE_RTU_PTY:
	case ELK_MODE_RTU_DEVICE:
	case ELK_MODE_RTU_FD: { rtu_server_close(&server->rtu); } break;
	case ELK_MODE_ASCII_PTY:
	case ELK_MODE_ASCII_DEVICE:
	case ELK_MODE_ASCII_FD: { ascii_server_close(&server->ascii); } break;
	default: { INVALID_CODE_PATH; } break;
	}
	net_obs_close(&server->obs);
	if (server->slave_fd >= 0)
		os_serial_close(server->slave_fd);
	if (server->fd >= 0)
		os_serial_close(server->fd);
	server->slave_fd = -1;
	server->fd       = -1;
	log_set_prefix(NULL);
}

const char*
server_pty_name(const server_t* server)
{
	return server->slave_fd >= 0 ? server->pty_name : NULL;
}

elk_result_t
server_serve(server_t* server)
{
	s32 rc;

	while ((rc = server_step(server, -1)) == ELK_STEP_CONTINUE)
		;
	server_close(server);
	return rc == ELK_STEP_ERROR ? ELK_ERR_IO : ELK_OK;
}

elk_result_t
server_run(server_t* server, const server_options_t* options)
{
	elk_result_t rc = server_init(server, options);

	return rc != ELK_OK ? rc : server_serve(server);
}

bool
server_check_tls(const server_options_t* options, net_tls_ctx_t* tls)
{
	if (!options->tls_enabled)
		return true;
	memset(tls, 0, sizeof(*tls));
	if (!net_tls_ctx_init(tls, &options->tls))
		return false;
	net_tls_ctx_close(tls);
	return true;
}

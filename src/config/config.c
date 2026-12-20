/**
 * @file
 * @brief Loads a Scheme config file into devices and endpoint settings.
 */
#include "config/config.h"
#include "util/name.h"
#include "util/mqtt_wire.h"
#include "config/config_fault.h"
#include "config/config_device.h"
#include "config/config_machine.h"
#include "config/config_remote.h"
#include "device/machine.h"
#include "os/os_serial.h"
#include "os/os_socket.h"
#include "os/os_time.h"
#include "util/name.h"
#include "util/rs485.h"
#include "vlib/macros.h"
#include <ctype.h>
#include <stdio.h>
#include "util/log.h"
#include <string.h>

#if WITH_TLS
static const char* const TLS_VERSION_NAMES[] = { [ELK_TLS_1_2] = "tls1.2", [ELK_TLS_1_3] = "tls1.3" };
#endif

static void
config_endpoint_defaults(config_endpoint_t* ep)
{
	memset(ep, 0, sizeof(*ep));
	ep->options.link.tcp.address                  = "127.0.0.1";
	ep->options.link.tcp.port                     = ENDPOINT_DEFAULT_PORT;
	ep->options.http_port                         = ENDPOINT_DEFAULT_HTTP_PORT;
	ep->options.link.tcp.tls.handshake_timeout_ms = ENDPOINT_DEFAULT_TLS_HANDSHAKE_TIMEOUT_MS;
}

/** @brief Stores a copy of `value` in `arena`; the options keep the pointer. */
static bool
copy_text(form_ctx_t* ctx, arena_t* arena, const char* value, const char** out)
{
	size_t	len = strlen(value);
	char*	copy = ARENA_PUSH_ARRAY(arena, char, len + 1);

	if (!copy)
		return form_fail(ctx, "out of memory while reading an endpoint");
	memcpy(copy, value, len + 1);
	*out = copy;
	return true;
}

#if WITH_TLS
static inline bool
check_tls_path(form_ctx_t* ctx, const char* key, const char* value)
{
	if (!value[0])
		return form_fail(ctx, "tls: %s path must not be empty", key);
	if (strlen(value) >= ENDPOINT_TLS_PATH_MAX)
		return form_fail(ctx, "tls: %s path is too long (max %d characters)",
				 key, ENDPOINT_TLS_PATH_MAX - 1);
	return true;
}

static bool
parse_tls(form_ctx_t* ctx, s7_pointer options, arena_t* arena, config_endpoint_t* ep)
{
	static const char* const keys[] = {
		"certificate", "private-key", "ca-certificate", "handshake-timeout-ms",
		"require-client-certificate", "min-version", "tls1-2-ciphers",
		"tls1-3-ciphersuites"
	};
	const char*	certificate = NULL;
	const char*	private_key = NULL;
	const char*	ca_certificate = NULL;
	const char*	ciphers = NULL;
	const char*	ciphersuites = NULL;
	bool		require_client = true;
	u32		version = ELK_TLS_1_2;
	s64		handshake_timeout = ENDPOINT_DEFAULT_TLS_HANDSHAKE_TIMEOUT_MS;

	if (!form_check_keys(ctx, options, keys, ARRAY_COUNT(keys), "tls"))
		return false;
	if (!form_need(ctx, options, "certificate", "tls") ||
	    !form_need(ctx, options, "private-key", "tls"))
		return false;

	if (!form_opt_string(ctx, options, "certificate", &certificate) ||
	    !form_opt_string(ctx, options, "private-key", &private_key) ||
	    !form_opt_string(ctx, options, "ca-certificate", &ca_certificate) ||
	    !form_opt_string(ctx, options, "tls1-2-ciphers", &ciphers) ||
	    !form_opt_string(ctx, options, "tls1-3-ciphersuites", &ciphersuites))
		return false;

	if (!check_tls_path(ctx, "certificate", certificate) ||
	    !check_tls_path(ctx, "private-key", private_key))
		return false;
	if (ca_certificate && !check_tls_path(ctx, "ca-certificate", ca_certificate))
		return false;

	if (ciphers)
	{
		if (!ciphers[0])
			return form_fail(ctx, "tls: tls1-2-ciphers must not be empty");
		if (strlen(ciphers) >= ENDPOINT_TLS_CIPHER_MAX)
			return form_fail(ctx, "tls: tls1-2-ciphers is too long (max %d characters)",
					 ENDPOINT_TLS_CIPHER_MAX - 1);
	}
	if (ciphersuites)
	{
		if (!ciphersuites[0])
			return form_fail(ctx, "tls: tls1-3-ciphersuites must not be empty");
		if (strlen(ciphersuites) >= ENDPOINT_TLS_CIPHER_MAX)
			return form_fail(ctx, "tls: tls1-3-ciphersuites is too long (max %d characters)",
					 ENDPOINT_TLS_CIPHER_MAX - 1);
	}

	if (!form_opt_int(ctx, options, "handshake-timeout-ms", 1, 86400000, &handshake_timeout))
		return false;
	if (!form_opt_bool(ctx, options, "require-client-certificate", &require_client))
		return false;
	if (!form_opt_choice(ctx, options, "min-version", TLS_VERSION_NAMES,
			     ARRAY_COUNT(TLS_VERSION_NAMES), &version))
		return false;
	if (require_client && !ca_certificate)
		return form_fail(ctx, "tls: ca-certificate is required when client certificates are required");

	if (!copy_text(ctx, arena, certificate, &ep->options.link.tcp.tls.certificate) ||
	    !copy_text(ctx, arena, private_key, &ep->options.link.tcp.tls.private_key) ||
	    (ca_certificate && !copy_text(ctx, arena, ca_certificate, &ep->options.link.tcp.tls.ca_certificate)) ||
	    (ciphers && !copy_text(ctx, arena, ciphers, &ep->options.link.tcp.tls.ciphers_1_2)) ||
	    (ciphersuites && !copy_text(ctx, arena, ciphersuites, &ep->options.link.tcp.tls.ciphersuites_1_3)))
		return false;
	ep->options.link.tcp.tls.enabled                    = true;
	ep->options.link.tcp.tls.optional_client_certificate = !require_client;
	ep->options.link.tcp.tls.min_version                = (elk_tls_version_t)version;
	ep->options.link.tcp.tls.handshake_timeout_ms       = (u32)handshake_timeout;
	return true;
}
#endif

/* (http (port N) (address "ADDR") (control on) (ui on) (allowed-host "NAME")...): the health, readiness,
 * Prometheus, optional control and web UI endpoint, any transport. */
static bool
parse_http(form_ctx_t* ctx, s7_pointer options, arena_t* arena, config_endpoint_t* ep)
{
	static const char* const keys[] = { "port", "address", "control", "ui", "allowed-host" };
	s64		port = ENDPOINT_DEFAULT_HTTP_PORT;
	const char*	address = NULL;
	bool		control = false;
	bool		ui = false;
	char		hosts[256] = "";
	u32		host_count = 0;

	if (!form_check_keys_repeat(ctx, options, keys, ARRAY_COUNT(keys), "http", "allowed-host") ||
	    !form_opt_int(ctx, options, "port", 1, 65535, &port) ||
	    !form_opt_string(ctx, options, "address", &address) ||
	    !form_opt_bool(ctx, options, "control", &control) ||
	    !form_opt_bool(ctx, options, "ui", &ui))
		return false;
	for (s7_pointer p = options; s7_is_pair(p); p = s7_cdr(p))
	{
		const char*	head = form_head_name(s7_car(p));
		const char*	name = NULL;

		if (!head || strcmp(head, "allowed-host") != 0)
			continue;
		if (!form_get_string(ctx, s7_car(p), &name))
			return false;
		if (++host_count > 8)
			return form_fail(ctx, "http: at most 8 allowed-host names");
		if (!name[0] ||
		    strlen(name) + strlen(hosts) + 2 > sizeof(hosts) ||
		    !name_label_ok(name, UINT32_MAX))
			return form_fail(ctx, "http: allowed-host '%s' must be a host name of letters, digits, '.', '-' and '_' "
					 "(no port, at most %u characters in all)", name, (u32)sizeof(hosts) - 1);
		sprintf(hosts + strlen(hosts), "%s%s", hosts[0] ? "," : "", name);
	}
	if (address && strlen(address) >= ENDPOINT_BIND_MAX)
		return form_fail(ctx, "http: address is too long (max %d characters)", ENDPOINT_BIND_MAX - 1);
	if (address &&
	    !os_ip_is_literal(address) &&
	    !os_host_name_valid(address))
		return form_fail(ctx, "http: address '%s' is not an IPv4 or IPv6 address or a host name "
				 "(letters, digits, '.', '-' and '_')", address);
	if (!copy_text(ctx, arena, address ? address : "127.0.0.1", &ep->options.http_address) ||
	    (hosts[0] && !copy_text(ctx, arena, hosts, &ep->options.http_allowed_hosts)))
		return false;
	ep->options.http_port    = (u16)port;
	ep->options.http_control = control || ui;
	ep->options.http_ui      = ui;
	return true;
}

/* The keys of an (endpoint ...) form that depend on its link and framing, as the combined transport had them:
 * the key names are the same, but the ones of the framing (frame-gap-ms, strict-t15, char-timing, broadcast-execute,
 * and the baud RTU timing uses on a TCP link) are written inside (modbus rtu ...). */
static const char* const TCP_KEYS[] = { "port", "address", "seed", "idle-timeout-ms", "tls" };
static const char* const UDP_KEYS[] = { "port", "address", "seed" };
static const char* const RTU_UDP_KEYS[] = { "port", "address", "seed", "broadcast-execute" };
static const char* const ASCII_TCP_KEYS[] = { "port", "address", "seed", "idle-timeout-ms" };
static const char* const RTU_TCP_KEYS[] = { "port", "address", "seed", "idle-timeout-ms", "baud", "frame-gap-ms", "broadcast-execute" };
static const char* const RTU_SERIAL_KEYS[] = { "seed", "baud", "frame-gap-ms", "strict-t15", "char-timing", "broadcast-execute", "parity", "stop-bits" };
static const char* const ASCII_SERIAL_KEYS[] = { "seed", "baud", "data-bits", "parity", "stop-bits" };
static const char* const RTU_DEVICE_KEYS[] = { "seed", "baud", "frame-gap-ms", "strict-t15", "char-timing", "broadcast-execute", "parity", "stop-bits", "rs485", "rts-active", "rts-delay-before-us", "rts-delay-after-us" };
static const char* const ASCII_DEVICE_KEYS[] = { "seed", "baud", "data-bits", "parity", "stop-bits", "rs485", "rts-active", "rts-delay-before-us", "rts-delay-after-us" };

/** @brief The keys each transport accepts (see above); the host-only fd transports accept none. */
static const struct
{
	const char* const*	keys;
	u32			count;
} TRANSPORT_KEYS[TRANSPORT_COUNT] = {
	[XPORT_TCP]          = { TCP_KEYS,          ARRAY_COUNT(TCP_KEYS) },
	[XPORT_MQTT]         = { TCP_KEYS,          ARRAY_COUNT(TCP_KEYS) },
	[XPORT_UDP]          = { UDP_KEYS,          ARRAY_COUNT(UDP_KEYS) },
	[XPORT_ASCII_UDP]    = { UDP_KEYS,          ARRAY_COUNT(UDP_KEYS) },
	[XPORT_RTU_UDP]      = { RTU_UDP_KEYS,      ARRAY_COUNT(RTU_UDP_KEYS) },
	[XPORT_ASCII_TCP]    = { ASCII_TCP_KEYS,    ARRAY_COUNT(ASCII_TCP_KEYS) },
	[XPORT_RTU_TCP]      = { RTU_TCP_KEYS,      ARRAY_COUNT(RTU_TCP_KEYS) },
	[XPORT_RTU_PTY]      = { RTU_SERIAL_KEYS,   ARRAY_COUNT(RTU_SERIAL_KEYS) },
	[XPORT_RTU_DEVICE]   = { RTU_DEVICE_KEYS,   ARRAY_COUNT(RTU_DEVICE_KEYS) },
	[XPORT_ASCII_PTY]    = { ASCII_SERIAL_KEYS, ARRAY_COUNT(ASCII_SERIAL_KEYS) },
	[XPORT_ASCII_DEVICE] = { ASCII_DEVICE_KEYS, ARRAY_COUNT(ASCII_DEVICE_KEYS) },
};

/** @brief The keys that belong inside the (modbus ...) form. `baud` is one only on a TCP link (on a serial line it is the line speed, a key of the endpoint). */
static const char* const MODBUS_FORM_KEYS[] = { "frame-gap-ms", "strict-t15", "char-timing", "broadcast-execute", "baud" };

static inline bool
modbus_form_key(const char* key, bool tcp_link)
{
	for (u32 i = 0; i < ARRAY_COUNT(MODBUS_FORM_KEYS); i++)
	{
		if (strcmp(key, MODBUS_FORM_KEYS[i]) != 0)
			continue;
		return strcmp(key, "baud") != 0 || tcp_link;
	}
	return false;
}

/**
 * @brief Reads `(link NAME)` and `(modbus FRAMING OPTION ...)` or `(mqtt OPTION ...)` of an endpoint into the transport they name.
 *
 * @p modbus_options receives the options after the framing (NULL when there is no (modbus ...) form); @p mqtt_options
 * those of an (mqtt ...) form, which an endpoint takes instead of (modbus ...).
 */
static bool
parse_transport(form_ctx_t* ctx, s7_pointer options, transport_t* out, s7_pointer* modbus_options,
		s7_pointer* mqtt_options)
{
	static const char* const links[] = { "tcp", "udp", "pty", "serial" };
	static const char* const framings[] = { "mbap", "rtu", "ascii" };
	u32		link = ELK_LINK_TCP;
	u32		framing = ELK_FRAMING_MODBUS_MBAP;
	s7_pointer	form = form_find(ctx, options, "modbus");
	s7_pointer	mqtt_form = form_find(ctx, options, "mqtt");

	*modbus_options = s7_nil(ctx->sc);
	*mqtt_options   = s7_nil(ctx->sc);
	if (!form_opt_choice(ctx, options, "link", links, ARRAY_COUNT(links), &link))
		return false;
	if (!form_is_absent(ctx, form) &&
	    !form_is_absent(ctx, mqtt_form))
		return form_fail(ctx, "endpoint: write (modbus ...) or (mqtt ...), not both");
	if (!form_is_absent(ctx, mqtt_form))
	{
		framing       = ELK_FRAMING_MQTT;
		*mqtt_options = s7_cdr(mqtt_form);
	}
	if (!form_is_absent(ctx, form))
	{
		s7_pointer	name = s7_is_pair(s7_cdr(form)) ? s7_cadr(form) : NULL;
		bool		found = false;

		if (name && s7_is_symbol(name))
		{
			for (u32 i = 0; i < ARRAY_COUNT(framings) && !found; i++)
			{
				if (strcmp(s7_symbol_name(name), framings[i]) == 0)
				{
					framing = i;
					found = true;
				}
			}
		}
		if (!found)
			return form_fail_at(ctx, form, "%s: expected (modbus mbap|rtu|ascii OPTION ...)", form_text(ctx, form));
		*modbus_options = s7_cddr(form);
	}
	if (!transport_from_pair((elk_link_t)link, (elk_framing_t)framing, out) ||
	    !transport_is(*out, TRANSPORT_CONFIG))
		return form_fail(ctx, "endpoint: framing %s is not valid on link %s", elk_framing_name((elk_framing_t)framing),
				 links[link]);
	return true;
}

/** @brief Reads the options of an endpoint's `(mqtt ...)` form: the login its clients must give. */
static bool
parse_mqtt(form_ctx_t* ctx, s7_pointer options, arena_t* arena, config_endpoint_t* ep)
{
	static const char* const keys[] = { "username", "password" };
	const char*	user = NULL;
	const char*	pass = NULL;
	const char*	login;

	if (!form_check_keys(ctx, options, keys, ARRAY_COUNT(keys), "mqtt") ||
	    !form_opt_string(ctx, options, "username", &user) ||
	    !form_opt_string(ctx, options, "password", &pass))
		return false;
	login = mqtt_login_error(user, pass);
	if (login)
		return form_fail(ctx, "mqtt: %s", login);
	if ((user && !copy_text(ctx, arena, user, &ep->options.mqtt.username)) ||
	    (pass && !copy_text(ctx, arena, pass, &ep->options.mqtt.password)))
		return false;
	return true;
}

static bool
parse_endpoint(form_ctx_t* ctx, s7_pointer form, arena_t* arena, config_endpoint_t* ep)
{
	FORM_SCOPE(ctx, form);
	static const char* const keys[] = { "link", "modbus", "mqtt", "path", "port", "address", "seed", "idle-timeout-ms", "frame-gap-ms", "baud", "strict-t15", "char-timing", "broadcast-execute", "data-bits", "parity", "stop-bits", "rs485", "rts-active", "rts-delay-before-us", "rts-delay-after-us", "tls", "http", "fault" };
	s7_pointer	options           = s7_cddr(form);
	s7_pointer	modbus_options    = s7_nil(ctx->sc);
	s7_pointer	mqtt_options      = s7_nil(ctx->sc);
	s64		port              = ENDPOINT_DEFAULT_PORT;
	s64		seed              = 0;
	s64		idle              = 0;
	s64		frame             = 0;
	s64		baud              = 0;
	s64		data_bits         = 8;
	s64		stop_bits         = 1;
	parity_t	parity            = PARITY_NONE;
	os_rs485_t	rs485             = rs485_from_public(&(elk_rs485_options_t){ 0 });
	transport_t	transport         = XPORT_TCP;
	bool		strict_t15        = false;
	bool		char_timing       = false;
	bool		broadcast_execute = false;
	const char*	address              = NULL;
	const char*	path              = NULL;
	const char*	id                = NULL;
#if WITH_TLS
	s7_pointer	tls_form;
#endif
	bool		port_given        = false;
	const char*	address_copy      = NULL;
	const char*	path_copy         = NULL;

	if (s7_list_length(ctx->sc, form) < 2 || !s7_is_string(s7_cadr(form)))
		return form_fail(ctx, "%s: expected (endpoint \"NAME\" ...) with the endpoint name in double quotes",
				 form_text(ctx, form));
	id = s7_string(s7_cadr(form));
	if (!name_ok(id, ENDPOINT_ID_MAX))
		return form_fail(ctx, "%s: the endpoint name '%s' must be 1 to %d lowercase letters, digits or '-'",
				 form_text(ctx, form), id, ENDPOINT_ID_MAX - 1);
	if (!copy_text(ctx, arena, id, &ep->options.name))
		return false;

	if (!form_is_absent(ctx, form_find(ctx, options, "show-registers")))
		return form_fail(ctx, "endpoint: show-registers belongs to the context, not an endpoint; write (tui MS) at the top level");
	if (!form_check_keys_repeat(ctx, options, keys, ARRAY_COUNT(keys), "endpoint", "fault"))
		return false;

#if !WITH_TLS
	if (!form_is_absent(ctx, form_find(ctx, options, "tls")))
		return form_fail(ctx, "tls: built without TLS support");
#endif

	if (!parse_transport(ctx, options, &transport, &modbus_options, &mqtt_options) ||
	    (transport == XPORT_MQTT && !parse_mqtt(ctx, mqtt_options, arena, ep)))
		return false;

	if (!form_opt_string(ctx, options, "path", &path))
		return false;

	{
		bool		tcp_link = transport_is(transport, TRANSPORT_TCP);
		static const char* const framing_keys[] = { "frame-gap-ms", "strict-t15", "char-timing", "broadcast-execute", "baud" };

		/* ASCII never executes broadcasts; call that out instead of relying on the generic check below. */
		if (transport_is(transport, TRANSPORT_ASCII) &&
		    (!form_is_absent(ctx, form_find(ctx, modbus_options, "broadcast-execute")) ||
		     !form_is_absent(ctx, form_find(ctx, options, "broadcast-execute"))))
			return form_fail(ctx, "endpoint: broadcast-execute is not valid for transport %s (ASCII never executes unit-0 broadcasts)",
					 transport_name(transport));

		if (s7_is_pair(modbus_options) &&
		    !form_check_keys(ctx, modbus_options, framing_keys, ARRAY_COUNT(framing_keys), "modbus"))
			return false;
		for (u32 i = 0; i < ARRAY_COUNT(framing_keys); i++)
		{
			bool	allowed = false;

			if (form_is_absent(ctx, form_find(ctx, modbus_options, framing_keys[i])))
				continue;
			for (u32 j = 0; j < TRANSPORT_KEYS[transport].count; j++)
				allowed = allowed || strcmp(framing_keys[i], TRANSPORT_KEYS[transport].keys[j]) == 0;
			if (!allowed ||
			    (strcmp(framing_keys[i], "baud") == 0 && !tcp_link))
				return form_fail(ctx, "endpoint: %s is not valid for transport %s", framing_keys[i], transport_name(transport));
		}
	}

	/* Check presence, not value: even a default-valued option is rejected when
	 * the transport does not support it. (path) has its own required/forbidden checks below. */
	for (u32 i = 0; i < ARRAY_COUNT(keys); i++)
	{
		bool supported = false;

		if (strcmp(keys[i], "path") == 0 ||
		    strcmp(keys[i], "http") == 0 ||
		    strcmp(keys[i], "fault") == 0 ||
		    strcmp(keys[i], "link") == 0 ||
		    strcmp(keys[i], "modbus") == 0 ||
		    strcmp(keys[i], "mqtt") == 0 ||
		    form_is_absent(ctx, form_find(ctx, options, keys[i])))
			continue;
		for (u32 j = 0; j < TRANSPORT_KEYS[transport].count; j++)
		{
			if (strcmp(keys[i], TRANSPORT_KEYS[transport].keys[j]) != 0)
				continue;
			supported = true;
			break;
		}
		if (!supported)
			return form_fail(ctx, "endpoint: %s is not valid for transport %s", keys[i], transport_name(transport));
	}

	{
		bool tcp_link = transport_is(transport, TRANSPORT_TCP);

		/* The keys of the framing belong inside (modbus ...), the others at the endpoint. */
		for (u32 i = 0; i < ARRAY_COUNT(keys); i++)
		{
			if (!form_is_absent(ctx, form_find(ctx, options, keys[i])) &&
			    modbus_form_key(keys[i], tcp_link))
				return form_fail(ctx, "endpoint: %s is a setting of the framing: write it inside (modbus %s ...)",
						 keys[i], transport_is(transport, TRANSPORT_RTU) ? "rtu" : "FRAMING");
		}
	}

#if WITH_TLS
	tls_form = form_find(ctx, options, "tls");
#endif
	port_given = !form_is_absent(ctx, form_find(ctx, options, "port"));
#if WITH_TLS
	if (!form_is_absent(ctx, tls_form) && !parse_tls(ctx, s7_cdr(tls_form), arena, ep))
		return false;
#endif

	if (!form_opt_int(ctx, options, "port", 1, 65535, &port))
		return false;

	if (!form_is_absent(ctx, form_find(ctx, options, "http")) &&
	    !parse_http(ctx, s7_cdr(form_find(ctx, options, "http")), arena, ep))
		return false;

	for (s7_pointer p = options; s7_is_pair(p); p = s7_cdr(p))
	{
		const char* head = form_head_name(s7_car(p));

		if (!head ||
		    strcmp(head, "fault") != 0)
			continue;
		if (!config_parse_endpoint_fault(ctx, s7_car(p), &ep->faults))
			return false;
	}
	if ((ep->faults.present & FAULT_BIT(FAULT_DISCONNECT)) != 0 &&
	    !transport_is(transport, TRANSPORT_TCP))
		return form_fail(ctx, "endpoint: (fault (kind disconnect)) is not valid for transport %s (TCP-like transports only)",
				 transport_name(transport));

	if (!form_opt_int(ctx, options, "seed", 0, 4294967295LL, &seed))
		return false;

	if (!form_opt_int(ctx, options, "idle-timeout-ms", 0, 86400000, &idle))
		return false;

	if (!form_opt_int(ctx, modbus_options, "frame-gap-ms", 1, 60000, &frame))
		return false;

	if (!form_opt_int(ctx, transport_is(transport, TRANSPORT_TCP) ? modbus_options : options, "baud", 1, 4000000, &baud))
		return false;
	if (baud > 0 && !os_baud_is_standard((u32)baud))
		return form_fail(ctx, "endpoint: baud must be a standard termios rate (e.g. 9600, 19200, 38400, 115200)");

	if (!form_opt_bool(ctx, modbus_options, "strict-t15", &strict_t15))
		return false;

	if (!form_opt_bool(ctx, modbus_options, "char-timing", &char_timing))
		return false;

	if (char_timing &&
	    baud == 0 &&
	    transport == XPORT_RTU_PTY)
		return form_fail(ctx, "endpoint: char-timing needs (baud N) in the rtu-pty transport");

	if (!form_opt_bool(ctx, modbus_options, "broadcast-execute", &broadcast_execute))
		return false;

	if (!form_opt_int(ctx, options, "data-bits", 7, 8, &data_bits))
		return false;

	if (!form_opt_parity(ctx, options, "parity", &parity))
		return false;

	if (!form_opt_int(ctx, options, "stop-bits", 1, 2, &stop_bits))
		return false;

	if (!form_opt_rs485(ctx, options, &rs485))
		return false;

	if (!form_opt_string(ctx, options, "address", &address))
		return false;

	if (address && strlen(address) >= ENDPOINT_BIND_MAX)
		return form_fail(ctx, "endpoint: address is too long (max %d characters)", ENDPOINT_BIND_MAX - 1);

	if (address &&
	    !os_ip_is_literal(address) &&
	    !os_host_name_valid(address))
		return form_fail(ctx, "endpoint: address '%s' is not an IPv4 or IPv6 address or a host name "
				 "(letters, digits, '.', '-' and '_')", address);

	if (transport_is(transport, TRANSPORT_SERIAL) &&
	    !path)
		return form_fail(ctx, "endpoint: (path ...) is required in rtu-device and ascii-device transports");

	if (path &&
	    !transport_is(transport, TRANSPORT_SERIAL))
		return form_fail(ctx, "endpoint: (path ...) is only valid in rtu-device and ascii-device transports");

	if (path && strlen(path) >= ENDPOINT_PATH_MAX)
		return form_fail(ctx, "endpoint: path is too long (max %d characters)", ENDPOINT_PATH_MAX - 1);

	if ((address && !copy_text(ctx, arena, address, &address_copy)) ||
	    (path && !copy_text(ctx, arena, path, &path_copy)))
		return false;

	/* The link and framing of the endpoint; the settings the transport has no use for stay zero. */
	if (!port_given)
		port = transport == XPORT_MQTT ? (ep->options.link.tcp.tls.enabled ? CONFIG_DEFAULT_MQTT_TLS_PORT : CONFIG_DEFAULT_MQTT_PORT) :
			ep->options.link.tcp.tls.enabled ? CONFIG_DEFAULT_TLS_PORT : port;
	if (ep->options.http_address &&
	    ep->options.http_port == port &&
	    transport_is(transport, TRANSPORT_TCP))
		return form_fail(ctx, "http: port %u is already the %s endpoint port", (u32)port,
				 transport == XPORT_MQTT ? "MQTT" : "Modbus");
	{
		elk_tls_options_t tls = ep->options.link.tcp.tls;

		ep->options.link = (elk_link_options_t){ .kind = transport_link(transport) };
		ep->options.framing = transport_framing(transport);
		switch (ep->options.link.kind)
		{
		case ELK_LINK_TCP:
		{
			ep->options.link.tcp.address         = "127.0.0.1";
			ep->options.link.tcp.port            = (u16)port;
			ep->options.link.tcp.idle_timeout_ms = (u32)idle;
			ep->options.link.tcp.tls             = tls;
		} break;
		case ELK_LINK_UDP:
		{
			ep->options.link.udp.address = "127.0.0.1";
			ep->options.link.udp.port    = (u16)port;
		} break;
		case ELK_LINK_PTY:
		case ELK_LINK_SERIAL:
		{
			ep->options.link.serial.data_bits = (u32)data_bits;
			ep->options.link.serial.parity    = (elk_parity_t)parity;
			ep->options.link.serial.stop_bits = (u32)stop_bits;
			ep->options.link.serial.rs485     = rs485_to_public(&rs485);
			ep->options.link.serial.baud      = (u32)baud;
		} break;
		default: { INVALID_CODE_PATH; } break;
		}
	}
	/* The strings were copied before the link was rebuilt; put them in the member they belong to. */
	if (address)
	{
		if (ep->options.link.kind == ELK_LINK_TCP)
			ep->options.link.tcp.address = address_copy;
		else if (ep->options.link.kind == ELK_LINK_UDP)
			ep->options.link.udp.address = address_copy;
	}
	if (ep->options.link.kind == ELK_LINK_SERIAL)
		ep->options.link.serial.path = path_copy;
	ep->options.seed              = (u32)seed;
	ep->options.modbus.frame_gap_ms      = (u32)frame;
	ep->options.modbus.strict_t15        = strict_t15;
	ep->options.modbus.char_timing       = char_timing;
	ep->options.modbus.broadcast_execute = broadcast_execute;
	if (!transport_is(transport, TRANSPORT_STREAM))
		ep->options.modbus.baud = (u32)baud;
	return true;
}

/** @brief Line of the (device ...) form that made `dev`, 0 if unknown. */
static inline s32
device_line(const config_t* config, const device_t* dev)
{
	for (u32 i = 0; i < config->device_count; i++)
	{
		if (config->devices[i] == dev)
			return (s32)config->device_lines[i];
	}
	return 0;
}

/** @brief True if a device with an endpoint list names an endpoint that does not exist. */
static bool
check_device_endpoints(form_ctx_t* ctx, const config_t* config)
{
	for (u32 i = 0; i < config->device_count; i++)
	{
		const device_t* dev = config->devices[i];

		for (u32 k = 0; k < dev->endpoint_count; k++)
		{
			bool found = false;

			for (u32 s = 0; s < config->endpoint_count && !found; s++)
				found = strcmp(config->endpoints[s].options.name, dev->endpoints[k]) == 0;
			if (!found)
				return form_fail_line(ctx, (s32)config->device_lines[i],
						 "device '%s': (endpoints ...) names '%s', but no (endpoint \"%s\") exists",
						 dev->name, dev->endpoints[k], dev->endpoints[k]);
		}
	}
	return true;
}

/** @brief Devices served by endpoint `s`, in file order; returns how many. */
static u32
endpoint_devices(const config_t* config, u32 s, device_t** out)
{
	u32 n = 0;

	for (u32 i = 0; i < config->device_count; i++)
	{
		if (device_bound_to(config->devices[i], config->endpoints[s].options.name))
			out[n++] = config->devices[i];
	}
	return n;
}

/** @brief device_endpoint_fn of a config: false for an MQTT endpoint, which does not address its devices by unit id. */
static bool
endpoint_uses_units(void* user, const char* name)
{
	const config_t*	config = user;

	for (u32 s = 0; s < config->endpoint_count; s++)
	{
		const config_endpoint_t*	ep = &config->endpoints[s];

		if (strcmp(ep->options.name, name) == 0)
			return transport_of(ep->options.link.kind, ep->options.framing) != XPORT_MQTT;
	}
	return true;
}

/** @brief Unit ids, any-unit, RTU/ASCII unit range and fault/transport rules of the devices of each endpoint; an MQTT prefix for a broker's. */
static bool
check_endpoint_devices(form_ctx_t* ctx, const config_t* config)
{
	for (u32 s = 0; s < config->endpoint_count; s++)
	{
		const config_endpoint_t*	ep = &config->endpoints[s];
		device_t*		devs[ENDPOINT_MAX_DEVICES];
		u32			n = endpoint_devices(config, s, devs);
		bool			tcp_like = transport_is(transport_of(ep->options.link.kind, ep->options.framing), TRANSPORT_TCP);
		bool			mqtt = transport_of(ep->options.link.kind, ep->options.framing) == XPORT_MQTT;

		if (n == 0)
			return form_fail_line(ctx, (s32)ep->line, "endpoint '%s' serves no device; add (endpoints \"%s\") to a device",
					 ep->options.name, ep->options.name);
		for (u32 i = 0; i < n; i++)
		{
			/* A broker addresses devices by topic: the prefix is what it needs, and a unit id it does not. */
			if (mqtt &&
			    !devs[i]->mqtt_prefix[0])
				return form_fail_line(ctx, device_line(config, devs[i]),
						 "device '%s': endpoint '%s' is an MQTT broker and serves it, but it has no (id (mqtt \"/PREFIX\")); add one, or list other endpoints with (endpoints ...)",
						 devs[i]->name, ep->options.name);
			/* Clients address devices by unit id, so it is never implied. */
			if (!mqtt &&
			    !devs[i]->has_unit_id)
				return form_fail_line(ctx, device_line(config, devs[i]),
						 "device '%s': endpoint '%s' serves it, but it has no (id (modbus UNIT)); add one, or list other endpoints with (endpoints ...)",
						 devs[i]->name, ep->options.name);
		}
		for (u32 i = 1; i < n && !mqtt; i++)
		{
			const device_t*	same = device_find_unit_conflict(devs, i, devs[i], endpoint_uses_units, (void*)config);

			if (same)
				return form_fail_line(ctx, device_line(config, devs[i]),
						 "devices '%s' and '%s' both use unit-id %u",
						 same->name, devs[i]->name, same->unit_id);
		}
		for (u32 i = 1; i < n && !mqtt; i++)
		{
			const device_t*	any = devs[i]->any_unit ? device_find_any_unit_clash(devs, i, devs[i], endpoint_uses_units, (void*)config) : NULL;

			if (any)
				return form_fail_line(ctx, device_line(config, devs[i]),
						 "devices '%s' and '%s' both set any-unit; only one device may answer every unit id",
						 any->name, devs[i]->name);
		}
		for (u32 i = 0; i < n; i++)
		{
			const device_t*	dev = devs[i];
			u8		id  = dev->unit_id;
			bool		base_checksum =
				(dev->faults.present & FAULT_BIT(FAULT_CORRUPT)) != 0 &&
				dev->faults.by_kind[FAULT_CORRUPT].corrupt_mode == FAULT_CORRUPT_CHECKSUM;
			bool		base_disconnect =
				(dev->faults.present & FAULT_BIT(FAULT_DISCONNECT)) != 0;
			s32		line = device_line(config, dev);

			if (!mqtt &&
			    !transport_unit_ok(transport_of(ep->options.link.kind, ep->options.framing), id))
				return form_fail_line(ctx, line, "device '%s': unit-id %u is not valid for RTU/ASCII (allowed: 1-247; 0 is broadcast, 248-255 reserved)",
						 dev->name, id);
			if (transport_is(transport_of(ep->options.link.kind, ep->options.framing), TRANSPORT_MBAP) &&
			    (base_checksum ||
			     device_machine_corrupt_mode_present(dev, FAULT_CORRUPT_CHECKSUM)))
				return form_fail_line(ctx, line, "device '%s': corrupt mode checksum is not valid for transport %s (MBAP frames have no checksum)",
						 dev->name, transport_name(transport_of(ep->options.link.kind, ep->options.framing)));
			if (!tcp_like &&
			    (base_disconnect ||
			     device_machine_fault_present(dev, FAULT_DISCONNECT)))
				return form_fail_line(ctx, line, "device '%s': (fault (kind disconnect)) is not valid for transport %s (TCP-like transports only)",
						 dev->name, transport_name(transport_of(ep->options.link.kind, ep->options.framing)));
		}
	}
	return true;
}

/** @brief True for the addresses that listen on every interface. */
static inline bool
bind_is_wildcard(const char* address)
{
	return strcmp(address, "0.0.0.0") == 0 || strcmp(address, "::") == 0;
}

/** @brief What a listener binds. */
enum listen_kind_t { LISTEN_TCP, LISTEN_UDP, LISTEN_SERIAL };

/** @brief Listener kinds as the clash messages name them. */
static const char* const LISTEN_NAMES[] = { [LISTEN_TCP] = "TCP", [LISTEN_UDP] = "UDP", [LISTEN_SERIAL] = "serial" };

/** @brief One socket or serial device an endpoint opens, for the clash check. */
struct listener_t
{
	enum listen_kind_t	kind;
	const char*	bind;	/**< address, or the serial path */
	u16		port;
};

/** @brief Fills the listeners of an endpoint (its transport, then its HTTP endpoint); returns how many. */
static u32
endpoint_listeners(const config_endpoint_t* ep, struct listener_t* out)
{
	u32 n = 0;

	if (ep->options.link.kind == ELK_LINK_TCP)
		out[n++] = (struct listener_t){ LISTEN_TCP, ep->options.link.tcp.address, ep->options.link.tcp.port };
	else if (ep->options.link.kind == ELK_LINK_UDP)
		out[n++] = (struct listener_t){ LISTEN_UDP, ep->options.link.udp.address, ep->options.link.udp.port };
	else if (ep->options.link.kind == ELK_LINK_SERIAL)
		out[n++] = (struct listener_t){ LISTEN_SERIAL, ep->options.link.serial.path, 0 };
	if (ep->options.http_address)
		out[n++] = (struct listener_t){ LISTEN_TCP, ep->options.http_address, ep->options.http_port };
	return n;
}

/**
 * @brief Rejects two endpoints that would open the same socket or serial device.
 *
 * Sockets clash when they are of the same family (TCP-like, UDP-like), use the same port and bind
 * the same address or one binds every interface (`::` also covers every IPv4 address; `0.0.0.0`
 * only IPv4 ones). The HTTP endpoints count as TCP listeners.
 */
static bool
check_listener_clashes(form_ctx_t* ctx, const config_t* config)
{
	for (u32 a = 0; a < config->endpoint_count; a++)
	{
		for (u32 b = a + 1; b < config->endpoint_count; b++)
		{
			struct listener_t	la[2];
			struct listener_t	lb[2];
			u32			na = endpoint_listeners(&config->endpoints[a], la);
			u32			nb = endpoint_listeners(&config->endpoints[b], lb);

			for (u32 i = 0; i < na; i++)
			{
				for (u32 j = 0; j < nb; j++)
				{
					bool clash;

					if (la[i].kind != lb[j].kind)
						continue;
					if (la[i].kind == LISTEN_SERIAL)
						clash = strcmp(la[i].bind, lb[j].bind) == 0;
					else
						clash = la[i].port == lb[j].port &&
							(strcmp(la[i].bind, lb[j].bind) == 0 ||
							 strcmp(la[i].bind, "::") == 0 ||
							 strcmp(lb[j].bind, "::") == 0 ||
							 (bind_is_wildcard(la[i].bind) && !strchr(lb[j].bind, ':')) ||
							 (bind_is_wildcard(lb[j].bind) && !strchr(la[i].bind, ':')));
					if (!clash)
						continue;
					if (la[i].kind == LISTEN_SERIAL)
						return form_fail_line(ctx, (s32)config->endpoints[b].line,
								 "endpoints '%s' and '%s' both use the serial device %s",
								 config->endpoints[a].options.name, config->endpoints[b].options.name, la[i].bind);
					return form_fail_line(ctx, (s32)config->endpoints[b].line,
							 "endpoints '%s' and '%s' both listen on %s port %u (%s and %s)",
							 config->endpoints[a].options.name, config->endpoints[b].options.name,
							 LISTEN_NAMES[la[i].kind], la[i].port,
							 la[i].bind, lb[j].bind);
				}
			}
		}
	}
	return true;
}

static bool
parse_top_level_form(form_ctx_t* ctx, s7_pointer form, arena_t* arena, u64 now_ms,
		     config_t* config)
{
	FORM_SCOPE(ctx, form);
	const char*	head = form_head_name(form);

	form_enter(ctx, form);
	if (!head)
		return form_fail(ctx, "expected (endpoint ...), (remote ...), (tui MS) or (device ...), got %s", form_text(ctx, form));

	if (strcmp(head, "endpoint") == 0)
	{
		config_endpoint_t* ep = &config->endpoints[config->endpoint_count];

		if (config->endpoint_count >= ENDPOINT_MAX_ENDPOINTS)
			return form_fail(ctx, "too many (endpoint ...) forms (max %d)", ENDPOINT_MAX_ENDPOINTS);
		config_endpoint_defaults(ep);
		ep->line = (u32)s7_pair_line(form);
		if (!parse_endpoint(ctx, form, arena, ep))
			return false;
		config->endpoint_count++;
		return true;
	}

	if (strcmp(head, "define-action") == 0)
	{
		const char*	text;
		size_t		size;
		char*		copy;

		if (!config_action_define(ctx, form))
			return false;
		/* Kept as text, to describe the file as options once more. */
		text = form_full_text(ctx, form);
		if (!text)
			return false;
		size = strlen(text) + 1;
		copy = ARENA_PUSH_ARRAY(arena, char, size);
		if (!copy ||
		    config->defined_action_count >= ARRAY_COUNT(config->defined_actions))
			return form_fail(ctx, "too many define-action forms");
		memcpy(copy, text, size);
		config->defined_actions[config->defined_action_count++] = copy;
		return true;
	}

	if (strcmp(head, "tui") == 0)
	{
		s7_pointer value;

		if (s7_list_length(ctx->sc, form) != 2)
			return form_fail(ctx, "%s: expected (tui MS) with MS from 10 to 60000", form_text(ctx, form));
		value = s7_cadr(form);
		if (!s7_is_integer(value) ||
		    s7_integer(value) < 10 ||
		    s7_integer(value) > 60000)
			return form_fail(ctx, "%s: expected (tui MS) with MS from 10 to 60000", form_text(ctx, form));
		if (config->tui_ms)
			return form_fail(ctx, "%s: tui is given more than once", form_text(ctx, form));
		config->tui_ms = (u32)s7_integer(value);
		return true;
	}

	if (strcmp(head, "remote") == 0)
		return true;	/* read before the devices, see parse_forms() */

	if (strcmp(head, "device") != 0)
		return form_fail(ctx, "unknown top-level form '%s'. Use (endpoint ...), (remote ...), (define-action ...), (tui MS) or (device ...)", head);

	if (config->device_count >= ENDPOINT_MAX_DEVICES)
		return form_fail(ctx, "too many devices (max %d)", ENDPOINT_MAX_DEVICES);

	config->device_lines[config->device_count] = (u32)s7_pair_line(form);
	if (!config_parse_device(ctx, form, arena, now_ms, &config->devices[config->device_count++]))
		return false;
	for (u32 i = 0; i + 1 < config->device_count; i++)
	{
		if (strcmp(config->devices[i]->name, config->devices[config->device_count - 1]->name) == 0)
			return form_fail_line(ctx, (s32)config->device_lines[config->device_count - 1],
					      "device '%s': the name is already used by the device on line %u",
					      config->devices[i]->name, config->device_lines[i]);
	}
	return true;
}

static bool
parse_forms(form_ctx_t* ctx, s7_pointer forms, arena_t* arena, config_t* config)
{
	u64	now_ms = os_now_ms();

	/* Remotes first, so an action may name one declared further down the file. */
	for (s7_pointer p = forms; s7_is_pair(p); p = s7_cdr(p))
	{
		const char* head = form_head_name(s7_car(p));

		form_enter(ctx, s7_car(p));
		if (head &&
		    strcmp(head, "remote") == 0 &&
		    !config_remote_parse(ctx, s7_car(p), arena, config))
			return false;
	}
	for (s7_pointer p = forms; s7_is_pair(p); p = s7_cdr(p))
	{
		if (!parse_top_level_form(ctx, s7_car(p), arena, now_ms, config))
			return false;
	}
	ctx->at = NULL;		/* what follows checks the whole file, not one form */

	if (config->endpoint_count > 1)
	{
		for (u32 i = 0; i < config->endpoint_count; i++)
		{
			for (u32 j = 0; j < i; j++)
			{
				if (strcmp(config->endpoints[i].options.name, config->endpoints[j].options.name) == 0)
					return form_fail_line(ctx, (s32)config->endpoints[i].line,
							 "endpoints %u and %u both use id '%s'", j + 1, i + 1,
							 config->endpoints[i].options.name);
			}
		}
	}

	/* A single endpoint serves every device; a device without (endpoints ...) is assigned to it. */
	for (u32 i = 0; i < config->device_count; i++)
	{
		device_t* dev = config->devices[i];

		if (dev->endpoint_count > 0)
			continue;
		if (config->endpoint_count > 1)
			return form_fail_line(ctx, (s32)config->device_lines[i],
					 "device '%s' is not assigned to an endpoint; add (endpoints \"NAME\" ...)", dev->name);
		if (config->endpoints[0].options.name)
			device_add_endpoint(dev, config->endpoints[0].options.name);
	}
	if (!check_device_endpoints(ctx, config))
		return false;

	/* Machine point references were checked while each device was read; seeding and
	 * finalization wait for (endpoint (seed N)), which may appear after the devices. A device
	 * is seeded by the first endpoint (in file order) that serves it. */
	for (u32 i = 0; i < config->device_count; i++)
	{
		device_t*	dev  = config->devices[i];
		u32		seed = 0;

		for (u32 s = 0; s < config->endpoint_count; s++)
		{
			if (!device_bound_to(dev, config->endpoints[s].options.name))
				continue;
			seed = config->endpoints[s].options.seed;
			break;
		}
		device_seed_machines(dev, seed);
		if (!config_machine_finalize(ctx, dev) ||
		    !config_action_finalize(ctx, dev))
			return false;
	}

	if (config->device_count == 0)
		return form_fail(ctx, "the file has no (device ...) form");

	/* Two devices publish at one topic when prefix and topic join to the same path ("/a" + "b/c"
	 * and "a/b" + "/c"); within one device the device form checked it already. */
	for (u32 i = 1; i < config->device_count; i++)
	{
		const device_t*	dev = config->devices[i];
		u32		point = 0;
		u32		other_point = 0;
		const device_t*	other = device_find_mqtt_clash(config->devices, i, dev, dev->mqtt_prefix,
								       &point, &other_point);

		if (other)
		{
			char	path[DEVICE_MQTT_PATH_MAX];

			device_mqtt_path(dev->mqtt_prefix, dev->points[point].mqtt_topic, path);
			return form_fail_line(ctx, (s32)config->device_lines[i],
					      "devices '%s' and '%s' publish the same mqtt topic '%s' (points '%s' and '%s')",
					      other->name, dev->name, path,
					      other->points[other_point].name, dev->points[point].name);
		}
	}

	return check_endpoint_devices(ctx, config) &&
	       check_listener_clashes(ctx, config);
}

/**
 * @brief Line (1 is the first) of the first form at or after byte `from`, skipping blanks and comments.
 *
 * A reader error is blamed on where the failed read began: a stray `)` is there, and for a form
 * that is never closed it is the line it was opened on.
 */
static s32
text_line(const char* text, s7_int from)
{
	s32	line = 1;
	s7_int	i    = 0;

	for (; text[i] && i < from; i++)
		line += text[i] == '\n';
	for (; text[i]; i++)
	{
		if (text[i] == ';')
		{
			while (text[i] && text[i] != '\n')
				i++;
		}
		else if (text[i] == '#' && text[i + 1] == '|')
		{
			for (i += 2; text[i] && !(text[i] == '|' && text[i + 1] == '#'); i++)
				line += text[i] == '\n';
			if (text[i])
				i++;
			continue;
		}
		if (text[i] == '\n')
			line++;
		else if (!isspace((unsigned char)text[i]))
			break;
	}
	return line;
}

/**
 * @brief Reads all forms of `text` with s7_read, without evaluating any of them.
 *
 * Returns the list of forms, or false with ctx->err set. A reader error is reported by s7
 * on its current error port (nothing is printed anywhere else), which is a string port
 * here: the port is empty after every successful read, so text on it means the read failed.
 * The text is `\n;TYPE ("MESSAGE")` followed by location lines; MESSAGE is extracted.
 */
bool
config_read_forms(form_ctx_t* ctx, const char* text, s7_pointer* forms)
{
	s7_scheme*	sc      = ctx->sc;
	s7_pointer	errport = s7_open_output_string(sc);
	s7_pointer	port    = s7_open_input_string(sc, text);
	s7_pointer	holder  = s7_cons(sc, s7_nil(sc), s7_nil(sc));	/* its car is the list being built */
	s7_int		guard_e = s7_gc_protect(sc, errport);
	s7_int		guard_p = s7_gc_protect(sc, port);
	bool		ok      = true;
	s7_int		from    = 0;	/* where the read in progress began */

	s7_gc_protect(sc, holder);	/* stays protected: the context is freed right after the parse */
	s7_set_current_error_port(sc, errport);
	for (;;)
	{
		s7_pointer	form;
		const char*	err;

		from = s7_port_position(port);
		form = s7_read(sc, port);
		err  = s7_get_output_string(sc, errport);

		if (err && err[0])
		{
			char		msg[sizeof(ctx->err)];
			size_t		n     = 0;
			const char*	start = strstr(err, "(\"");
			const char*	c     = start ? start + 2 : err;

			for (; *c && *c != '\n' && n + 1 < sizeof(msg); c++)
			{
				if (c[0] == '"' && c[1] == ')')
					break;
				if (c[0] == '\\' && c[1])
					c++;
				msg[n++] = *c;
			}
			if (n >= 19 && strncmp(msg, "missing close paren", 19) == 0)	/* s7 adds a snippet of the text */
				n = 19;
			while (n > 0 && (msg[n - 1] == ':' || msg[n - 1] == ' '))
				n--;
			msg[n] = '\0';
			ok = form_fail_line(ctx, text_line(text, from), "syntax error: %s", msg);
			break;
		}
		if (form == s7_eof_object(sc))
			break;
		s7_set_car(holder, s7_cons(sc, form, s7_car(holder)));
	}
	if (ok)
	{
		s7_set_car(holder, s7_reverse(sc, s7_car(holder)));
		*forms = s7_car(holder);
	}
	s7_close_input_port(sc, port);
	s7_gc_unprotect_at(sc, guard_p);
	s7_gc_unprotect_at(sc, guard_e);
	return ok;
}

bool
config_load(arena_t* persistent, arena_t* scratch, const char* text, const char* source,
	    const char (*known)[REMOTE_NAME_MAX], u32 known_count, u8 known_mqtt, config_t* out)
{
	form_ctx_t	ctx    = { .sc = NULL, .scratch = scratch, .machine_state = NULL, .source = source,
				   .remote_count = known_count, .remote_mqtt = known_mqtt };
	s7_pointer	forms  = NULL;
	bool		ok     = false;

	memset(out, 0, sizeof(*out));
	out->remote_base = known_count;
	for (u32 i = 0; i < known_count && i < REMOTE_MAX; i++)
		memcpy(ctx.remote_names[i], known[i], REMOTE_NAME_MAX);
	if (!text)
		form_fail(&ctx, "no config text");
	else if (!(ctx.sc = s7_init()))
		form_fail(&ctx, "cannot start the Scheme reader");
	else
	{
		ok = config_read_forms(&ctx, text, &forms) && parse_forms(&ctx, forms, persistent, out);
		s7_free(ctx.sc);
	}
	if (!ok)
		memcpy(out->error, ctx.err, sizeof(out->error));
	return ok;
}

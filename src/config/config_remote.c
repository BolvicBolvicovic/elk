/**
 * @file
 * @brief Reads (remote "NAME" ...) forms: the PLCs elk is the master of.
 */
#include "config/config_remote.h"
#include "os/os_serial.h"
#include "os/os_socket.h"
#include "util/mqtt_wire.h"
#include "util/name.h"
#include "vlib/macros.h"
#include "util/log.h"
#include <string.h>

/** @brief Stores a copy of a non-empty `value` of at most `max` characters in `arena`. */
static bool
copy_text(form_ctx_t* ctx, arena_t* arena, const char* what, const char* value, u32 max, const char** out)
{
	size_t	len = strlen(value);
	char*	copy;

	if (!len)
		return form_fail(ctx, "remote: %s must not be empty", what);
	if (len > max)
		return form_fail(ctx, "remote: %s is too long (max %u characters)", what, max);
	/* Rounded up to 8 so that the next arena struct stays aligned. */
	copy = ARENA_PUSH_ARRAY_ALIGNED(arena, char, (len + 8) & ~(size_t)7, 8);
	if (!copy)
		return form_fail(ctx, "out of memory while reading a remote");
	memcpy(copy, value, len + 1);
	*out = copy;
	return true;
}

#if WITH_TLS
static bool
parse_tls(form_ctx_t* ctx, s7_pointer options, arena_t* arena, elk_remote_t* r, transport_t transport, elk_tls_options_t* out)
{
	static const char* const keys[] = { "ca-certificate", "certificate", "private-key", "server-name",
					    "verify" };
	const char*	ca = NULL;
	const char*	cert = NULL;
	const char*	key = NULL;
	const char*	name = NULL;
	bool		verify = true;

	if (transport != XPORT_TCP &&
	    transport != XPORT_MQTT)
		return form_fail(ctx, "remote '%s': tls is only valid for the tcp and mqtt transports", r->name);
	if (!form_check_keys(ctx, options, keys, ARRAY_COUNT(keys), "tls") ||
	    !form_opt_string(ctx, options, "ca-certificate", &ca) ||
	    !form_opt_string(ctx, options, "certificate", &cert) ||
	    !form_opt_string(ctx, options, "private-key", &key) ||
	    !form_opt_string(ctx, options, "server-name", &name) ||
	    !form_opt_bool(ctx, options, "verify", &verify))
		return false;
	if (key && !cert)
		return form_fail(ctx, "remote '%s': tls private-key needs a certificate", r->name);
	if ((ca && !copy_text(ctx, arena, "tls ca-certificate", ca, ENDPOINT_TLS_PATH_MAX - 1, &out->ca_certificate)) ||
	    (cert && !copy_text(ctx, arena, "tls certificate", cert, ENDPOINT_TLS_PATH_MAX - 1, &out->certificate)) ||
	    (key && !copy_text(ctx, arena, "tls private-key", key, ENDPOINT_TLS_PATH_MAX - 1, &out->private_key)) ||
	    (name && !copy_text(ctx, arena, "tls server-name", name, 255, &out->server_name)))
		return false;
	out->enabled = true;
	out->insecure = !verify;
	return true;
}
#endif

bool
config_remote_parse(form_ctx_t* ctx, s7_pointer form, arena_t* arena, config_t* config)
{
	FORM_SCOPE(ctx, form);
	static const char* const keys[] = { "link", "modbus", "mqtt", "address", "port", "path", "baud", "data-bits",
					    "parity", "stop-bits", "rs485", "rts-active", "rts-delay-before-us",
					    "rts-delay-after-us", "unit-id", "timeout-ms", "retries",
					    "byte-timeout-ms", "tls" };
	static const char* const links[] = { "tcp", "udp", "pty", "serial" };
	static const char* const framings[] = { "mbap", "rtu", "ascii" };
	static const char* const mqtt_keys[] = { "retain", "username", "password", "will-topic", "will-message",
						 "will-retain", "subscribe", "qos" };
	u32		link_index = ELK_LINK_TCP;
	u32		framing_index = ELK_FRAMING_MODBUS_MBAP;
	s7_pointer	modbus_form = NULL;
	s7_pointer	mqtt_form = NULL;
	s7_pointer	mqtt_options = NULL;
	static const char* const network_only[] = { "address", "port", "tls" };
	static const char* const serial_only[] = { "path", "baud", "data-bits", "parity", "stop-bits", "rs485",
					      "rts-active", "rts-delay-before-us", "rts-delay-after-us" };
	static const char* const client_only[] = { "unit-id", "timeout-ms", "retries", "byte-timeout-ms" };
	elk_remote_t* r = NULL;
	transport_t	transport = XPORT_TCP;
	s7_pointer	options = NULL;
	const char*	name = NULL;
	const char*	text = NULL;
	const char*	user = NULL;
	const char*	pass = NULL;
	const char*	login;
	const char*	will_topic = NULL;
	const char*	will_message = NULL;
	parity_t	parity = PARITY_NONE;
	s64		port = 0;
	s64		baud = 0;
	s64		data_bits = 8;
	s64		stop_bits = 1;
	os_rs485_t	rs485 = { .mode = RS485_OFF };
	s64		unit = 1;
	s64		timeout = 1000;
	s64		retries = 0;
	s64		byte_timeout = 0;
	s64		qos = 0;
	s7_pointer	tls_form = NULL;
	elk_tls_options_t tls = { 0 };
	elk_mqtt_options_t mqtt = { 0 };
	const char*	address = NULL;
	const char*	path = NULL;
	bool		serial;

	if (ctx->remote_count >= REMOTE_MAX)
		return form_fail(ctx, "too many (remote ...) forms (max %d)", REMOTE_MAX);
	if (s7_list_length(ctx->sc, form) < 2 ||
	    !s7_is_string(s7_cadr(form)))
		return form_fail(ctx, "%s: expected (remote \"NAME\" OPTION ...)", form_text(ctx, form));
	name = s7_string(s7_cadr(form));
	if (!name_label_ok(name, REMOTE_NAME_MAX))
		return form_fail(ctx, "remote: name '%s' must be 1 to %d letters, digits, '.', '-' or '_'", name,
				 REMOTE_NAME_MAX - 1);
	for (u32 i = 0; i < ctx->remote_count; i++)
	{
		if (strcmp(ctx->remote_names[i], name) == 0)
			return form_fail(ctx, "remote '%s' is declared more than once", name);
	}

	r = &config->remotes[config->remote_count];
	*r = (elk_remote_t){ 0 };
	if (!copy_text(ctx, arena, "name", name, REMOTE_NAME_MAX - 1, &r->name))
		return false;
	options = s7_cddr(form);
	if (!form_check_keys(ctx, options, keys, ARRAY_COUNT(keys), "remote"))
		return false;
	modbus_form = form_find(ctx, options, "modbus");
	mqtt_form   = form_find(ctx, options, "mqtt");
	mqtt_options = s7_nil(ctx->sc);
	if (!form_opt_choice(ctx, options, "link", links, ELK_LINK_SERIAL + 1, &link_index))
		return false;
	if (link_index == ELK_LINK_PTY)
		return form_fail(ctx, "remote '%s': a remote has no pty link (tcp, udp or serial)", name);
	if (!form_is_absent(ctx, modbus_form) &&
	    !form_is_absent(ctx, mqtt_form))
		return form_fail(ctx, "remote '%s': write (modbus ...) or (mqtt ...), not both", name);
	if (!form_is_absent(ctx, modbus_form))
	{
		s7_pointer	word = s7_is_pair(s7_cdr(modbus_form)) ? s7_cadr(modbus_form) : NULL;
		bool		found = false;

		for (u32 i = 0; word && s7_is_symbol(word) && i < ARRAY_COUNT(framings) && !found; i++)
		{
			if (strcmp(s7_symbol_name(word), framings[i]) == 0)
			{
				framing_index = i;
				found = true;
			}
		}
		if (!found ||
		    s7_is_pair(s7_cddr(modbus_form)))
			return form_fail_at(ctx, modbus_form, "remote '%s': expected (modbus mbap|rtu|ascii)", name);
	}
	if (!form_is_absent(ctx, mqtt_form))
	{
		framing_index = ELK_FRAMING_MQTT;
		mqtt_options  = s7_cdr(mqtt_form);
		if (!form_check_keys(ctx, mqtt_options, mqtt_keys, ARRAY_COUNT(mqtt_keys), "mqtt"))
			return false;
	}
	if (!transport_from_pair((elk_link_t)link_index, (elk_framing_t)framing_index, &transport) ||
	    !(transport_is(transport, TRANSPORT_CLIENT) || transport == XPORT_MQTT))
		return form_fail(ctx, "remote '%s': framing %s is not valid on link %s", name,
				 framing_index == ELK_FRAMING_MQTT ? "mqtt" : framings[framing_index], links[link_index]);
	serial = transport_is(transport, TRANSPORT_SERIAL);

	for (u32 i = 0; i < ARRAY_COUNT(network_only); i++)
	{
		if (serial &&
		    !form_is_absent(ctx, form_find(ctx, options, network_only[i])))
			return form_fail(ctx, "remote '%s': %s is not valid for transport %s", name, network_only[i],
					 transport_name(transport));
	}
	for (u32 i = 0; i < ARRAY_COUNT(serial_only); i++)
	{
		if (!serial &&
		    !form_is_absent(ctx, form_find(ctx, options, serial_only[i])))
			return form_fail(ctx, "remote '%s': %s is not valid for transport %s", name, serial_only[i],
					 transport_name(transport));
	}
	if (transport == XPORT_MQTT)
	{
		for (u32 i = 0; i < ARRAY_COUNT(client_only); i++)
		{
			if (!form_is_absent(ctx, form_find(ctx, options, client_only[i])))
				return form_fail(ctx, "remote '%s': %s is not valid for the mqtt transport (the publisher "
						 "polls the devices itself)", name, client_only[i]);
		}
	}

	if (!form_opt_int(ctx, options, "port", 1, 65535, &port) ||
	    !form_opt_int(ctx, options, "baud", 1, 4000000, &baud) ||
	    !form_opt_int(ctx, options, "data-bits", 7, 8, &data_bits) ||
	    !form_opt_parity(ctx, options, "parity", &parity) ||
	    !form_opt_int(ctx, options, "stop-bits", 1, 2, &stop_bits) ||
	    !form_opt_rs485(ctx, options, &rs485) ||
	    !form_opt_int(ctx, options, "unit-id", 1, transport_is(transport, TRANSPORT_MBAP) ? 255 : 247,
			  &unit) ||
	    !form_opt_int(ctx, options, "timeout-ms", 1, 86400000, &timeout) ||
	    !form_opt_int(ctx, options, "retries", 0, 10, &retries) ||
	    !form_opt_int(ctx, options, "byte-timeout-ms", 0, 60000, &byte_timeout) ||
	    !form_opt_string(ctx, options, "address", &text) ||
	    !form_opt_bool(ctx, mqtt_options, "retain", &mqtt.retain) ||
	    !form_opt_string(ctx, mqtt_options, "username", &user) ||
	    !form_opt_string(ctx, mqtt_options, "password", &pass) ||
	    !form_opt_string(ctx, mqtt_options, "will-topic", &will_topic) ||
	    !form_opt_string(ctx, mqtt_options, "will-message", &will_message) ||
	    !form_opt_bool(ctx, mqtt_options, "will-retain", &mqtt.will_retain) ||
	    !form_opt_bool(ctx, mqtt_options, "subscribe", &mqtt.subscribe) ||
	    !form_opt_int(ctx, mqtt_options, "qos", 0, 2, &qos))
		return false;
	mqtt.qos = (u8)qos;
	login = mqtt_login_error(user, pass);
	if (!login)
		login = mqtt_will_error(will_topic, will_message);
	if (login)
		return form_fail(ctx, "remote '%s': %s", name, login);
	if ((user && !copy_text(ctx, arena, "username", user, 127, &mqtt.username)) ||
	    (pass && !copy_text(ctx, arena, "password", pass, 127, &mqtt.password)) ||
	    (will_topic && !copy_text(ctx, arena, "will-topic", will_topic, 255, &mqtt.will_topic)) ||
	    (will_message && !copy_text(ctx, arena, "will-message", will_message, 128, &mqtt.will_message)))
		return false;
	if (baud > 0 && !os_baud_is_standard((u32)baud))
		return form_fail(ctx, "remote '%s': baud must be a standard termios rate (e.g. 9600, 19200, 38400, 115200)",
				 name);
	if (text)
	{
		if (!os_ip_is_literal(text))
			return form_fail(ctx, "remote '%s': address '%s' must be an IP address (a name would be resolved "
					 "while the servers wait)", name, text);
		if (!copy_text(ctx, arena, "address", text, 255, &address))
			return false;
	}
	text = NULL;
	if (!form_opt_string(ctx, options, "path", &text))
		return false;
	if (serial)
	{
		if (!text)
			return form_fail(ctx, "remote '%s': transport %s needs (path \"DEVICE\")", name, transport_name(transport));
		/* 127: the longest path a client takes (CLIENT_PATH_MAX). */
		if (!copy_text(ctx, arena, "path", text, 127, &path))
			return false;
		if (transport_is(transport, TRANSPORT_RTU) &&
		    data_bits != 8)
			return form_fail(ctx, "remote '%s': transport %s uses 8 data bits", name, transport_name(transport));
	}

	tls_form = form_find(ctx, options, "tls");
	if (!form_is_absent(ctx, tls_form))
	{
#if WITH_TLS
		if (!parse_tls(ctx, s7_cdr(tls_form), arena, r, transport, &tls))
			return false;
#else
		return form_fail(ctx, "tls: built without TLS support");
#endif
	}
	if (!serial &&
	    transport != XPORT_MQTT &&
	    port == 0 &&
	    !tls.enabled)
		return form_fail(ctx, "remote '%s': a port is required (port N)", name);
	if (transport == XPORT_MQTT &&
	    port == 0)
		port = tls.enabled ? 8883 : 1883;
	if (!serial &&
	    !address)
		address = "127.0.0.1";

	r->options.link.kind       = transport_link(transport);
	r->options.framing         = transport_framing(transport);
	switch (r->options.link.kind)
	{
	case ELK_LINK_TCP: { r->options.link.tcp = (elk_tcp_options_t){ .address = address, .port = (u16)port, .tls = tls }; } break;
	case ELK_LINK_UDP: { r->options.link.udp = (elk_udp_options_t){ .address = address, .port = (u16)port }; } break;
	case ELK_LINK_SERIAL:
	{
		r->options.link.serial = (elk_serial_options_t){
			.path      = path,
			.baud      = (u32)baud,
			.data_bits = (u32)data_bits,
			.parity    = (elk_parity_t)parity,
			.stop_bits = (u32)stop_bits,
			.rs485     = {
				.mode                = (elk_rs485_t)rs485.mode,
				.rts_active_low      = rs485.rts_active_low,
				.rts_delay_before_us = rs485.delay_before_us,
				.rts_delay_after_us  = rs485.delay_after_us,
			},
		};
	} break;
	default: { INVALID_CODE_PATH; } break;
	}
	r->options.mqtt            = mqtt;
	r->device                  = (elk_id_t){ .protocol = ELK_PROTOCOL_MODBUS, .address = (u32)unit };
	r->options.timeout_ms      = (u32)timeout;
	r->options.retries         = (u32)retries;
	r->options.byte_timeout_ms = (u32)byte_timeout;
	if (transport == XPORT_MQTT)
		ctx->remote_mqtt |= (u8)(1u << ctx->remote_count);
	strcpy(ctx->remote_names[ctx->remote_count++], name);
	config->remote_count++;
	return true;
}

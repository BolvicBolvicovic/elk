/**
 * @file
 * @brief Reads (remote "NAME" ...) forms: the PLCs elk is the master of.
 */
#include "config/config_remote.h"
#include "os/os_serial.h"
#include "os/os_socket.h"
#include "vlib/macros.h"
#include <string.h>

static inline bool
copy_text(form_ctx_t* ctx, const char* what, const char* value, char* out, u32 size)
{
	if (!value[0])
		return form_fail(ctx, "remote: %s must not be empty", what);
	if (strlen(value) >= size)
		return form_fail(ctx, "remote: %s is too long (max %u characters)", what, size - 1);
	strcpy(out, value);
	return true;
}

#if WITH_TLS
static bool
parse_tls(form_ctx_t* ctx, s7_pointer options, config_remote_t* r)
{
	static const char* const keys[] = { "ca-certificate", "certificate", "private-key", "server-name",
					    "verify" };
	const char*	ca = NULL;
	const char*	cert = NULL;
	const char*	key = NULL;
	const char*	name = NULL;
	bool		verify = true;

	if (r->transport != ELK_TRANSPORT_TCP)
		return form_fail(ctx, "remote '%s': tls is only valid for the tcp transport", r->name);
	if (!form_check_keys(ctx, options, keys, ARRAY_COUNT(keys), "tls") ||
	    !form_opt_string(ctx, options, "ca-certificate", &ca) ||
	    !form_opt_string(ctx, options, "certificate", &cert) ||
	    !form_opt_string(ctx, options, "private-key", &key) ||
	    !form_opt_string(ctx, options, "server-name", &name) ||
	    !form_opt_bool(ctx, options, "verify", &verify))
		return false;
	if (key && !cert)
		return form_fail(ctx, "remote '%s': tls private-key needs a certificate", r->name);
	if ((ca && !copy_text(ctx, "tls ca-certificate", ca, r->tls_ca_file, sizeof(r->tls_ca_file))) ||
	    (cert && !copy_text(ctx, "tls certificate", cert, r->tls_cert_file, sizeof(r->tls_cert_file))) ||
	    (key && !copy_text(ctx, "tls private-key", key, r->tls_key_file, sizeof(r->tls_key_file))) ||
	    (name && !copy_text(ctx, "tls server-name", name, r->tls_server_name, sizeof(r->tls_server_name))))
		return false;
	r->tls        = true;
	r->tls_verify = verify;
	return true;
}
#endif

bool
config_remote_parse(form_ctx_t* ctx, s7_pointer form, config_t* config)
{
	FORM_SCOPE(ctx, form);
	static const char* const keys[] = { "transport", "address", "port", "path", "baud", "data-bits", "parity",
					    "stop-bits", "rs485", "rts-active", "rts-delay-before-us",
					    "rts-delay-after-us", "unit-id", "timeout-ms", "retries",
					    "byte-timeout-ms", "tls" };
	static const char* const network_only[] = { "address", "port", "tls" };
	static const char* const serial_only[] = { "path", "baud", "data-bits", "parity", "stop-bits", "rs485",
					      "rts-active", "rts-delay-before-us", "rts-delay-after-us" };
	static const char* const client_only[] = { "unit-id", "timeout-ms", "retries", "byte-timeout-ms" };
	config_remote_t* r = NULL;
	s7_pointer	options = NULL;
	const char*	name = NULL;
	const char*	text = NULL;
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
	s7_pointer	tls_form = NULL;
	bool		serial;

	if (ctx->remote_count >= REMOTE_MAX)
		return form_fail(ctx, "too many (remote ...) forms (max %d)", REMOTE_MAX);
	if (s7_list_length(ctx->sc, form) < 2 ||
	    !s7_is_string(s7_cadr(form)))
		return form_fail(ctx, "%s: expected (remote \"NAME\" OPTION ...)", form_text(ctx, form));
	name = s7_string(s7_cadr(form));
	if (!name[0] ||
	    strlen(name) >= REMOTE_NAME_MAX ||
	    strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_") != strlen(name))
		return form_fail(ctx, "remote: name '%s' must be 1 to %d letters, digits, '.', '-' or '_'", name,
				 REMOTE_NAME_MAX - 1);
	for (u32 i = 0; i < ctx->remote_count; i++)
	{
		if (strcmp(ctx->remote_names[i], name) == 0)
			return form_fail(ctx, "remote '%s' is declared more than once", name);
	}

	r = &config->remotes[config->remote_count];
	memset(r, 0, sizeof(*r));
	strcpy(r->name, name);
	options = s7_cddr(form);
	if (!form_check_keys(ctx, options, keys, ARRAY_COUNT(keys), "remote"))
		return false;
	r->transport = ELK_TRANSPORT_TCP;
	if (!form_opt_transport(ctx, options, "transport", TRANSPORT_CLIENT, &r->transport))
		return false;
	serial = transport_is(r->transport, TRANSPORT_SERIAL);

	for (u32 i = 0; i < ARRAY_COUNT(network_only); i++)
	{
		if (serial &&
		    !form_is_absent(ctx, form_find(ctx, options, network_only[i])))
			return form_fail(ctx, "remote '%s': %s is not valid for transport %s", name, network_only[i],
					 elk_transport_name(r->transport));
	}
	for (u32 i = 0; i < ARRAY_COUNT(serial_only); i++)
	{
		if (!serial &&
		    !form_is_absent(ctx, form_find(ctx, options, serial_only[i])))
			return form_fail(ctx, "remote '%s': %s is not valid for transport %s", name, serial_only[i],
					 elk_transport_name(r->transport));
	}
	if (r->transport == ELK_TRANSPORT_MQTT)
	{
		for (u32 i = 0; i < ARRAY_COUNT(client_only); i++)
		{
			if (!form_is_absent(ctx, form_find(ctx, options, client_only[i])))
				return form_fail(ctx, "remote '%s': %s is not valid for the mqtt transport (the publisher "
						 "polls the devices itself)", name, client_only[i]);
		}
		if (!form_is_absent(ctx, form_find(ctx, options, "tls")))
			return form_fail(ctx, "remote '%s': tls is not valid for the mqtt transport yet", name);
	}

	if (!form_opt_int(ctx, options, "port", 1, 65535, &port) ||
	    !form_opt_int(ctx, options, "baud", 1, 4000000, &baud) ||
	    !form_opt_int(ctx, options, "data-bits", 7, 8, &data_bits) ||
	    !form_opt_parity(ctx, options, "parity", &parity) ||
	    !form_opt_int(ctx, options, "stop-bits", 1, 2, &stop_bits) ||
	    !form_opt_rs485(ctx, options, &rs485) ||
	    !form_opt_int(ctx, options, "unit-id", 1, transport_is(r->transport, TRANSPORT_MBAP) ? 255 : 247,
			  &unit) ||
	    !form_opt_int(ctx, options, "timeout-ms", 1, 86400000, &timeout) ||
	    !form_opt_int(ctx, options, "retries", 0, 10, &retries) ||
	    !form_opt_int(ctx, options, "byte-timeout-ms", 0, 60000, &byte_timeout) ||
	    !form_opt_string(ctx, options, "address", &text))
		return false;
	if (baud > 0 && !os_baud_is_standard((u32)baud))
		return form_fail(ctx, "remote '%s': baud must be a standard termios rate (e.g. 9600, 19200, 38400, 115200)",
				 name);
	if (text)
	{
		if (strlen(text) >= sizeof(r->address))
			return form_fail(ctx, "remote '%s': address is too long (max %u characters)", name,
					 (u32)sizeof(r->address) - 1);
		if (!os_ip_is_literal(text))
			return form_fail(ctx, "remote '%s': address '%s' must be an IP address (a name would be resolved "
					 "while the servers wait)", name, text);
		strcpy(r->address, text);
	}
	text = NULL;
	if (!form_opt_string(ctx, options, "path", &text))
		return false;
	if (serial)
	{
		if (!text)
			return form_fail(ctx, "remote '%s': transport %s needs (path \"DEVICE\")", name, elk_transport_name(r->transport));
		if (!copy_text(ctx, "path", text, r->path, sizeof(r->path)))
			return false;
		if (transport_is(r->transport, TRANSPORT_RTU) &&
		    data_bits != 8)
			return form_fail(ctx, "remote '%s': transport %s uses 8 data bits", name, elk_transport_name(r->transport));
	}

	tls_form = form_find(ctx, options, "tls");
	if (!form_is_absent(ctx, tls_form))
	{
#if WITH_TLS
		if (!parse_tls(ctx, s7_cdr(tls_form), r))
			return false;
#else
		return form_fail(ctx, "tls: built without TLS support");
#endif
	}
	if (!serial &&
	    r->transport != ELK_TRANSPORT_MQTT &&
	    port == 0 &&
	    !r->tls)
		return form_fail(ctx, "remote '%s': a port is required (port N)", name);
	if (r->transport == ELK_TRANSPORT_MQTT &&
	    port == 0)
		port = 1883;

	r->port            = (u16)port;
	r->baud            = (u32)baud;
	r->data_bits       = (u32)data_bits;
	r->parity          = parity;
	r->stop_bits       = (u32)stop_bits;
	r->rs485           = rs485;
	r->unit_id         = (u32)unit;
	r->timeout_ms      = (u32)timeout;
	r->retries         = (u32)retries;
	r->byte_timeout_ms = (u32)byte_timeout;
	if (r->transport == ELK_TRANSPORT_MQTT)
		ctx->remote_mqtt |= (u8)(1u << ctx->remote_count);
	strcpy(ctx->remote_names[ctx->remote_count++], name);
	config->remote_count++;
	return true;
}

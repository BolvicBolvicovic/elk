/**
 * @file
 * @brief Adapter from a loaded config to endpoint options.
 */
#include "endpoint/endpoint_config.h"

endpoint_options_t
endpoint_options_from_config(config_t* config, u32 index)
{
	const config_endpoint_t* ep = &config->endpoints[index];

	return (endpoint_options_t){
		.id                       = ep->id[0] ? ep->id : NULL,
		.mode                     = ep->mode,
		.bind_address             = ep->bind_address,
		.port                     = ep->port,
		.path                     = ep->path,
		.fd                       = -1,
		.seed                     = ep->seed,
		.idle_timeout_ms          = ep->idle_timeout_ms,
		.show_registers_ms        = ep->show_registers_ms,
		.frame_gap_ms             = ep->frame_gap_ms,
		.baud                     = ep->baud,
		.strict_t15               = ep->strict_t15,
		.char_timing              = ep->char_timing,
		.broadcast_execute        = ep->broadcast_execute,
		.data_bits                = ep->data_bits,
		.parity                   = ep->parity,
		.stop_bits                = ep->stop_bits,
		.rs485                    = ep->rs485,
		.tls_enabled              = ep->tls_enabled,
		.tls_handshake_timeout_ms = ep->tls_handshake_timeout_ms,
		.http_bind_address = ep->http_enabled ? ep->http_bind_address : NULL,
		.http_port         = ep->http_port,
		.http_control      = ep->http_enabled && (ep->http_control || ep->http_ui),
		.http_ui           = ep->http_enabled && ep->http_ui,
		.http_allowed_hosts = ep->http_enabled ? ep->http_allowed_hosts : NULL,
		.tls = {
			.certificate                = ep->tls_certificate,
			.private_key                = ep->tls_private_key,
			.ca_certificate             = ep->tls_ca_certificate[0] ?
						      ep->tls_ca_certificate : NULL,
			.require_client_certificate = ep->tls_require_client_certificate,
			.min_version                = ep->tls_min_version,
			.tls1_2_ciphers             = ep->tls1_2_ciphers[0] ? ep->tls1_2_ciphers : NULL,
			.tls1_3_ciphersuites        = ep->tls1_3_ciphersuites[0] ?
						      ep->tls1_3_ciphersuites : NULL,
		},
		.faults                   = &ep->faults,
		.devices                  = config->devices,
		.device_count             = config->device_count,
	};
}

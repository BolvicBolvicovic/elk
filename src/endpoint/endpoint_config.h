/**
 * @file
 * @brief Adapter from a loaded config to endpoint options.
 */
#ifndef ENDPOINT_CONFIG_H
#define ENDPOINT_CONFIG_H

#include "config/config.h"
#include "endpoint/endpoint.h"

/**
 * @brief Maps a loaded config to endpoint options.
 *
 * Strings are borrowed from *config, which must outlive the endpoint. `devices` is every device
 * of the file: a caller that runs several endpoints picks each endpoint's devices with
 * device_bound_to(). Endpoint `index` must be below config->endpoint_count. The only endpoint/ file
 * that needs config/.
 */
endpoint_options_t	endpoint_options_from_config(config_t* config, u32 index);

#endif

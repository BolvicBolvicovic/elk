/**
 * @file
 * @brief The Modbus section of the observability state: requests by function code, outcomes
 *        (including exception responses) and per-device counters, with their `/metrics` lines,
 *        the served device list, and the per-request recording and debug log.
 *
 * Protocol-neutral counters (connections, rejected frames, latency) stay in net_obs_t. The
 * server owns one net_obs_modbus_t and attaches it to its net_obs_t as the protocol section;
 * net_obs_request() records into it and net_obs_render_metrics() renders it through the hooks.
 */
#ifndef PROTO_OBS_H
#define PROTO_OBS_H

#include "modbus/pdu.h" // IWYU pragma: keep
#include "net/net_obs.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef enum net_result_t net_result_t;
typedef struct net_obs_modbus_t net_obs_modbus_t;

/** @brief Limit of the per-device counters. */
enum
{
	NET_OBS_MAX_DEVICES	= 16,	/**< same as ENDPOINT_MAX_DEVICES (checked in server.c) */
};

/** @brief What happened to one request. */
enum net_result_t
{
	NET_RESULT_OK,		/**< normal response */
	NET_RESULT_EXCEPTION,	/**< Modbus exception response (from the device or a fault) */
	NET_RESULT_NONE,	/**< no response by protocol: broadcast, unknown serial unit, listen-only */
	NET_RESULT_DROPPED,	/**< response suppressed by a drop or disconnect fault */
	NET_RESULT_COUNT,
};

/** @brief Names of the results, indexed by net_result_t (as logged and in the metrics labels). */
extern const char* const NET_RESULT_NAMES[NET_RESULT_COUNT];

/** @brief Modbus counters exposed on `/metrics`. */
struct net_obs_modbus_t
{
	device_t**	devices;	/**< borrowed; the counters below are kept per index */
	u32		device_count;	/**< at most NET_OBS_MAX_DEVICES */
	u64	requests_by_fc[256];
	u64	responses[NET_RESULT_COUNT];
	/** @brief Counters of one device. */
	struct net_device_metrics_t
	{
		u64	requests;
		u64	responses[NET_RESULT_COUNT];
		u64	exceptions[16];		/**< by exception code */
		u64	faults[FAULT_KIND_COUNT];	/**< fired, by fault kind */
		u64	custom_faults;		/**< requests on which any custom fault fired */
	} device[NET_OBS_MAX_DEVICES];
};

/**
 * @brief Counts one request.
 *
 * @param m Section to update.
 * @param device Index of the addressed device, or -1 (unknown unit, broadcast).
 * @param fc Function code from the request.
 * @param result Outcome of the request.
 * @param code Exception code (only used for NET_RESULT_EXCEPTION).
 * @param fired Fault kinds that fired for the response.
 * @param custom_fired True if any custom fault fired.
 */
void	net_obs_modbus_record(net_obs_modbus_t* m, s32 device, u8 fc, net_result_t result, u8 code,
			      const bool fired[FAULT_KIND_COUNT], bool custom_fired);

/** @brief Appends the by-function-code and by-outcome request counters in the Prometheus text format. */
void	net_obs_modbus_render_requests(const void* section, char* out, u32 size, u32* used);

/** @brief Appends the per-device metrics of the served devices. */
void	net_obs_modbus_render_devices(const void* section, char* out, u32 size, u32* used);

/**
 * @brief Resets @p m for the given devices and installs it as the protocol section of @p obs.
 *
 * @param obs Observability state, after net_obs_init().
 * @param m Section storage; owned by the caller and kept alive as long as @p obs records.
 * @param devices Served devices; borrowed.
 * @param device_count Number of devices, clamped to NET_OBS_MAX_DEVICES.
 */
void	net_obs_modbus_attach(net_obs_t* obs, net_obs_modbus_t* m, device_t** devices, u32 device_count);

/**
 * @brief Records one decoded request and logs it at DEBUG (text or JSON).
 *
 * Classifies the outcome from the response, updates the Modbus section and the neutral counters
 * of @p obs.
 *
 * @param obs Observability state; NULL records and logs nothing.
 * @param peer Client description for logs, or NULL for a byte stream.
 * @param dev Addressed device, or NULL (unknown unit, broadcast).
 * @param unit Unit id from the frame.
 * @param fc Function code from the request.
 * @param resp Response PDU (only read when @p resp_len > 0).
 * @param resp_len Response PDU length; 0 = no response.
 * @param decision Fault decision for the response, or NULL for none.
 */
void	net_obs_request(net_obs_t* obs, const char* peer, const device_t* dev, u8 unit, u8 fc,
			const u8* resp, u32 resp_len, const fault_decision_t* decision);

/**
 * @brief Returns the device with the given unit id, else the any-unit device, else NULL.
 *
 * With `serial` (RTU/ASCII) units 248-255 are reserved and never fall back to the any-unit
 * device.
 */
device_t*	net_find_device(device_t** devices, u32 count, u8 unit, bool serial);

#endif

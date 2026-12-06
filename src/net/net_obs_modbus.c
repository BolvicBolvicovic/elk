/**
 * @file
 * @brief Modbus request counters of one server and their `/metrics` lines.
 */
#include "net/net_obs_modbus.h"
#include "net/net_obs.h"
#include <stdbool.h>

const char* const NET_RESULT_NAMES[NET_RESULT_COUNT] = {
	[NET_RESULT_OK]        = "ok",
	[NET_RESULT_EXCEPTION] = "exception",
	[NET_RESULT_NONE]      = "none",
	[NET_RESULT_DROPPED]   = "dropped",
};

void
net_obs_modbus_record(net_obs_modbus_t* m, s32 device, u8 fc, net_result_t result, u8 code,
		      const bool fired[FAULT_KIND_COUNT], bool custom_fired)
{
	m->requests_by_fc[fc]++;
	m->responses[result]++;
	if (device >= 0)
	{
		struct net_device_metrics_t* dm = &m->device[device];

		dm->requests++;
		dm->responses[result]++;
		if (result == NET_RESULT_EXCEPTION)
			dm->exceptions[code & 0x0F]++;
		for (u32 k = 0; k < FAULT_KIND_COUNT; k++)
			dm->faults[k] += fired[k];
		dm->custom_faults += custom_fired;
	}
}

void
net_obs_modbus_render_requests(const net_obs_modbus_t* m, char* out, u32 size, u32* used)
{
	net_obs_put(out, size, used, "# HELP elk_requests_total Decoded requests, by function code.\n"
			      "# TYPE elk_requests_total counter\n");
	for (u32 fc = 0; fc < 256; fc++)
	{
		if (m->requests_by_fc[fc])
			net_obs_put(out, size, used, "elk_requests_total{fc=\"%u\"} %llu\n", fc,
			    (unsigned long long)m->requests_by_fc[fc]);
	}
	net_obs_put(out, size, used, "# HELP elk_responses_total Requests by outcome: ok, exception, none "
			      "(no response by protocol), dropped (by a fault).\n"
			      "# TYPE elk_responses_total counter\n");
	for (u32 r = 0; r < NET_RESULT_COUNT; r++)
		net_obs_put(out, size, used, "elk_responses_total{result=\"%s\"} %llu\n", NET_RESULT_NAMES[r],
		    (unsigned long long)m->responses[r]);
}

void
net_obs_modbus_render_devices(const net_obs_modbus_t* m, device_t* const* devices, u32 count,
			      char* out, u32 size, u32* used)
{
	net_obs_put(out, size, used, "# HELP elk_device_info Configured devices.\n# TYPE elk_device_info gauge\n");
	for (u32 i = 0; i < count; i++)
	{
		char name[160];

		net_obs_label_escape(name, sizeof(name), devices[i]->name);
		net_obs_put(out, size, used, "elk_device_info{unit=\"%u\",name=\"%s\"} 1\n",
		    devices[i]->unit_id, name);
	}
	net_obs_put(out, size, used, "# HELP elk_device_requests_total Requests addressed to a device.\n"
			      "# TYPE elk_device_requests_total counter\n");
	for (u32 i = 0; i < count; i++)
		net_obs_put(out, size, used, "elk_device_requests_total{unit=\"%u\"} %llu\n",
		    devices[i]->unit_id, (unsigned long long)m->device[i].requests);
	net_obs_put(out, size, used, "# HELP elk_device_responses_total Device requests by outcome.\n"
			      "# TYPE elk_device_responses_total counter\n");
	for (u32 i = 0; i < count; i++)
	{
		for (u32 r = 0; r < NET_RESULT_COUNT; r++)
			net_obs_put(out, size, used, "elk_device_responses_total{unit=\"%u\",result=\"%s\"} %llu\n",
			    devices[i]->unit_id, NET_RESULT_NAMES[r],
			    (unsigned long long)m->device[i].responses[r]);
	}
	net_obs_put(out, size, used, "# HELP elk_device_exceptions_total Exception responses, by code.\n"
			      "# TYPE elk_device_exceptions_total counter\n");
	for (u32 i = 0; i < count; i++)
	{
		for (u32 c = 0; c < 16; c++)
		{
			if (m->device[i].exceptions[c])
				net_obs_put(out, size, used, "elk_device_exceptions_total{unit=\"%u\",code=\"%u\"} %llu\n",
				    devices[i]->unit_id, c, (unsigned long long)m->device[i].exceptions[c]);
		}
	}
	net_obs_put(out, size, used, "# HELP elk_device_faults_total Injected faults that fired, by kind.\n"
			      "# TYPE elk_device_faults_total counter\n");
	for (u32 i = 0; i < count; i++)
	{
		for (u32 k = 0; k < FAULT_KIND_COUNT; k++)
		{
			if (devices[i]->faults.present & FAULT_BIT(k) || m->device[i].faults[k])
				net_obs_put(out, size, used, "elk_device_faults_total{unit=\"%u\",kind=\"%s\"} %llu\n",
				    devices[i]->unit_id, fault_kind_name((fault_kind_t)k),
				    (unsigned long long)m->device[i].faults[k]);
		}
		if (devices[i]->custom_faults.count > 0 || m->device[i].custom_faults)
			net_obs_put(out, size, used, "elk_device_faults_total{unit=\"%u\",kind=\"custom\"} %llu\n",
			    devices[i]->unit_id, (unsigned long long)m->device[i].custom_faults);
	}
	net_obs_put(out, size, used, "# HELP elk_device_comm_errors_total Bus communication errors seen by a "
			      "device (FC 08 0x000C, 16-bit, wraps).\n"
			      "# TYPE elk_device_comm_errors_total counter\n");
	for (u32 i = 0; i < count; i++)
		net_obs_put(out, size, used, "elk_device_comm_errors_total{unit=\"%u\"} %u\n",
		    devices[i]->unit_id, devices[i]->diag_comm_error_count);
}

device_t*
net_find_device(device_t** devices, u32 count, u8 unit, bool serial)
{
	device_t* any = NULL;

	for (u32 i = 0; i < count; i++)
	{
		if (devices[i]->unit_id == unit)
			return devices[i];
		if (devices[i]->any_unit)
			any = devices[i];
	}
	/* RTU/ASCII reserve 248-255 and the any-unit device never answers them. */
	return serial && unit > 247 ? NULL : any;
}

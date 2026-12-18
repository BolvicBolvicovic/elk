/**
 * @file
 * @brief Modbus request counters of one server and their `/metrics` lines.
 */
#include "proto/proto_obs.h"
#include "net/net_obs.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <stdio.h>
#include <string.h>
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
net_obs_modbus_render_requests(const void* section, char* out, u32 size, u32* used)
{
	const net_obs_modbus_t* m = section;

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
net_obs_modbus_render_devices(const void* section, char* out, u32 size, u32* used)
{
	const net_obs_modbus_t* m = section;
	device_t* const* devices = m->devices;
	u32 count = m->device_count;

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

static inline s32
device_index(const net_obs_modbus_t* m, const device_t* dev)
{
	for (u32 i = 0; dev && i < m->device_count; i++)
	{
		if (m->devices[i] == dev)
			return (s32)i;
	}
	return -1;
}

void
net_obs_request(net_obs_t* obs, const char* peer, const device_t* dev, u8 unit, u8 fc,
		const u8* resp, u32 resp_len, const fault_decision_t* decision)
{
	static const fault_decision_t	none = { 0 };
	const fault_decision_t*		d = decision ? decision : &none;
	bool				fired[FAULT_KIND_COUNT] = {
		[FAULT_DELAY]             = d->delay_ms > 0,
		[FAULT_DROP]              = d->drop,
		[FAULT_ERROR]         = d->exception_code != 0,
		[FAULT_CORRUPT]           = d->corrupt != FAULT_CORRUPT_NONE,
		[FAULT_DISCONNECT]        = d->disconnect,
		[FAULT_RESTART]           = d->restart,
		[FAULT_SENSOR_DISCONNECT] = d->sensor_disconnect,
	};
	net_result_t			result;
	u8				code = 0;

	if (d->drop || d->disconnect)
		result = NET_RESULT_DROPPED;
	else if (resp_len == 0)
		result = NET_RESULT_NONE;
	else if (resp[0] & 0x80)
	{
		result = NET_RESULT_EXCEPTION;
		code   = resp_len > 1 ? resp[1] : 0;
	}
	else
		result = NET_RESULT_OK;

	net_obs_count_request(obs, result == NET_RESULT_OK || result == NET_RESULT_EXCEPTION, d->delay_ms);
	if (obs && obs->section.user)
	{
		net_obs_modbus_t* m = obs->section.user;

		net_obs_modbus_record(m, device_index(m, dev), fc, result, code, fired, d->custom_fired != 0);
	}

	if (!obs || !log_enabled(LOG_LEVEL_DEBUG))
		return;
	{
		const char*	transport = obs->transport ? obs->transport : "modbus";
		char		faults[128] = "";
		char		text_faults[128] = "";
		char		peer_json[96] = "";
		char		fields[512];
		u32		fl = 0;
		u32		tl = 0;

		for (u32 k = 0; k < FAULT_KIND_COUNT; k++)
		{
			if (!fired[k])
				continue;
			fl += (u32)snprintf(faults + fl, sizeof(faults) - fl, "%s\"%s\"",
					    fl ? "," : "", fault_kind_name((fault_kind_t)k));
			tl += (u32)snprintf(text_faults + tl, sizeof(text_faults) - tl, "%s%s",
					    tl ? "," : " (fault: ", fault_kind_name((fault_kind_t)k));
		}
		if (d->custom_fired != 0)
		{
			snprintf(faults + fl, sizeof(faults) - fl, "%s\"custom\"", fl ? "," : "");
			tl += (u32)snprintf(text_faults + tl, sizeof(text_faults) - tl, "%scustom",
					    tl ? "," : " (fault: ");
		}
		if (tl)
			snprintf(text_faults + tl, sizeof(text_faults) - tl, ")");
		if (peer)
			log_json_escape(peer_json, sizeof(peer_json), peer);
		snprintf(fields, sizeof(fields),
			 "\"event\":\"request\",\"link\":\"%s\",\"framing\":\"%s\"%s%s%s,\"unit\":%u,\"fc\":%u,"
			 "\"result\":\"%s\",\"exception\":%u,\"latency_ms\":%u,\"faults\":[%s]",
			 obs->link_name ? obs->link_name : "", obs->framing_name ? obs->framing_name : "",
			 peer ? ",\"peer\":\"" : "", peer ? peer_json : "", peer ? "\"" : "",
			 unit, fc, NET_RESULT_NAMES[result], code, d->delay_ms, faults);
		{
			char code_text[8] = "";

			if (result == NET_RESULT_EXCEPTION)
				snprintf(code_text, sizeof(code_text), " 0x%02X", code);
			log_write_fields(LOG_LEVEL_DEBUG, fields, "%s%s%s unit=%u fc=0x%02X -> %s%s%s",
					 transport, peer ? " " : "", peer ? peer : "", unit, fc,
					 NET_RESULT_NAMES[result], code_text, text_faults);
		}
	}
}


void
net_obs_modbus_attach(net_obs_t* obs, net_obs_modbus_t* m, device_t** devices, u32 device_count)
{
	memset(m, 0, sizeof(*m));
	m->devices      = devices;
	m->device_count = MIN(device_count, (u32)NET_OBS_MAX_DEVICES);
	obs->section.user        = m;
	obs->section.render_head = net_obs_modbus_render_requests;
	obs->section.render_tail = net_obs_modbus_render_devices;
}

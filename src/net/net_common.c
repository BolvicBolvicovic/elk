/**
 * @file
 * @brief Helpers shared by the transports: device lookup, PDU and fault handling, MBAP replies, listeners.
 */
#define _GNU_SOURCE
#include "net/net_common.h"
#include "modbus/mbap.h"
#include "modbus/pdu.h"
#include "net/net_obs.h"
#include "util/log.h"
#include <stddef.h>
#include <string.h>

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

u32
net_handle_pdu(net_obs_t* obs, const char* peer, device_t* dev, u8 unit, rng_t* rng, u64 now_ms,
	       const u8* req, u32 req_len, u8* resp, fault_decision_t* decision, net_forward_t* slot)
{
	u32 len;

	dev->request_unit = unit;
	if (dev->gateway)
	{
		u8 exception = EXC_GATEWAY_PATH_UNAVAILABLE;

		if (slot &&
		    slot->fwd.state != REMOTE_FORWARD_IDLE)
			exception = EXC_SLAVE_DEVICE_BUSY;	/* the transport has no free slot */
		else if (slot &&
			 req_len >= 1 &&
			 req_len <= REMOTE_PDU_MAX &&
			 dev->remote_ops)
		{
			slot->dev        = dev;
			slot->unit       = unit;
			slot->fwd        = (remote_forward_t){ .state = REMOTE_FORWARD_WAITING, .req_len = req_len,
								  .unit = dev->gateway_unit ? dev->gateway_unit : unit };
			memcpy(slot->fwd.req, req, req_len);
			if (dev->remote_ops->forward(dev->remote_ops->hub, dev->gateway_remote, &slot->fwd))
			{
				*decision = (fault_decision_t){ 0 };
				return 0;
			}
			slot->fwd.state = REMOTE_FORWARD_IDLE;
			exception       = EXC_SLAVE_DEVICE_BUSY;
		}
		len = modbus_exception(resp, req_len ? req[0] : 0, exception);
		len = modbus_finish_response(dev, rng, now_ms, req, req_len, resp, len, decision);
	}
	else
		len = modbus_handle_request(dev, rng, now_ms, req, req_len, resp, decision);

	net_obs_request(obs, peer, dev, unit, req[0], resp, len, decision);
	return len;
}

u32
net_forward_finish(net_obs_t* obs, const char* peer, net_forward_t* slot, rng_t* rng, u64 now_ms,
		   u8* resp, fault_decision_t* decision)
{
	device_t*	dev = slot->dev;
	u32		len = slot->fwd.resp_len;

	memcpy(resp, slot->fwd.resp, len);
	len = modbus_finish_response(dev, rng, now_ms, slot->fwd.req, slot->fwd.req_len, resp, len, decision);
	slot->fwd.state = REMOTE_FORWARD_IDLE;
	net_obs_request(obs, peer, dev, slot->unit, slot->fwd.req[0], resp, len, decision);
	return len;
}

void
net_forward_cancel(net_forward_t* slot)
{
	if (slot->fwd.state == REMOTE_FORWARD_WAITING &&
	    slot->dev->remote_ops)
		slot->dev->remote_ops->cancel(slot->dev->remote_ops->hub, &slot->fwd);
	slot->fwd.state = REMOTE_FORWARD_IDLE;
}

net_forward_t*
net_forward_table_slot(net_forward_table_t* table, const net_udp_peer_t* peer)
{
	for (u32 i = 0; i < ARRAY_COUNT(table->entries); i++)
	{
		if (table->entries[i].slot.fwd.state != REMOTE_FORWARD_IDLE)
			continue;
		table->entries[i].peer = *peer;
		return &table->entries[i].slot;
	}
	return &table->entries[0].slot;
}

net_forward_t*
net_forward_table_next_done(net_forward_table_t* table, u32* i, const net_udp_peer_t** peer)
{
	for (; *i < ARRAY_COUNT(table->entries); (*i)++)
	{
		net_peer_forward_t* entry = &table->entries[*i];

		if (entry->slot.fwd.state != REMOTE_FORWARD_DONE)
			continue;
		(*i)++;
		*peer = &entry->peer;
		return &entry->slot;
	}
	return NULL;
}

void
net_forward_table_cancel(net_forward_table_t* table)
{
	for (u32 i = 0; i < ARRAY_COUNT(table->entries); i++)
		net_forward_cancel(&table->entries[i].slot);
}

void
net_forward_table_poll_timeout(const net_forward_table_t* table, int* timeout_ms)
{
	for (u32 i = 0; i < ARRAY_COUNT(table->entries); i++)
	{
		if (table->entries[i].slot.fwd.state == REMOTE_FORWARD_DONE)
			*timeout_ms = 0;
	}
}

void
net_record_comm_error(net_obs_t* obs, device_t** devices, u32 count)
{
	net_obs_rejected(obs);
	for (u32 i = 0; i < count; i++)
	{
		device_t* dev = devices[i];

		dev->diag_comm_error_count = (u16)(dev->diag_comm_error_count + 1);
	}
}

void
pending_response_clear(pending_response_t* pending)
{
	pending->active = false;
	pending->len    = 0;
	pending->sent   = 0;
	pending->due_ms = 0;
}

bool
net_handle_hangup(pending_response_t* pending)
{
	pending_response_clear(pending);
	return false;
}

os_socket_t
net_tcp_listen(const char* bind_address, u16 port, int backlog)
{
	os_addr_t	addrs[NET_BIND_ADDR_MAX];
	u32		n = net_bind_addrs(bind_address, port, false, addrs);

	for (u32 i = 0; i < n; i++)
	{
		os_socket_t s = os_tcp_listen(&addrs[i], backlog);

		if (s != OS_SOCKET_INVALID)
			return s;
		if (i + 1 == n)
			LOG_WARN("cannot listen on %s:%u: %s", bind_address, port, os_last_error_text());
	}
	return OS_SOCKET_INVALID;
}

/* Wraps a response PDU in the MBAP header of its request and lets the frame hook see the frame. */
static u32
mbap_frame(net_obs_t* obs, const char* peer, const mbap_header_t* header, const u8* pdu, u32 pdu_len,
	   u8* out, const fault_decision_t* decision)
{
	mbap_header_t reply = *header;

	if (decision->drop ||
	    pdu_len == 0)
		return 0;
	reply.length = (u16)(pdu_len + 1);
	mbap_encode(out, &reply);
	memcpy(out + MBAP_HEADER_SIZE, pdu, pdu_len);
	return net_frame_trace(obs, NET_FRAME_SENT, peer, out, MBAP_HEADER_SIZE + pdu_len, MBAP_MAX_FRAME);
}

u32
net_mbap_respond(net_obs_t* obs, device_t** devices, u32 count, rng_t* rng, u64 now_ms, const char* peer,
		 const mbap_header_t* header, const u8* request, u8* out,
		 fault_decision_t* decision, net_forward_t* slot)
{
	u8		pdu[MODBUS_MAX_PDU];
	device_t*	dev     = net_find_device(devices, count, header->unit, false);
	u32		req_len = (u32)header->length - 1;
	u32		pdu_len = 0;
	bool		free_slot = slot && slot->fwd.state == REMOTE_FORWARD_IDLE;

	if (!dev)
	{
		pdu_len = modbus_exception(pdu, request[0], EXC_GATEWAY_TARGET_FAILED);
		net_obs_request(obs, peer, NULL, header->unit, request[0], pdu, pdu_len, NULL);
	}
	else
	{
		pdu_len = net_handle_pdu(obs, peer, dev, header->unit, rng, now_ms, request, req_len, pdu, decision,
					 slot);
		if (free_slot &&
		    slot->fwd.state != REMOTE_FORWARD_IDLE)
		{
			slot->header = *header;
			return 0;
		}
	}
	return mbap_frame(obs, peer, header, pdu, pdu_len, out, decision);
}

u32
net_mbap_forward_finish(net_obs_t* obs, rng_t* rng, u64 now_ms, const char* peer, net_forward_t* slot,
			u8* out, fault_decision_t* decision)
{
	u8	pdu[MODBUS_MAX_PDU];
	u32	pdu_len = net_forward_finish(obs, peer, slot, rng, now_ms, pdu, decision);

	return mbap_frame(obs, peer, &slot->header, pdu, pdu_len, out, decision);
}

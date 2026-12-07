/**
 * @file
 * @brief Link faults: triggers, verdicts and the corrupt byte.
 */
#include "net/net_link.h"
#include "vlib/macros.h"
#include <string.h>

#define NET_LINK_SEED_SALT	0x6c696e6b66617574ULL

static const char* const NET_LINK_KIND_NAME[NET_LINK_KINDS] = {
	[NET_LINK_DELAY]      = "delay",
	[NET_LINK_DROP]       = "drop",
	[NET_LINK_DISCONNECT] = "disconnect",
	[NET_LINK_CORRUPT]    = "corrupt",
	[NET_LINK_RESTART]    = "restart",
};

const char*
net_link_kind_name(net_link_kind_t kind)
{
	return (unsigned)kind < NET_LINK_KINDS ? NET_LINK_KIND_NAME[kind] : "";
}

void
net_link_seed(net_link_t* link, u32 seed)
{
	rng_seed(&link->rng, (u64)seed ^ NET_LINK_SEED_SALT);
}

void
net_link_set(net_link_t* link, net_link_kind_t kind, const net_link_fault_t* fault, u64 now_ms)
{
	link->by_kind[kind]  = *fault;
	link->present       |= (u8)(1u << kind);
	link->state[kind]    = (trigger_state_t){ 0 };
	link->start_ms[kind] = now_ms;
}

bool
net_link_clear(net_link_t* link, net_link_kind_t kind)
{
	if ((link->present & (1u << kind)) == 0)
		return false;
	link->present &= (u8)~(1u << kind);
	memset(&link->by_kind[kind], 0, sizeof(link->by_kind[kind]));
	link->state[kind] = (trigger_state_t){ 0 };
	return true;
}

net_link_verdict_t
net_link_decide(net_link_t* link, u64 now_ms)
{
	net_link_verdict_t	verdict = { 0 };
	bool			fired[NET_LINK_KINDS] = { 0 };

	if (!link ||
	    link->present == 0)
		return verdict;
	for (u32 i = 0; i < NET_LINK_KINDS; i++)
	{
		const net_link_fault_t*	fault = &link->by_kind[i];

		if ((link->present & (1u << i)) == 0)
			continue;
		fired[i] = trigger_fires(&link->rng, fault->percent,
					 &(trigger_schedule_t){ .id = fault->schedule_id,
								.count = fault->schedule_count,
								.steps = fault->schedule },
					 &link->state[i], now_ms, link->start_ms[i]);
	}
	if (fired[NET_LINK_RESTART])
	{
		verdict.restart = true;
		verdict.drop    = true;
		link->fired[NET_LINK_RESTART]++;
		link->restart.down         = true;
		link->restart.reopen_at_ms = now_ms + link->by_kind[NET_LINK_RESTART].delay_ms;
		return verdict;
	}
	if (fired[NET_LINK_DISCONNECT])
	{
		verdict.disconnect = true;
		verdict.drop       = true;
		link->fired[NET_LINK_DISCONNECT]++;
		return verdict;
	}
	if (fired[NET_LINK_DROP])
	{
		verdict.drop = true;
		link->fired[NET_LINK_DROP]++;
		return verdict;
	}
	if (fired[NET_LINK_DELAY])
	{
		verdict.delay_ms = link->by_kind[NET_LINK_DELAY].delay_ms;
		link->fired[NET_LINK_DELAY]++;
	}
	if (fired[NET_LINK_CORRUPT])
	{
		verdict.corrupt = true;
		link->fired[NET_LINK_CORRUPT]++;
	}
	return verdict;
}

void
net_link_corrupt(net_link_t* link, u8* buf, u32 len)
{
	if (len != 0)
		buf[rng_next(&link->rng) % len] ^= 0xFF;
}

net_link_action_t
net_link_reply(net_link_t* link, net_conn_t* conn, net_reply_t* reply, u64 now_ms)
{
	net_link_verdict_t	verdict;

	if (conn->link_decided)
		return NET_LINK_SEND;
	verdict = net_link_decide(link, now_ms);
	if (verdict.restart)
		return NET_LINK_DOWN;
	if (verdict.disconnect)
		return NET_LINK_CLOSE;
	if (verdict.drop)
		return NET_LINK_DROPPED;
	conn->link_decided = true;
	if (verdict.corrupt)
		net_link_corrupt(link, reply->buf, reply->len);
	if (verdict.delay_ms != 0)
	{
		conn->link_due_ms = MAX(reply->due_ms, now_ms) + verdict.delay_ms;
		reply->due_ms     = conn->link_due_ms;
	}
	return NET_LINK_SEND;
}

/**
 * @file
 * @brief Remotes of a context: queues, stepwise requests and delivery of replies.
 */
#include "api/remote.h"
#include "modbus/mbap.h"
#include "modbus/pdu.h"
#include "os/os_time.h"
#include "util/log.h"
#include "util/mqtt_wire.h"
#include "util/name.h"
#include <stdio.h>
#include <string.h>

_Static_assert(REMOTE_PDU_MAX == MODBUS_MAX_PDU, "a forwarded PDU must fit a Modbus PDU");

static void
pump_one(remote_t* r, u64 now_ms);

/* Queues one request and starts it at once when the remote is idle; false (counted, logged once)
 * when the queue is full or the remote unknown. */
static bool
enqueue(remote_hub_t* hub, u8 index, remote_request_t* req, u8 unit)
{
	remote_t* r = index < hub->count ? hub->remotes[index] : NULL;

	if (!r ||
	    r->removed)
		return false;
	if (r->mqtt)
	{
		r->dropped++;
		if (!r->drop_logged)
		{
			r->drop_logged = true;
			LOG_WARN("remote '%s': an mqtt publisher takes no Modbus requests (logged once)",
				 r->name);
		}
		return false;
	}
	req->unit = unit ? unit : r->unit;
	if (r->count >= REMOTE_QUEUE_MAX)
	{
		r->dropped++;
		if (!r->drop_logged)
		{
			r->drop_logged = true;
			LOG_WARN("remote '%s': request queue full (%d), dropping requests (logged once)",
				 r->name, REMOTE_QUEUE_MAX);
		}
		return false;
	}
	r->queue[(r->head + r->count++) % REMOTE_QUEUE_MAX] = *req;
	pump_one(r, os_now_ms());
	return true;
}

/* Counts a request an MQTT remote could not take, and says so once. */
static bool
drop_mqtt(remote_t* r, const char* why)
{
	r->dropped++;
	if (!r->drop_logged)
	{
		r->drop_logged = true;
		LOG_WARN("remote '%s': %s (logged once)", r->name, why);
	}
	return false;
}

/* A write to a topic: the value as text, published by the remote's connection. */
static bool
write_topic(remote_t* r, const char* topic, const val_t* value, bool as_float32)
{
	char	text[64];
	u32	len;

	if (value->type == VAL_BOOL)
		len = mqtt_text_bool(text, sizeof(text), value->b);
	else if (value->n >= -9.0e15 &&
		 value->n <= 9.0e15 &&
		 (f64)(s64)value->n == value->n)
		len = mqtt_text_int(text, sizeof(text), (s64)value->n);
	else
	{
		mqtt_float_text(text, sizeof(text), value->n, as_float32);
		len = (u32)strlen(text);
	}
	if (!mqtt_publisher_write(&r->pub, topic, (const u8*)text, len))
		return drop_mqtt(r, "no room for another write, dropping requests");
	r->sent++;
	return true;
}

static bool
op_write(remote_hub_t* hub, u8 remote, const remote_target_t* target, const val_t* value)
{
	remote_request_t	req = { .write = true, .space = target->space };
	u32			address = target->address;

	if (target->topic)
	{
		remote_t*	r = remote < hub->count ? hub->remotes[remote] : NULL;

		return r && !r->removed && r->mqtt && write_topic(r, target->topic, value, target->type == VT_F32);
	}

	if (target->type == VT_BOOL)
	{
		u16	raw = value->type == VAL_BOOL ? (value->b ? 0xFF00 : 0x0000) :
					   (value->n != 0 ? 0xFF00 : 0x0000);

		req.pdu[0] = FC_WRITE_SINGLE_COIL;
		req.pdu[3] = (u8)(raw >> 8);
		req.pdu[4] = (u8)raw;
		req.pdu_len = 5;
	}
	else
	{
		u16	regs[4];
		u32	width = value_width(target->type);
		f64	n     = value->type == VAL_BOOL ? (f64)value->b : value->n;

		/* A 16-bit register is sent raw (rounded, two's complement), so -1 and 65535 are the same register. */
		if (width == 1)
			regs[0] = (u16)((s64)(n < 0 ? n - 0.5 : n + 0.5) & 0xFFFF);
		else
			encode_value(target->type, target->order, target->byte_order, n, regs);
		if (width == 1)
		{
			req.pdu[0] = FC_WRITE_SINGLE_REGISTER;
			req.pdu[3] = (u8)(regs[0] >> 8);
			req.pdu[4] = (u8)regs[0];
			req.pdu_len = 5;
		}
		else
		{
			req.pdu[0] = FC_WRITE_MULTIPLE_REGISTERS;
			req.pdu[3] = 0;
			req.pdu[4] = (u8)width;
			req.pdu[5] = (u8)(2 * width);
			for (u32 i = 0; i < width; i++)
			{
				req.pdu[6 + 2 * i] = (u8)(regs[i] >> 8);
				req.pdu[7 + 2 * i] = (u8)regs[i];
			}
			req.pdu_len = (u8)(6 + 2 * width);
		}
	}
	req.pdu[1] = (u8)(address >> 8);
	req.pdu[2] = (u8)address;
	return enqueue(hub, remote, &req, target->unit);
}

static bool
op_read(remote_hub_t* hub, u8 remote, const remote_target_t* target, const remote_dest_t* dest)
{
	static const u8		codes[SPACE_COUNT] = {
		[SPACE_COIL]    = FC_READ_COILS,            [SPACE_DISCRETE] = FC_READ_DISCRETE_INPUTS,
		[SPACE_INPUT]   = FC_READ_INPUT_REGISTERS,  [SPACE_HOLDING]  = FC_READ_HOLDING_REGISTERS,
	};
	remote_request_t	req = { .write = false, .space = target->space, .type = target->type,
					.order = target->order, .byte_order = target->byte_order,
					.pdu_len = 5, .dest = *dest };

	if (target->topic)
	{
		remote_t*	r = remote < hub->count ? hub->remotes[remote] : NULL;

		if (!r ||
		    r->removed ||
		    !r->mqtt)
			return false;
		if (!mqtt_publisher_read(&r->pub, target->topic, dest, target->type == VT_BOOL))
			return drop_mqtt(r, "no room for another read, dropping requests");
		r->sent++;
		return true;
	}

	req.pdu[0] = codes[target->space];
	req.pdu[1] = (u8)(target->address >> 8);
	req.pdu[2] = (u8)target->address;
	req.pdu[3] = 0;
	req.pdu[4] = (u8)(target->type == VT_BOOL ? 1 : value_width(target->type));
	return enqueue(hub, remote, &req, target->unit);
}

static bool
op_forward(remote_hub_t* hub, u8 remote, remote_forward_t* fwd)
{
	remote_request_t req = { .forward = true, .fwd = fwd };

	return enqueue(hub, remote, &req, fwd->unit);
}

static void
op_cancel(remote_hub_t* hub, remote_forward_t* fwd)
{
	for (u32 i = 0; i < hub->count; i++)
	{
		remote_t* r = hub->remotes[i];

		if (r->busy &&
		    r->current.fwd == fwd)
			r->current.fwd = NULL;
		for (u32 q = 0; q < r->count; q++)
		{
			if (r->queue[(r->head + q) % REMOTE_QUEUE_MAX].fwd != fwd)
				continue;
			for (u32 k = q + 1; k < r->count; k++)
				r->queue[(r->head + k - 1) % REMOTE_QUEUE_MAX] = r->queue[(r->head + k) % REMOTE_QUEUE_MAX];
			r->count--;
			q--;
		}
	}
	fwd->state = REMOTE_FORWARD_IDLE;
}

static inline bool
op_ok(remote_hub_t* hub, u8 remote)
{
	return remote < hub->count && hub->remotes[remote]->ok;
}

static inline f64
op_age_ms(remote_hub_t* hub, u8 remote, u64 now_ms)
{
	remote_t*	r   = remote < hub->count ? hub->remotes[remote] : NULL;

	if (!r ||
	    !r->ever)
		return REMOTE_AGE_NEVER;
	return (f64)(now_ms > r->last_ok_ms ? now_ms - r->last_ok_ms : 0);
}

u32
remote_hub_arena_bytes(void)
{
	return sizeof(remote_t);
}

void
remote_hub_init(remote_hub_t* hub)
{
	memset(hub, 0, sizeof(*hub));
	hub->ops = (remote_ops_t){ .hub = hub, .write = op_write, .read = op_read, .ok = op_ok,
				   .age_ms = op_age_ms, .forward = op_forward, .cancel = op_cancel };
}

/* A zeroed remote: one that left the table, else a new one from the arena. */
static remote_t*
remote_take(remote_hub_t* hub, arena_t* arena)
{
	remote_t*	r = hub->spare_count ? hub->spare[--hub->spare_count] :
				ARENA_PUSH_ARRAY_ALIGNED(arena, remote_t, 1, 16);

	if (r)
		memset(r, 0, sizeof(*r));
	return r;
}

/* Gives the table place `index` up: its memory waits in the spare list. */
static inline void
remote_give(remote_hub_t* hub, u32 index)
{
	hub->spare[hub->spare_count++] = hub->remotes[index];
	hub->remotes[index] = NULL;
}

const char	REMOTE_NOMEM_TEXT[] = "out of memory while creating a remote";

/* Why a remote called `name` cannot be added, or NULL. */
static const char*
remote_new_refusal(const remote_hub_t* hub, const char* name)
{
	if (!name ||
	    !name_label_ok(name, REMOTE_NAME_MAX))
		return "a remote name is 1 to 31 letters, digits, '.', '-' or '_'";
	if (remote_hub_find(hub, name) != REMOTE_MAX)
		return "a remote with this name already exists";
	if (hub->count >= REMOTE_MAX)
		return "too many remotes (max 8 per context)";
	return NULL;
}

const char*
remote_hub_add(remote_hub_t* hub, arena_t* arena, const char* name, client_t* client, u8 unit,
	       const char* endpoint)
{
	remote_t* r = NULL;

	const char*	refusal = remote_new_refusal(hub, name);

	if (refusal)
		return refusal;
	r = remote_take(hub, arena);
	if (!r)
		return REMOTE_NOMEM_TEXT;
	strcpy(r->name, name);
	r->health.kind = ELK_OBJECT_REMOTE;
	r->health.name = r->name;
	r->health.sink = hub->health_sink;
	r->client = client;
	r->unit   = unit;
	snprintf(r->endpoint, sizeof(r->endpoint), "%s", endpoint);
	hub->remotes[hub->count++] = r;
	return NULL;
}

const char*
remote_hub_add_mqtt(remote_hub_t* hub, arena_t* arena, const char* name, const char* host,
		    u16 port, u32 seed, const elk_mqtt_options_t* mqtt,
		    const elk_tls_options_t* tls, device_t* const* devices, const u32* device_count,
		    const char* endpoint)
{
	remote_t*			r = NULL;
	mqtt_publisher_options_t	opts = { .devices = devices, .device_count = device_count, .seed = seed,
						 .retain = mqtt->retain, .username = mqtt->username, .password = mqtt->password,
						 .will_topic = mqtt->will_topic, .will_message = mqtt->will_message,
						 .will_retain = mqtt->will_retain, .subscribe = mqtt->subscribe, .qos = mqtt->qos,
						 .tls = tls };

	const char*	refusal = remote_new_refusal(hub, name);

	if (refusal)
		return refusal;
	r = remote_take(hub, arena);
	if (!r)
		return REMOTE_NOMEM_TEXT;
	strcpy(r->name, name);
	r->health.kind = ELK_OBJECT_REMOTE;
	r->health.name = r->name;
	r->health.sink = hub->health_sink;
	r->mqtt = true;
	if (!mqtt_publisher_init(&r->pub, &opts, host, port, name))
		return tls && tls->enabled ? "the broker address does not resolve or its TLS settings do not load (see the log)" :
					     "the broker address does not resolve";
	snprintf(r->endpoint, sizeof(r->endpoint), "%s", endpoint);
	hub->remotes[hub->count++] = r;
	return NULL;
}

u32
remote_hub_find(const remote_hub_t* hub, const char* name)
{
	for (u32 i = 0; i < hub->count; i++)
	{
		if (!hub->remotes[i]->removed &&
		    strcmp(hub->remotes[i]->name, name) == 0)
			return i;
	}
	return REMOTE_MAX;
}

void
remote_hub_truncate(remote_hub_t* hub, u32 count)
{
	for (u32 i = count; i < hub->count; i++)
	{
		if (hub->remotes[i]->removed)
			;
		else if (hub->remotes[i]->mqtt)
			mqtt_publisher_close(&hub->remotes[i]->pub);
		else
			client_free(hub->remotes[i]->client);
		hub->remotes[i]->client = NULL;
		hub->remotes[i] = NULL;	/* not spare: the caller pops the arena these came from */
	}
	if (count < hub->count)
		hub->count = count;
}

void
remote_hub_remove(remote_hub_t* hub, u32 index)
{
	remote_t*	r = hub->remotes[index];

	/* Whoever waits for a forwarded reply gets the exception of a path that is gone. */
	for (u32 q = 0; q <= r->count; q++)
	{
		remote_request_t*	req = q == 0 ? &r->current : &r->queue[(r->head + q - 1) % REMOTE_QUEUE_MAX];

		if ((q == 0 && !r->busy) ||
		    !req->forward ||
		    !req->fwd)
			continue;
		req->fwd->resp_len = modbus_exception(req->fwd->resp, req->fwd->req[0], EXC_GATEWAY_PATH_UNAVAILABLE);
		req->fwd->state    = REMOTE_FORWARD_DONE;
		req->fwd           = NULL;
	}
	if (r->mqtt)
		mqtt_publisher_close(&r->pub);
	else
		client_free(r->client);
	r->client     = NULL;
	r->mqtt       = false;
	r->removed    = true;
	r->busy       = false;
	r->ok         = false;
	r->ever       = false;
	r->count      = 0;
	r->name[0]    = '\0';
	r->endpoint[0] = '\0';
	while (hub->count > 0 &&
	       hub->remotes[hub->count - 1]->removed)
		remote_give(hub, --hub->count);
}

void
remote_hub_forget_device(remote_hub_t* hub, const device_t* dev)
{
	for (u32 i = 0; i < hub->count; i++)
	{
		remote_t*	r = hub->remotes[i];
		u32		kept = 0;

		if (r->mqtt)
			mqtt_publisher_forget_device(&r->pub, dev);
		if (r->busy &&
		    r->current.dest.dev == dev)
			r->current.dest.dev = NULL;
		for (u32 q = 0; q < r->count; q++)
		{
			remote_request_t*	req = &r->queue[(r->head + q) % REMOTE_QUEUE_MAX];

			if (!req->forward &&
			    !req->write &&
			    req->dest.dev == dev)
				continue;
			r->queue[(r->head + kept++) % REMOTE_QUEUE_MAX] = *req;
		}
		r->count = kept;
	}
}

u32
remote_hub_live(const remote_hub_t* hub)
{
	u32	n = 0;

	for (u32 i = 0; i < hub->count; i++)
		n += !hub->remotes[i]->removed;
	return n;
}

remote_t*
remote_hub_nth(const remote_hub_t* hub, u32 n)
{
	for (u32 i = 0; i < hub->count; i++)
	{
		if (hub->remotes[i]->removed)
			continue;
		if (n-- == 0)
			return hub->remotes[i];
	}
	return NULL;
}

void
remote_hub_close(remote_hub_t* hub)
{
	for (u32 i = 0; i < hub->count; i++)
	{
		if (hub->remotes[i]->removed)
			continue;
		if (hub->remotes[i]->mqtt)
			mqtt_publisher_close(&hub->remotes[i]->pub);
		else
			client_free(hub->remotes[i]->client);
		hub->remotes[i]->client = NULL;
	}
}

/* Puts a read reply in its destination: the value of the one coil or register asked for. */
/* Stores what a read brought in the point or variable it names. */
static void
store_reply(remote_t* r, const remote_dest_t* d, val_t value)
{
	bool	ok;

	if (!d->dev)	/* its device was removed while the request was in flight */
		return;
	if (!d->to_point)
	{
		*d->var = value;
		return;
	}
	ok = d->host ?
	     device_set_point_host(d->dev, (space_kind_t)d->space, d->address, &value) :
	     device_set_point(d->dev, (space_kind_t)d->space, d->address, &value);
	if (!ok &&
	    !r->deliver_logged)
	{
		r->deliver_logged = true;
		LOG_WARN("remote '%s': cannot store a reply in %s %u of device '%s' (logged once)", r->name,
			 space_name((space_kind_t)d->space), d->address, d->dev->name);
	}
}

static void
deliver(remote_t* r, const remote_request_t* req, const u8* reply, u32 len)
{
	val_t			value;

	if (req->type == VT_BOOL)
		value = (val_t){ .type = VAL_BOOL, .b = (reply[2] & 1) != 0 };
	else
	{
		u16	regs[4];

		for (u32 i = 0; i < value_width(req->type); i++)
			regs[i] = (u16)(((u32)reply[2 + 2 * i] << 8) | reply[3 + 2 * i]);
		value = (val_t){ .type = VAL_NUM, .n = decode_value(req->type, req->order, req->byte_order, regs) };
	}
	(void)len;
	store_reply(r, &req->dest, value);
}

static void
complete(remote_t* r, elk_result_t st, const u8* reply, u32 len, u64 now_ms)
{
	bool answered = st == ELK_OK || st == ELK_ERR_MODBUS_EXCEPTION;

	r->busy = false;
	if (r->current.forward)
	{
		remote_forward_t*	f = r->current.fwd;

		if (f &&
		    ((st == ELK_OK && len >= 1) ||
		     (st == ELK_ERR_MODBUS_EXCEPTION && len >= 2)))
		{
			memcpy(f->resp, reply, len);
			f->resp_len = len;
		}
		else if (f)
			f->resp_len = modbus_exception(f->resp, f->req[0],
						       st == ELK_ERR_TIMEOUT ? EXC_GATEWAY_TARGET_FAILED :
						       EXC_GATEWAY_PATH_UNAVAILABLE);
		if (f)
			f->state = REMOTE_FORWARD_DONE;
		r->current.fwd = NULL;
	}
	else if (st == ELK_OK &&
		 !r->current.write)
	{
		/* A read of one point answers with a byte count and its data. */
		bool bit  = r->current.type == VT_BOOL;
		u32  data = bit ? 1u : 2 * value_width(r->current.type);

		if (len < 2 + data ||
		    reply[1] != data)
		{
			client_set_error(r->client, "malformed reply to a read of one point");
			st       = ELK_ERR_FRAME;
			answered = false;
		}
		else
			deliver(r, &r->current, reply, len);
	}
	if (answered)
	{
		r->ok         = true;
		r->ever       = true;
		r->last_ok_ms = now_ms;
		if (r->down_logged)
			LOG_INFO("remote '%s' answers again", r->name);
		r->down_logged = false;
	}
	else
		r->ok = false;
	if (st == ELK_OK)
	{
		r->replied++;
		r->error[0] = '\0';
		return;
	}
	r->failed++;
	snprintf(r->error, sizeof(r->error), "%s", client_error(r->client));
	if (!r->down_logged &&
	    !answered)
	{
		r->down_logged = true;
		LOG_WARN("remote '%s': %s", r->name, r->error);
	}
}

/* Starts the next queued request when idle and steps the one in flight, until one has to wait. */
/* Steps an mqtt publisher's medium and refreshes the plain link state people read. */
static void
pump_mqtt(remote_t* r, u64 now_ms)
{
	net_tcp_out_step(&r->pub.out, 0);
	r->ok = mqtt_publisher_up(&r->pub);
	if (r->ok)
	{
		if (!r->ever)
			LOG_INFO("remote '%s': the broker accepted the connection", r->name);
		r->ever       = true;
		r->last_ok_ms = now_ms;
	}
	{
		remote_dest_t	dest;
		val_t		value;

		while (mqtt_publisher_next_value(&r->pub, &dest, &value))
		{
			r->replied++;
			store_reply(r, &dest, value);
		}
	}
}

static void
pump_one(remote_t* r, u64 now_ms)
{
	if (r->removed)
		return;
	if (r->mqtt)
	{
		pump_mqtt(r, now_ms);
		return;
	}
	for (u32 guard = 0; guard <= REMOTE_QUEUE_MAX; guard++)
	{
		u8		reply[REMOTE_PDU_MAX];
		u32		len = 0;
		elk_result_t	st;

		if (!r->busy)
		{
			if (r->count == 0)
				return;
			r->current = r->queue[r->head];
			r->head    = (r->head + 1) % REMOTE_QUEUE_MAX;
			r->count--;
			r->sent++;
			r->busy = true;
			st = r->current.forward ?
			     client_begin(r->client, r->current.unit, r->current.fwd->req, r->current.fwd->req_len) :
			     client_begin(r->client, r->current.unit, r->current.pdu, r->current.pdu_len);
			if (st != ELK_OK)
			{
				complete(r, st, reply, 0, now_ms);
				continue;
			}
		}
		st = client_step(r->client, reply, sizeof(reply), &len);
		if (st == ELK_PENDING)
			return;
		complete(r, st, reply, len, now_ms);
	}
}

elk_state_t
remote_health(remote_t* r, u64 now_ms, char* detail, u32 cap)
{
	elk_state_t	state = ELK_STATE_STARTING;
	const char*	text = "";

	if (r->ok)
		state = ELK_STATE_UP;
	else if (r->mqtt)
	{
		/* A retry is scheduled once an attempt failed or the session was lost. */
		if (r->ever ||
		    r->pub.out.retry_at_ms != 0)
		{
			state = ELK_STATE_DOWN;
			text  = r->ever ? "the broker connection was lost" : "the broker is not reachable";
		}
	}
	else if (r->failed > 0)
	{
		state = ELK_STATE_DOWN;
		text  = r->error;
	}
	health_note(&r->health, state, text, now_ms);
	if (detail &&
	    cap > 0)
		snprintf(detail, cap, "%s", text);
	return state;
}

void
remote_hub_pump(remote_hub_t* hub, u64 now_ms)
{
	for (u32 i = 0; i < hub->count; i++)
	{
		pump_one(hub->remotes[i], now_ms);
		if (!hub->remotes[i]->removed)
			remote_health(hub->remotes[i], now_ms, NULL, 0);
	}
}

u32
remote_hub_gather(remote_hub_t* hub, os_wait_entry_t* out, u32 cap, u64 now_ms, int* timeout_ms)
{
	u32		n   = 0;

	remote_hub_pump(hub, now_ms);
	for (u32 i = 0; i < hub->count && n < cap; i++)
	{
		remote_t*	r = hub->remotes[i];
		os_wait_entry_t	e;
		u64		until = 0;
		u64		left;

		if (r->mqtt)
		{
			if (!net_tcp_out_wait_entry(&r->pub.out, &e, now_ms, &until))
				continue;
		}
		else if (!r->busy ||
			 !client_wait_entry(r->client, &e, &until))
			continue;
		left = until > now_ms ? until - now_ms : 0;
		if (*timeout_ms < 0 || left < (u64)*timeout_ms)
			*timeout_ms = (int)left;
		if (os_socket_valid(e.fd))
			out[n++] = e;
	}
	return n;
}

static inline void
wait_ready(remote_hub_t* hub, u64 now_ms)
{
	remote_hub_pump(hub, now_ms);
}

static u32
wait_remotes(remote_hub_t* hub, net_remote_stat_t* out, u32 cap, u64 now_ms)
{
	u32		n   = 0;

	for (u32 i = 0; i < hub->count && n < cap; i++)
	{
		remote_t*	r = hub->remotes[i];

		if (r->removed)
			continue;
		out[n] = (net_remote_stat_t){
			.ok       = r->ok,
			.replied  = r->ever,
			.age_ms   = r->ever && now_ms > r->last_ok_ms ? now_ms - r->last_ok_ms : 0,
			.sent     = r->mqtt ? r->pub.published : r->sent,
			.answered = r->mqtt ? r->pub.published : r->replied,
			.failed   = r->mqtt ? r->pub.dropped_fault + r->pub.dropped_full : r->failed,
			.dropped  = r->mqtt ? 0 : r->dropped,
			.queued   = r->mqtt ? 0 : r->count,
		};
		snprintf(out[n].name, sizeof(out[n].name), "%s", r->name);
		snprintf(out[n].state, sizeof(out[n].state), "%s", health_state_name(remote_health(r, now_ms, NULL, 0)));
		snprintf(out[n].error, sizeof(out[n].error), "%s", r->error);
		n++;
	}
	return n;
}

net_wait_hook_t
remote_hub_wait_hook(remote_hub_t* hub)
{
	return (net_wait_hook_t){ .hub = hub, .gather = remote_hub_gather, .ready = wait_ready,
				  .remotes = wait_remotes };
}

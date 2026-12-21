/**
 * @file
 * @brief Public C API: the remotes of a context (elk_add_remote(), remote health, remote reads and writes).
 */
#include "api/elk_internal.h"

/**
 * @brief Validates a remote and opens its client into @p out; the context takes nothing yet.
 *        An mqtt remote has no client (the hub connects it), so @p out is NULL.
 */
elk_result_t
remote_open(elk_t* ctx, const char* name, const elk_client_options_t* options, const elk_id_t* device,
	    elk_client_t** out)
{
	client_options_t o;
	bool		serial;
	const char*	address;
	elk_result_t	result;

	*out = NULL;
	if (!name ||
	    !options)
		return fail(ctx, ELK_ERR_INVALID, "a remote needs a name and client options");
	if (client_options_from_public(options, &o) != ELK_OK)
		return fail(ctx, ELK_ERR_INVALID, "%s", elk_last_error(NULL));
	serial  = o.link.kind == ELK_LINK_SERIAL;
	address = o.link.kind == ELK_LINK_TCP ? o.link.tcp.address : o.link.kind == ELK_LINK_UDP ? o.link.udp.address : NULL;
	if (o.transport == XPORT_MQTT)
	{
		if (!address ||
		    !address[0])
			return fail(ctx, ELK_ERR_INVALID, "an mqtt remote needs the broker address");
	}
	if (!serial &&
	    address &&
	    !os_ip_is_literal(address))
		return fail(ctx, ELK_ERR_INVALID,
			    "remote address '%s' must be an IP address (a name would be resolved while the endpoints wait)",
			    address);
	if (o.transport == XPORT_MQTT)
	{
		if (serial)
			return fail(ctx, ELK_ERR_INVALID, "an mqtt remote takes no serial options");
		if (o.link.kind == ELK_LINK_TCP &&
		    o.link.tcp.tls.enabled &&
		    !net_tls_supported())
			return fail(ctx, ELK_ERR_UNSUPPORTED, "an mqtt remote with tls needs a build with TLS");
		const char*	login = mqtt_login_error(o.mqtt.username, o.mqtt.password);

		if (!login)
			login = mqtt_will_error(o.mqtt.will_topic, o.mqtt.will_message);

		if (login)
			return fail(ctx, ELK_ERR_INVALID, "%s", login);
		if (o.mqtt.websocket)
			return fail(ctx, ELK_ERR_INVALID, "mqtt.websocket is for an endpoint: a remote connects over TCP");
		if (o.mqtt.qos > 2)
			return fail(ctx, ELK_ERR_INVALID, "the MQTT QoS is 0, 1 or 2");
	}
	else if (!device ||
		 device->protocol != ELK_PROTOCOL_MODBUS)
		return fail(ctx, ELK_ERR_INVALID, "a Modbus remote needs a Modbus device id (ELK_MODBUS_UNIT())");
	else if (device->address == 0 ||
		 (!transport_is(o.transport, TRANSPORT_MBAP) && device->address > 247) ||
		 device->address > 255)
		return fail(ctx, ELK_ERR_INVALID, "remote unit id %u is outside the valid range", device->address);
	if (ctx->remotes.count >= REMOTE_MAX)
		return fail(ctx, ELK_ERR_INVALID, "too many remotes (max %d per context)", ELK_MAX_REMOTES);
	if (o.transport == XPORT_MQTT)
		return ELK_OK;
	result = elk_client_open(options, out);
	if (result != ELK_OK)
		return fail(ctx, result, "%s", elk_last_error(NULL));
	return ELK_OK;
}

/** @brief Adds a remote that remote_open() accepted; takes the client, which it closes on failure. */
elk_result_t
remote_commit(elk_t* ctx, const char* name, const elk_client_options_t* options, const elk_id_t* device,
	      elk_client_t* client)
{
	char		endpoint[ELK_MAX_REMOTE_ADDRESS];
	const char*	text;

	if (options->framing == ELK_FRAMING_MQTT)
	{
		const elk_tls_options_t*	tls = &options->link.tcp.tls;
		u16	port = options->link.tcp.port ? options->link.tcp.port : tls->enabled ? 8883 : 1883;

		snprintf(endpoint, sizeof(endpoint), "mqtt %s:%u", options->link.tcp.address, port);
		text = remote_hub_add_mqtt(&ctx->remotes, ctx->arena, name, options->link.tcp.address, port, 0,
					   &options->mqtt, tls,
					   ctx->devices, &ctx->device_count, endpoint);
	}
	else
	{
		describe_endpoint(options, endpoint, sizeof(endpoint));
		text = remote_hub_add(&ctx->remotes, ctx->arena, name, client, (u8)device->address, endpoint);
	}
	if (text)
	{
		elk_client_close(client);
		return fail(ctx, text == REMOTE_NOMEM_TEXT ? ELK_ERR_NOMEM : ELK_ERR_INVALID,
			    "remote '%s': %s", name, text);
	}
	return ELK_OK;
}

elk_result_t
elk_add_remote(elk_t* ctx, const char* name, const elk_client_options_t* options,
			  const elk_id_t* device)
{
	elk_client_t*	client = NULL;
	elk_result_t	result;
	LOCK(ctx);

	result = remote_open(ctx, name, options, device, &client);
	if (result != ELK_OK)
		return result;
	return remote_commit(ctx, name, options, device, client);
}

elk_result_t
elk_remove_remote(elk_t* ctx, const char* name)
{
	u32 index;
	LOCK(ctx);

	if (!ctx ||
	    !name)
		return ELK_ERR_INVALID;
	index = remote_hub_find(&ctx->remotes, name);
	if (index == REMOTE_MAX)
		return fail(ctx, ELK_ERR_INVALID, "no remote called '%s'", name);
	for (u32 i = 0; i < ctx->device_count; i++)
	{
		if (device_uses_remote(ctx->devices[i], (u8)index))
			return fail(ctx, ELK_ERR_INVALID, "remote '%s' is used by device '%s'; remove the device first",
				    name, ctx->devices[i]->name);
	}
	remote_hub_remove(&ctx->remotes, index);
	return ELK_OK;
}

static elk_result_t
fill_remote_info(const remote_t* r, elk_remote_info_t* out)
{
	u64 now = os_now_ms();

	memset(out, 0, sizeof(*out));
	out->name = r->name;
	out->address = r->endpoint;
	if (!r->mqtt)
		out->device = (elk_id_t){ .protocol = ELK_PROTOCOL_MODBUS, .address = r->unit };
	out->ok          = r->ok;
	out->has_replied = r->ever;
	out->age_ms      = r->ever && now > r->last_ok_ms ? now - r->last_ok_ms : 0;
	out->sent        = r->sent;
	out->replied     = r->replied;
	out->failed      = r->failed;
	out->dropped     = r->dropped;
	out->queued      = r->count;
	snprintf(out->last_error, sizeof(out->last_error), "%s", r->error);
	return ELK_OK;
}

elk_result_t
elk_remote_info(const elk_t* ctx, const char* name, elk_remote_info_t* out)
{
	u32 index;
	LOCK(ctx);

	if (!ctx ||
	    !name ||
	    !out)
		return ELK_ERR_INVALID;
	index = remote_hub_find(&ctx->remotes, name);
	if (index == REMOTE_MAX)
		return ELK_ERR_INVALID;
	return fill_remote_info(ctx->remotes.remotes[index], out);
}

elk_result_t
elk_health(const elk_t* ctx, elk_object_kind_t kind, const char* name, elk_health_t* out)
{
	u64	now = os_now_ms();
	LOCK(ctx);

	if (!ctx ||
	    !name ||
	    !out)
		return ELK_ERR_INVALID;
	memset(out, 0, sizeof(*out));
	out->kind = kind;
	if (kind == ELK_OBJECT_ENDPOINT)
	{
		api_endpoint_t*	e = NULL;

		for (u32 i = 0; i < ELK_MAX_ENDPOINTS && !e; i++)
		{
			if (ctx->endpoints[i] &&
			    ctx->endpoints[i]->in_use &&
			    strcmp(ctx->endpoints[i]->strings.id, name) == 0)
				e = ctx->endpoints[i];
		}
		if (!e)
			return ELK_ERR_INVALID;
		out->name = e->strings.id;
		out->state    = endpoint_health(&e->endpoint, now, out->detail, sizeof(out->detail));
		out->since_ms = now - e->endpoint.health.since_ms;
		out->changes  = e->endpoint.health.changes;
		return ELK_OK;
	}
	if (kind == ELK_OBJECT_REMOTE)
	{
		u32	index = remote_hub_find(&ctx->remotes, name);
		remote_t*	r;

		if (index == REMOTE_MAX)
			return ELK_ERR_INVALID;
		r = ctx->remotes.remotes[index];
		out->name = r->name;
		out->state    = remote_health(r, now, out->detail, sizeof(out->detail));
		out->since_ms = now - r->health.since_ms;
		out->changes  = r->health.changes;
		return ELK_OK;
	}
	return ELK_ERR_INVALID;
}

elk_result_t
elk_set_state_hook(elk_t* ctx, elk_state_fn fn, void* user)
{
	LOCK(ctx);

	if (!ctx)
		return ELK_ERR_INVALID;
	ctx->health_sink = (health_sink_t){ .fn = fn, .user = user };
	return ELK_OK;
}

/* Checks the target of elk_remote_write() and elk_remote_read() and fills the one the remotes
 * take: a bit table is a bool, a register table a numeric type of 1, 2 or 4 registers. */
static elk_result_t
remote_target(elk_t* ctx, const char* name, const elk_target_t* target, bool write,
	      remote_target_t* out, u32* index)
{
	const elk_id_t*	id    = target ? ids_find(target->ids, ELK_PROTOCOL_COUNT, ELK_PROTOCOL_MODBUS) : NULL;
	elk_modbus_space_t	space = id ? id->space : ELK_MODBUS_SPACE_COUNT;
	bool		bit   = space == ELK_MODBUS_COIL || space == ELK_MODBUS_DISCRETE;
	u32		width = 0;

	if (!name ||
	    !target)
		return fail(ctx, ELK_ERR_INVALID, "a remote call needs a remote name and a target");
	*index = remote_hub_find(&ctx->remotes, name);
	if (*index == REMOTE_MAX)
		return fail(ctx, ELK_ERR_INVALID, "unknown remote '%s'", name);
	if (ctx->remotes.remotes[*index]->mqtt)
	{
		const elk_id_t*	topic = ids_find(target->ids, ELK_PROTOCOL_COUNT, ELK_PROTOCOL_MQTT);

		if (!topic ||
		    !topic->mqtt ||
		    strlen(topic->mqtt) > MQTT_TOPIC_MAX ||
		    !mqtt_topic_name_ok(topic->mqtt, (u32)strlen(topic->mqtt)))
			return fail(ctx, ELK_ERR_INVALID, "remote '%s' is an mqtt publisher: its target is an MQTT topic "
				    "of 1 to %d bytes without wildcards", name, MQTT_TOPIC_MAX);
		if (target->type == ELK_TYPE_STRING ||
		    (unsigned)target->type > ELK_TYPE_STRING)
			return fail(ctx, ELK_ERR_INVALID, "a remote carries booleans and numbers");
		*out = (remote_target_t){
			.space = (u8)(target->type == ELK_TYPE_BOOL ? SPACE_COIL : SPACE_HOLDING),
			.type  = target->type == ELK_TYPE_BOOL ? VT_BOOL : (value_type_t)target->type,
			.topic = topic->mqtt,
		};
		return ELK_OK;
	}
	if (!bit &&
	    space != ELK_MODBUS_HOLDING &&
	    space != ELK_MODBUS_INPUT)
		return fail(ctx, ELK_ERR_INVALID, "the target has no Modbus table");
	if (write &&
	    (space == ELK_MODBUS_DISCRETE || space == ELK_MODBUS_INPUT))
		return fail(ctx, ELK_ERR_INVALID, "the discrete and input tables are read-only");
	if (target->device.protocol != ELK_PROTOCOL_NONE &&
	    (target->device.protocol != ELK_PROTOCOL_MODBUS ||
	     target->device.address < 1 ||
	     target->device.address > 247))
		return fail(ctx, ELK_ERR_INVALID,
			    "the device of a remote target is ELK_MODBUS_UNIT(1-247), or left out for the remote's own unit");
	if (target->count > 1)
		return fail(ctx, ELK_ERR_INVALID, "a remote moves one value: count must be 0 or 1");
	if ((unsigned)target->word_order > ELK_WORDS_LOW_FIRST ||
	    (unsigned)target->byte_order > ELK_BYTES_LITTLE)
		return fail(ctx, ELK_ERR_INVALID, "unknown word or byte order");
	switch (target->type)
	{
		case ELK_TYPE_U16:
		case ELK_TYPE_S16:	width = 1; break;
		case ELK_TYPE_U32:
		case ELK_TYPE_S32:
		case ELK_TYPE_F32:	width = 2; break;
		case ELK_TYPE_U64:
		case ELK_TYPE_S64:
		case ELK_TYPE_F64:	width = 4; break;
		case ELK_TYPE_BOOL:
		case ELK_TYPE_STRING:
		default:		break;
	}
	if (!bit &&
	    width == 0)
		return fail(ctx, ELK_ERR_INVALID, "a remote carries numbers: the type of a register target is U16 to F64");
	if (id->address + (bit ? 1u : width) > 0x10000)
		return fail(ctx, ELK_ERR_INVALID, "the target runs past address 65535");
	*out = (remote_target_t){
		.unit       = (u8)target->device.address,
		.space      = (u8)space,
		.address    = id->address,
		.type       = bit ? VT_BOOL : (value_type_t)target->type,
		.order      = (word_order_t)target->word_order,
		.byte_order = (byte_order_t)target->byte_order,
	};
	return ELK_OK;
}

elk_result_t
elk_remote_write(elk_t* ctx, const char* name, const elk_target_t* target, const elk_value_t* value)
{
	remote_target_t	t = { 0 };
	val_t		v;
	u32		index = 0;
	elk_result_t	result = ELK_OK;
	LOCK(ctx);

	if (!ctx)
		return ELK_ERR_INVALID;
	result = remote_target(ctx, name, target, true, &t, &index);
	if (result != ELK_OK)
		return result;
	if (!value)
		return fail(ctx, ELK_ERR_INVALID, "a value is required");
	if (t.type == VT_BOOL)
	{
		if (value->type != ELK_TYPE_BOOL)
			return fail(ctx, ELK_ERR_INVALID, "a coil takes a bool value");
		v = (val_t){ .type = VAL_BOOL, .b = value->value.as_bool };
	}
	else
	{
		f64 n = 0;

		if ((unsigned)value->type != (target->type))
			return fail(ctx, ELK_ERR_INVALID, "the value is not of the type of the target");
		switch (value->type)
		{
			case ELK_TYPE_U16:	n = value->value.as_u16; break;
			case ELK_TYPE_S16:	n = value->value.as_s16; break;
			case ELK_TYPE_U32:	n = value->value.as_u32; break;
			case ELK_TYPE_S32:	n = value->value.as_s32; break;
			case ELK_TYPE_F32:	n = value->value.as_f32; break;
			case ELK_TYPE_F64:	n = value->value.as_f64; break;
			case ELK_TYPE_U64:
			case ELK_TYPE_S64:
			{
				bool neg = value->type == ELK_TYPE_S64 && value->value.as_s64 < 0;
				u64  mag = value->type == ELK_TYPE_U64 ? value->value.as_u64 :
					   neg ? (u64)0 - (u64)value->value.as_s64 : (u64)value->value.as_s64;

				if (mag > ((u64)1 << 53))
					return fail(ctx, ELK_ERR_INVALID,
						    "a remote carries numbers as doubles: a 64-bit integer above 2^53 is refused");
				n = neg ? -(f64)mag : (f64)mag;
			} break;
			case ELK_TYPE_BOOL:
			case ELK_TYPE_STRING:
			default:
				return fail(ctx, ELK_ERR_INVALID, "the value has no register encoding");
		}
		v = (val_t){ .type = VAL_NUM, .n = n };
	}
	if (!ctx->remotes.ops.write(ctx->remotes.ops.hub, (u8)index, &t, &v))
		return fail(ctx, ELK_ERR_INVALID, "remote '%s': request queue full", name);
	return ELK_OK;
}

elk_result_t
elk_remote_read(elk_t* ctx, const char* name, const elk_target_t* target, const char* device,
		   const char* point)
{
	remote_target_t	t = { 0 };
	u32		index = 0;
	u32		index_point;
	space_kind_t	into_space;
	remote_dest_t	dest;
	elk_result_t	result = ELK_OK;
	LOCK(ctx);

	if (!ctx)
		return ELK_ERR_INVALID;
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "a remote read needs a device of the context: no device is named '%s'",
			    device ? device : "(null)");
	result = remote_target(ctx, name, target, false, &t, &index);
	if (result != ELK_OK)
		return result;
	index_point = point ? device_find_point_named(dev, point) : DEVICE_MAX_POINTS;
	if (index_point == DEVICE_MAX_POINTS ||
	    dev->points[index_point].type == VT_STRING ||
	    dev->points[index_point].space == SPACE_NONE)
		return fail(ctx, ELK_ERR_INVALID, "the target must be a mapped, non-string point of the device");
	into_space = dev->points[index_point].space;
	if (space_is_bit((space_kind_t)t.space) != space_is_bit(into_space))
		return fail(ctx, ELK_ERR_INVALID, "a bit is read into a coil or discrete input, a register into a register");
	dest = (remote_dest_t){ .dev = dev, .to_point = true, .host = true, .space = (u8)into_space,
				.address = dev->points[index_point].address };
	if (!ctx->remotes.ops.read(ctx->remotes.ops.hub, (u8)index, &t, &dest))
		return fail(ctx, ELK_ERR_INVALID, "remote '%s': request queue full", name);
	return ELK_OK;
}


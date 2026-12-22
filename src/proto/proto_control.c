/**
 * @file
 * @brief Runtime control API: routing, a small JSON reader and writer, and the device and
 *        fault operations behind `/api/`.
 */
#include "proto/proto_control.h"
#include "device/fault.h"
#include "device/point_options.h"
#include "net/net_bind.h"
#include "net/net_link.h"
#include "proto/proto_obs.h"
#include "os/os_time.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct body_t body_t;

/** @brief Limits of the runtime control request bodies. */
enum
{
	MAX_VALUES   = 512,	/**< a 1024-byte body holds at most this many numbers */
	MAX_REGISTERS = 125,
	MAX_BITS     = 2000,
	POINTS_DEFAULT_LIMIT = 100,
	POINTS_MAX_LIMIT     = 200,	/* ~125 bytes each without a note */
	POINT_ENTRY_MAX      = 1620,	/* worst entry: fields, a name, a note and a unit, each escaped to 6 bytes per byte */
	ACTIONS_DEFAULT_LIMIT = 50,
	ACTIONS_MAX_LIMIT    = 256,
	ACTION_ENTRY_MAX     = 4096,	/* worst case of one listed action: 16 params with 63-char names */
};

static const char* const EVENT_NAMES[] = {
	[ACTION_ON_READ]  = "read",
	[ACTION_ON_WRITE] = "write",
};

static const char* const VAL_TYPE_NAMES[] = {
	[VAL_BOOL] = "bool",
	[VAL_NUM]  = "number",
};

/** @brief The JSON fields a request body may carry; a body with any other key is rejected. */
enum { F_VALUES, F_VALUE, F_PERCENT, F_DELAY_MS, F_EXCEPTION_CODE, F_MODE, F_NAME, F_UNIT, F_SPACE, F_TYPE, F_ADDRESS, F_MIN, F_MAX, F_CASES, F_LINK, F_FRAMING, F_PORT, F_COUNT };

/** @brief The bit of field @p f in a mask of allowed fields. */
#define FIELD(f)	(1u << (f))

/** @brief The fields the routes of values, faults and actions take; the others belong to the routes that add things. */
#define FIELDS_VALUES	(FIELD(F_VALUES) | FIELD(F_VALUE) | FIELD(F_PERCENT) | FIELD(F_DELAY_MS) | FIELD(F_EXCEPTION_CODE) | FIELD(F_MODE) | FIELD(F_NAME))

/** @brief A parsed control request body. */
struct body_t
{
	bool	has[F_COUNT];
	f64	num[F_COUNT];		/**< the numeric fields: F_VALUE, F_PERCENT, F_DELAY_MS, F_EXCEPTION_CODE, F_UNIT */
	u32	value_count;
	f64	values[MAX_VALUES];
	char	mode[16];
	char	name[MACHINE_NAME_MAX];
	char	space[16];
	char	type[16];
	char	cases[800];		/**< F_CASES: the text of the `(on ...)` cases of a function */
	char	link[8];		/**< F_LINK: tcp or udp */
	char	framing[8];		/**< F_FRAMING: mbap, rtu, ascii or mqtt */
	char	host[64];		/**< F_ADDRESS given as a string: where an endpoint listens or a remote connects */
	char	unit_text[16];		/**< F_UNIT given as a string: the unit of a point */
};

static const char* const BODY_KEYS[F_COUNT] = {
	[F_VALUES] = "values", [F_VALUE] = "value", [F_PERCENT] = "percent",
	[F_DELAY_MS] = "delay_ms", [F_EXCEPTION_CODE] = "code", [F_MODE] = "mode", [F_NAME] = "name",
	[F_UNIT] = "unit", [F_SPACE] = "space", [F_TYPE] = "type", [F_ADDRESS] = "address", [F_MIN] = "min", [F_MAX] = "max", [F_CASES] = "cases",
	[F_LINK] = "link", [F_FRAMING] = "framing", [F_PORT] = "port",
};

static inline const char*
skip_ws(const char* p)
{
	while (*p == ' ' ||
	       *p == '\t' ||
	       *p == '\r' ||
	       *p == '\n')
		p++;
	return p;
}

/* Reads a JSON number (no hex, inf or nan). Returns the end, or NULL. */
static const char*
read_number(const char* p, f64* out)
{
	char		buf[40];
	char*		end;
	u32		len = (u32)strspn(p, "0123456789+-.eE");

	if (len == 0 || len >= sizeof(buf))
		return NULL;
	memcpy(buf, p, len);
	buf[len] = '\0';
	*out = strtod(buf, &end);
	if (end != buf + len || !isfinite(*out))
		return NULL;
	return p + len;
}

/* Reads a string without escapes into `out` (truncating is an error). Returns the end, or NULL. */
static const char*
read_string(const char* p, char* out, u32 size)
{
	u32 n = 0;

	if (*p != '"')
		return NULL;
	for (p++; *p != '"'; p++)
	{
		if (*p == '\0' ||
		    *p == '\\' ||
		    (u8)*p < 0x20 ||
		    n + 1 >= size)
			return NULL;
		out[n++] = *p;
	}
	out[n] = '\0';
	return p + 1;
}

/* Reads a string with the JSON escapes \" \\ \/ \n \t \r into `out`. Returns the end, or NULL. */
static const char*
read_text(const char* p, char* out, u32 size)
{
	u32 n = 0;

	if (*p != '"')
		return NULL;
	for (p++; *p != '"'; p++)
	{
		char c = *p;

		if (c == '\\')
		{
			p++;
			switch (*p)
			{
			case '"': { c = '"'; } break;
			case '\\': { c = '\\'; } break;
			case '/': { c = '/'; } break;
			case 'n': { c = '\n'; } break;
			case 't': { c = '\t'; } break;
			case 'r': { c = '\r'; } break;
			default: { return NULL; } break;
			}
		}
		else if ((u8)c < 0x20)
			return NULL;
		if (c == '\0' ||
		    n + 1 >= size)
			return NULL;
		out[n++] = c;
	}
	out[n] = '\0';
	return p + 1;
}

/* Parses a flat JSON object into `b`. Returns NULL, or a static error message. */
static const char*
parse_body(const char* p, body_t* b, u32 allowed)
{
	bool first = true;

	memset(b, 0, sizeof(*b));
	p = skip_ws(p);
	if (*p != '{')
		return "body must be a JSON object";
	p = skip_ws(p + 1);
	while (*p != '}')
	{
		char	key[24];
		u32	f;

		if (!first)
		{
			if (*p != ',')
				return "malformed JSON object";
			p = skip_ws(p + 1);
		}
		first = false;
		p = read_string(p, key, sizeof(key));
		if (!p)
			return "malformed JSON key";
		for (f = 0; f < F_COUNT && strcmp(key, BODY_KEYS[f]) != 0; f++)
			;
		if (f == F_COUNT ||
		    (allowed & FIELD(f)) == 0)
			return "unknown field";
		if (b->has[f])
			return "duplicate field";
		p = skip_ws(p);
		if (*p != ':')
			return "malformed JSON object";
		p = skip_ws(p + 1);
		switch (f)
		{
		case F_MODE:
		{
			p = read_string(p, b->mode, sizeof(b->mode));
			if (!p)
				return "mode must be a string";
		} break;
		case F_NAME:
		{
			p = read_string(p, b->name, sizeof(b->name));
			if (!p)
				return "name must be a string";
		} break;
		case F_LINK:
		{
			p = read_string(p, b->link, sizeof(b->link));
			if (!p)
				return "link must be a string";
		} break;
		case F_FRAMING:
		{
			p = read_string(p, b->framing, sizeof(b->framing));
			if (!p)
				return "framing must be a string";
		} break;
		case F_ADDRESS:
		{
			if (*p == '"')
			{
				p = read_string(p, b->host, sizeof(b->host));
				if (!p)
					return "address must be a number or an IP address";
				b->num[F_ADDRESS] = -1;
				break;
			}
			p = read_number(p, &b->num[f]);
			if (!p)
				return "field must be a number";
		} break;
		case F_CASES:
		{
			p = read_text(p, b->cases, sizeof(b->cases));
			if (!p)
				return "cases must be a string of at most 799 bytes";
		} break;
		case F_SPACE:
		{
			p = read_string(p, b->space, sizeof(b->space));
			if (!p)
				return "space must be a string";
		} break;
		case F_TYPE:
		{
			p = read_string(p, b->type, sizeof(b->type));
			if (!p)
				return "type must be a string";
		} break;
		case F_UNIT:
		{
			if (*p == '"')
			{
				p = read_string(p, b->unit_text, sizeof(b->unit_text));
				if (!p)
					return "unit must be a number or a short string";
				b->num[F_UNIT] = -1;
				break;
			}
			p = read_number(p, &b->num[f]);
			if (!p)
				return "field must be a number";
		} break;
		case F_VALUES:
		{
			if (*p != '[')
				return "values must be an array";
			p = skip_ws(p + 1);
			while (*p != ']')
			{
				if (b->value_count > 0)
				{
					if (*p != ',')
						return "malformed values array";
					p = skip_ws(p + 1);
				}
				if (b->value_count >= MAX_VALUES)
					return "too many values";
				p = read_number(p, &b->values[b->value_count++]);
				if (!p)
					return "values must be numbers";
				p = skip_ws(p);
			}
			p++;
		} break;
		default:
		{
			p = read_number(p, &b->num[f]);
			if (!p)
				return "field must be a number";
		} break;
		}
		b->has[f] = true;
		p = skip_ws(p);
	}
	if (*skip_ws(p + 1) != '\0')
		return "trailing data after the JSON object";
	return NULL;
}

/* Parses a whole non-negative decimal integer segment. */
static bool
parse_uint(const char* s, u32 len, u32 max, u32* out)
{
	u64 v = 0;

	if (len == 0 || len > 10)
		return false;
	for (u32 i = 0; i < len; i++)
	{
		if (s[i] < '0' || s[i] > '9')
			return false;
		v = v * 10 + (u64)(s[i] - '0');
	}
	if (v > max)
		return false;
	*out = (u32)v;
	return true;
}

static inline bool
whole(f64 v, f64 max)
{
	return v >= 0 && v <= max && v == floor(v);
}

/* Bounded printf into the response: `*used` past `cap` marks an overflow. */
static void __attribute__((format(printf, 4, 5)))
put(char* out, u32 cap, u32* used, const char* fmt, ...)
{
	va_list	ap;
	int	n;

	if (*used >= cap)
		return;
	va_start(ap, fmt);
	n = vsnprintf(out + *used, cap - *used, fmt, ap);
	va_end(ap);
	*used = n < 0 ? cap : *used + (u32)n;
}

/* Why a decoded value read or write was refused: string points have no numeric value. */
static inline const char*
value_refusal(const device_t* dev, space_kind_t space, u32 address)
{
	u32 idx = device_find_point(dev, space, address);

	if (idx < dev->point_count &&
	    dev->points[idx].type == VT_STRING)
		return "string points have no numeric value; read or write their registers";
	return "no point starts at this address";
}

static inline u32
fail(char* out, u32 cap, int* status, int code, const char* message)
{
	*status = code;
	return (u32)snprintf(out, cap, "{\"error\":\"%s\"}", message);
}

static inline u32
done(char* out, u32 cap, int* status)
{
	*status = 200;
	return (u32)snprintf(out, cap, "{\"ok\":true}");
}

/* The `ok` answer of a change that made something. */
static inline u32
created(char* out, u32 cap, int* status)
{
	*status = 201;
	return (u32)snprintf(out, cap, "{\"ok\":true}");
}

/* Why the context refused a change: 422 with its message (escaped for JSON). */
static u32
refused(const proto_control_ops_t* ops, char* out, u32 cap, int* status)
{
	char	text[256];
	char	escaped[6 * sizeof(text)];

	snprintf(text, sizeof(text), "%s", ops->error(ops->user));
	log_json_escape(escaped, sizeof(escaped), text);
	*status = 422;
	return (u32)snprintf(out, cap, "{\"error\":\"%s\"}", escaped);
}

static u32
list_devices(const proto_control_t* ctl, char* out, u32 cap)
{
	u32 used = 0;

	put(out, cap, &used, "[");
	for (u32 i = 0; i < ctl->modbus->device_count; i++)
	{
		const device_t*	dev = ctl->modbus->devices[i];
		u32		points[SPACE_COUNT] = { 0 };
		char		name[2 * DEVICE_NAME_MAX + 2];

		for (u32 p = 0; p < dev->point_count; p++)
		{
			if (dev->points[p].space != SPACE_NONE)
				points[dev->points[p].space]++;
		}
		log_json_escape(name, sizeof(name), dev->name);
		put(out, cap, &used, "%s{\"unit\":%u,\"name\":\"%s\",\"points\":{", i ? "," : "",
		    dev->unit_id, name);
		for (u32 s = 0; s < SPACE_COUNT; s++)
			put(out, cap, &used, "%s\"%s\":%u", s ? "," : "", space_name((space_kind_t)s), points[s]);
		put(out, cap, &used, "}}");
	}
	put(out, cap, &used, "]");
	return used;
}

static u32
list_remotes(const net_obs_t* obs, char* out, u32 cap)
{
	net_remote_stat_t	stats[NET_OBS_REMOTES_MAX];
	u32			n = obs->wait_hook.remotes ?
				    obs->wait_hook.remotes(obs->wait_hook.hub, stats, NET_OBS_REMOTES_MAX,
							   os_now_ms()) : 0;
	u32			used = 0;

	put(out, cap, &used, "[");
	for (u32 i = 0; i < n; i++)
	{
		char error[2 * sizeof(stats[0].error) + 2];

		log_json_escape(error, sizeof(error), stats[i].error);
		put(out, cap, &used, "%s{\"name\":\"%s\",\"state\":\"%s\",\"ok\":%s,\"age_ms\":", i ? "," : "",
		    stats[i].name, stats[i].state, stats[i].ok ? "true" : "false");
		if (stats[i].replied)
			put(out, cap, &used, "%llu", (unsigned long long)stats[i].age_ms);
		else
			put(out, cap, &used, "null");
		put(out, cap, &used, ",\"sent\":%llu,\"ok_replies\":%llu,\"failed\":%llu,\"dropped\":%llu,"
				     "\"queued\":%u,\"last_error\":\"%s\"}",
		    (unsigned long long)stats[i].sent, (unsigned long long)stats[i].answered,
		    (unsigned long long)stats[i].failed, (unsigned long long)stats[i].dropped,
		    stats[i].queued, error);
	}
	put(out, cap, &used, "]");
	return used;
}

static u32
list_endpoints(const net_obs_t* obs, char* out, u32 cap)
{
	net_endpoint_stat_t	stats[NET_OBS_ENDPOINTS_MAX];
	u32			n = obs->wait_hook.endpoints ?
				    obs->wait_hook.endpoints(obs->wait_hook.host, stats, NET_OBS_ENDPOINTS_MAX,
							     os_now_ms()) : 0;
	u32			used = 0;

	put(out, cap, &used, "[");
	for (u32 i = 0; i < n; i++)
	{
		char name[2 * sizeof(stats[0].name) + 2];
		char detail[2 * sizeof(stats[0].detail) + 2];

		log_json_escape(name, sizeof(name), stats[i].name);
		log_json_escape(detail, sizeof(detail), stats[i].detail);
		put(out, cap, &used, "%s{\"name\":\"%s\",\"state\":\"%s\",\"since_ms\":%llu,\"changes\":%llu,"
				     "\"detail\":\"%s\"}", i ? "," : "", name, stats[i].state,
		    (unsigned long long)stats[i].since_ms, (unsigned long long)stats[i].changes, detail);
	}
	put(out, cap, &used, "]");
	return used;
}

/* Value of the query parameter `name` (a decimal number); `*out` keeps its default when absent. */
static bool
query_uint(const char* query, const char* name, u32 max, u32* out)
{
	u32 n = (u32)strlen(name);

	for (const char* q = query; *q;)
	{
		u32 len = (u32)strcspn(q, "&");

		if (len > n &&
		    memcmp(q, name, n) == 0 &&
		    q[n] == '=')
			return parse_uint(q + n + 1, len - n - 1, max, out);
		q += len + (q[len] == '&');
	}
	return true;
}

/*
 * One page of the points of a space, in address order. The response buffer holds a page of
 * POINTS_MAX_LIMIT entries; `next` is the first address of the following page (null at the end),
 * so a client that follows it never misses a point.
 */
static u32
list_points(const device_t* dev, space_kind_t space, u32 from, u32 limit, char* out, u32 cap,
	    int* status)
{
	static const char* const KINDS[] = {
		[POINT_STATIC] = "static", [POINT_RAMP] = "ramp", [POINT_MODEL] = "model",
		[POINT_MACHINE] = "machine", [POINT_CLOCK] = "clock",
	};
	const space_t*	sp = &dev->spaces[space];
	u32		used = 0;
	u32		n = 0;
	u32		next = ADDRESS_SPACE_SIZE;
	char		note[6 * DEVICE_NOTE_MAX];
	char		name[6 * DEVICE_POINT_NAME_MAX];
	char		unit[6 * DEVICE_UNIT_MAX];
	char		range[80];

	put(out, cap, &used, "{\"points\":[");
	for (u32 a = from; a < ADDRESS_SPACE_SIZE; a++)
	{
		const point_t* pt;

		if (sp->owner[a] == 0 ||
		    (u32)sp->owner[a] > dev->point_count)
			continue;
		pt = &dev->points[sp->owner[a] - 1];
		if (pt->space != space ||
		    pt->address != a)
			continue;
		/* An entry is at most ~160 bytes plus a note of 127 bytes escaped to 6 each (~760); stop early
		 * rather than overflow, `next` continues the listing. */
		if (n == limit ||
		    (used + POINT_ENTRY_MAX + 16 > cap))
		{
			next = a;
			break;
		}
		note[0] = '\0';
		if (pt->note)
			log_json_escape(note, sizeof(note), pt->note);
		range[0] = '\0';
		if (pt->has_range)
			snprintf(range, sizeof(range), ",\"min\":%.17g,\"max\":%.17g", pt->range_min, pt->range_max);
		unit[0] = '\0';
		if (pt->unit)
			log_json_escape(unit, sizeof(unit), pt->unit);
		name[0] = '\0';
		if (pt->name)
			log_json_escape(name, sizeof(name), pt->name);
		put(out, cap, &used,
		    "%s{\"address\":%u,\"name\":\"%s\",\"registers\":%u,\"type\":\"%s\","
		    "\"kind\":\"%s\",\"pinned\":%s,\"access\":\"%s\","
		    "\"word_order\":\"%s\",\"byte_order\":\"%s\"%s%s%s%s%s%s%s}",
		    n ? "," : "", a, name, point_width(pt), VALUE_TYPE_NAMES[pt->type],
		    KINDS[pt->kind], pt->pinned ? "true" : "false",
		    POINT_ACCESS_NAMES[point_access(pt)],
		    WORD_ORDER_NAMES[pt->order], BYTE_ORDER_NAMES[pt->byte_order],
		    range,
		    pt->unit ? ",\"unit\":\"" : "", unit,
		    pt->unit ? "\"" : "",
		    pt->note ? ",\"note\":\"" : "", note, pt->note ? "\"" : "");
		n++;
	}
	if (next < ADDRESS_SPACE_SIZE)
		put(out, cap, &used, "],\"next\":%u}", next);
	else
		put(out, cap, &used, "],\"next\":null}");
	return used < cap ? used : fail(out, cap, status, 500, "response too large");
}

/*
 * One page of the point actions, in the device's action order (space, address, read before
 * write). `from` is an index; a page ends at `limit` entries or when the buffer could not hold
 * another worst-case entry, and `next` is the index to continue from (null at the end).
 */
static u32
list_actions(const device_t* dev, u32 from, u32 limit, char* out, u32 cap, int* status)
{
	u32	used = 0;
	u32	n = 0;
	u32	i = from;

	put(out, cap, &used, "{\"actions\":[");
	for (const action_instance_t* a = device_action_at(dev, i); a; a = device_action_at(dev, ++i))
	{
		char name[2 * MACHINE_NAME_MAX + 2];

		if (n == limit ||
		    used + ACTION_ENTRY_MAX > cap)
			break;
		log_json_escape(name, sizeof(name), a->name);
		put(out, cap, &used,
		    "%s{\"space\":\"%s\",\"address\":%u,\"event\":\"%s\",\"name\":\"%s\",\"params\":[",
		    n ? "," : "", space_name(a->space), a->address,
		    EVENT_NAMES[a->event], name);
		for (u32 p = 0; p < a->param_count; p++)
		{
			const val_t* v = &a->vars[p];

			log_json_escape(name, sizeof(name), a->defs[p].name);
			put(out, cap, &used, "%s{\"name\":\"%s\",\"type\":\"%s\",\"value\":", p ? "," : "",
			    name, VAL_TYPE_NAMES[v->type]);
			if (v->type == VAL_BOOL)
				put(out, cap, &used, "%d}", v->b ? 1 : 0);
			else
				put(out, cap, &used, "%.15g}", v->n);
		}
		put(out, cap, &used, "]}");
		n++;
	}
	if (device_action_at(dev, i))
		put(out, cap, &used, "],\"next\":%u}", i);
	else
		put(out, cap, &used, "],\"next\":null}");
	return used < cap ? used : fail(out, cap, status, 500, "response too large");
}

static u32
list_functions(const device_t* dev, char* out, u32 cap)
{
	u32	used = 0;

	put(out, cap, &used, "{\"functions\":[");
	for (u32 i = 0; i < dev->function_count; i++)
	{
		char name[2 * DEVICE_NAME_MAX + 2];
		char topic[2 * DEVICE_MQTT_TOPIC_MAX + 2];

		log_json_escape(name, sizeof(name), dev->functions[i].name);
		log_json_escape(topic, sizeof(topic), dev->functions[i].mqtt_topic);
		put(out, cap, &used, "%s{\"name\":\"%s\",\"code\":%u,\"cases\":%u,\"callback\":%s", i ? "," : "", name,
		    dev->functions[i].modbus_code, dev->functions[i].case_count, dev->functions[i].fn ? "true" : "false");
		if (topic[0])
			put(out, cap, &used, ",\"topic\":\"%s\"", topic);
		put(out, cap, &used, "}");
	}
	put(out, cap, &used, "]}");
	return used;
}

static u32
list_faults(const device_t* dev, char* out, u32 cap)
{
	u32	used = 0;
	bool	first = true;

	put(out, cap, &used, "{\"faults\":[");
	for (u32 k = 0; k < FAULT_KIND_COUNT; k++)
	{
		const fault_t* f = &dev->faults.by_kind[k];

		if ((dev->faults.present & FAULT_BIT(k)) == 0)
			continue;
		put(out, cap, &used, "%s{\"kind\":\"%s\",\"percent\":%u,\"scheduled\":%s", first ? "" : ",",
		    fault_kind_name((fault_kind_t)k), f->percent, f->schedule_id ? "true" : "false");
		switch (k)
		{
		case FAULT_DELAY: { put(out, cap, &used, ",\"delay_ms\":%u", f->delay_ms); } break;
		case FAULT_ERROR: { put(out, cap, &used, ",\"code\":%u", f->error_code); } break;
		case FAULT_CORRUPT:
		{
			put(out, cap, &used, ",\"mode\":\"%s\"", fault_corrupt_mode_name(f->corrupt_mode));
		} break;
		default: { } break;
		}
		put(out, cap, &used, "}");
		first = false;
	}
	put(out, cap, &used, "],\"custom\":[");
	for (u32 i = 0; i < dev->custom_faults.count; i++)
	{
		const fault_custom_t* c = &dev->custom_faults.faults[i];

		/* Names only hold [A-Za-z0-9_-]: no JSON escaping needed. */
		put(out, cap, &used, "%s{\"name\":\"%s\",\"target\":{\"kind\":\"%s\"", i ? "," : "", c->name,
		    fault_target_kind_name(c->target.kind));
		if (c->target.kind == FAULT_TARGET_POINT)
			put(out, cap, &used, ",\"space\":\"%s\",\"address\":%u",
			    space_name((space_kind_t)c->target.space), c->target.address);
		if (c->every != 0)
			put(out, cap, &used, "},\"trigger\":\"every\",\"every\":%u,\"fire\":%u", c->every, c->fire);
		else if (c->schedule_count != 0)
		{
			put(out, cap, &used, "},\"trigger\":\"schedule\",\"schedule\":[");
			for (u32 st = 0; st < c->schedule_count; st++)
				put(out, cap, &used, "%s{\"after_ms\":%u,\"count\":%u}", st ? "," : "",
				    c->schedule[st].after_ms, c->schedule[st].count);
			put(out, cap, &used, "]");
		}
		else
			put(out, cap, &used, "},\"trigger\":\"percent\",\"percent\":%u", c->percent);
		put(out, cap, &used, ",\"function_codes\":[");
		for (u32 f = 0; f < c->fc_count; f++)
			put(out, cap, &used, "%s%u", f ? "," : "", c->fcs[f]);
		put(out, cap, &used, "]");
		if (c->address_filter)
			put(out, cap, &used, ",\"address_first\":%u,\"address_last\":%u", c->address_first,
			    c->address_last);
		put(out, cap, &used, "}");
	}
	put(out, cap, &used, "]}");
	return used;
}

/* Fault kind named by a path segment; FAULT_KIND_COUNT when none. */
static fault_kind_t
fault_kind_of(const char* name, u32 len)
{
	for (u32 k = 0; k < FAULT_KIND_COUNT; k++)
	{
		if (strlen(fault_kind_name((fault_kind_t)k)) == len &&
		    memcmp(fault_kind_name((fault_kind_t)k), name, len) == 0)
			return (fault_kind_t)k;
	}
	return FAULT_KIND_COUNT;
}

/* Link kind of a fault kind; false for kinds a server cannot have. */
static bool
link_kind(fault_kind_t kind, net_link_kind_t* out)
{
	switch (kind)
	{
	case FAULT_DELAY: { *out = NET_LINK_DELAY; } break;
	case FAULT_DROP: { *out = NET_LINK_DROP; } break;
	case FAULT_DISCONNECT: { *out = NET_LINK_DISCONNECT; } break;
	case FAULT_CORRUPT: { *out = NET_LINK_CORRUPT; } break;
	case FAULT_RESTART: { *out = NET_LINK_RESTART; } break;
	case FAULT_ERROR:
	case FAULT_SENSOR_DISCONNECT:
	case FAULT_KIND_COUNT: { return false; } break;
	default: { return false; } break;
	}
	return true;
}

const char*
proto_control_check_endpoint_fault(fault_kind_t kind, const fault_t* fault, bool tcp_like)
{
	net_link_kind_t	id;

	if (!link_kind(kind, &id))
		return "an endpoint fault is one of delay, drop, disconnect, corrupt or restart";
	if (kind == FAULT_CORRUPT &&
	    fault->corrupt_mode != FAULT_CORRUPT_PDU &&
	    fault->corrupt_mode != FAULT_CORRUPT_NONE)
		return "an endpoint fault corrupts bytes: only corrupt mode pdu applies";
	return fault_check(kind, fault, tcp_like, false, true);
}

const char*
proto_control_set_endpoint_fault(net_link_t* link, fault_kind_t kind, const fault_t* fault, bool tcp_like)
{
	net_link_fault_t lf = { 0 };
	net_link_kind_t	 id = NET_LINK_DELAY;
	const char*	 error = proto_control_check_endpoint_fault(kind, fault, tcp_like);

	if (error)
		return error;
	link_kind(kind, &id);
	lf.percent        = fault->percent;
	lf.delay_ms       = fault->delay_ms;
	lf.schedule_count = fault->schedule_count;
	lf.schedule_id    = fault->schedule_id;
	memcpy(lf.schedule, fault->schedule, sizeof(lf.schedule));
	net_link_set(link, id, &lf, os_now_ms());
	return NULL;
}

bool
proto_control_clear_endpoint_fault(net_link_t* link, fault_kind_t kind)
{
	net_link_kind_t id;

	return link_kind(kind, &id) && net_link_clear(link, id);
}

bool
proto_control_endpoint_fault(const net_link_t* link, fault_kind_t kind, fault_t* out)
{
	net_link_kind_t		id;
	const net_link_fault_t*	f;

	if (!link ||
	    !out ||
	    !link_kind(kind, &id) ||
	    (link->present & (1u << id)) == 0)
		return false;
	f = &link->by_kind[id];
	*out = (fault_t){
		.percent        = f->percent,
		.delay_ms       = f->delay_ms,
		.corrupt_mode   = FAULT_CORRUPT_PDU,
		.schedule_count = f->schedule_count,
		.schedule_id    = f->schedule_id,
	};
	memcpy(out->schedule, f->schedule, sizeof(out->schedule));
	return true;
}

static u32
list_endpoint_faults(const net_link_t* link, char* out, u32 cap)
{
	u32	used = 0;
	bool	first = true;

	put(out, cap, &used, "{\"faults\":[");
	for (u32 k = 0; k < NET_LINK_KINDS; k++)
	{
		const net_link_fault_t* f = &link->by_kind[k];

		if ((link->present & (1u << k)) == 0)
			continue;
		put(out, cap, &used, "%s{\"kind\":\"%s\",\"percent\":%u,\"scheduled\":%s", first ? "" : ",",
		    net_link_kind_name((net_link_kind_t)k), f->percent, f->schedule_id ? "true" : "false");
		if (k == NET_LINK_DELAY ||
		    k == NET_LINK_RESTART)
			put(out, cap, &used, ",\"delay_ms\":%u", f->delay_ms);
		if (k == NET_LINK_CORRUPT)
			put(out, cap, &used, ",\"mode\":\"%s\"", fault_corrupt_mode_name(FAULT_CORRUPT_PDU));
		if (k == NET_LINK_RESTART)
			put(out, cap, &used, ",\"down\":%s,\"reopen_failures\":%llu",
			    link->restart.down ? "true" : "false", (unsigned long long)link->restart.failures);
		put(out, cap, &used, ",\"fired\":%llu}", (unsigned long long)link->fired[k]);
		first = false;
	}
	put(out, cap, &used, "]}");
	return used;
}

/* Sets a fault of @p kind on @p dev, or on the server (@p link) when @p dev is NULL. */
static u32
put_fault(const proto_control_t* ctl, device_t* dev, net_link_t* link, fault_kind_t kind, const body_t* b,
	  char* out, u32 cap, int* status)
{
	fault_t		fault = { .percent = 100 };
	const char*	error;

	if ((b->has[F_VALUES] || b->has[F_VALUE] || b->has[F_NAME]) ||
	    (b->has[F_DELAY_MS] && kind != FAULT_DELAY && kind != FAULT_RESTART) ||
	    (b->has[F_EXCEPTION_CODE] && kind != FAULT_ERROR) ||
	    (b->has[F_MODE] && kind != FAULT_CORRUPT))
		return fail(out, cap, status, 400, "field does not apply to this fault kind");
	if (kind == FAULT_DELAY && !b->has[F_DELAY_MS])
		return fail(out, cap, status, 400, "required field is missing");
	if ((b->has[F_PERCENT] && !whole(b->num[F_PERCENT], 100)) ||
	    (b->has[F_DELAY_MS] && !whole(b->num[F_DELAY_MS], 1e9)) ||
	    (b->has[F_EXCEPTION_CODE] && !whole(b->num[F_EXCEPTION_CODE], 255)))
		return fail(out, cap, status, 422, "field out of range");
	if (b->has[F_PERCENT])
		fault.percent = (u32)b->num[F_PERCENT];
	if (b->has[F_DELAY_MS])
		fault.delay_ms = (u32)b->num[F_DELAY_MS];
	if (b->has[F_EXCEPTION_CODE])
		fault.error_code = (u8)b->num[F_EXCEPTION_CODE];
	if (kind == FAULT_CORRUPT)
	{
		fault.corrupt_mode = b->has[F_MODE] ? FAULT_CORRUPT_NONE : FAULT_CORRUPT_PDU;
		for (fault_corrupt_mode_t m = FAULT_CORRUPT_PDU; b->has[F_MODE] && m < FAULT_CORRUPT_MODE_COUNT; m++)
		{
			if (strcmp(b->mode, fault_corrupt_mode_name(m)) == 0)
				fault.corrupt_mode = m;
		}
		if (fault.corrupt_mode == FAULT_CORRUPT_NONE)
			return fail(out, cap, status, 400, "mode must be pdu, register or checksum");
	}
	if (link)
		error = proto_control_set_endpoint_fault(link, kind, &fault, ctl->tcp_like);
	else
		error = fault_check(kind, &fault, ctl->tcp_like, ctl->mbap, false);
	if (error)
		return fail(out, cap, status, 422, error);
	if (link)
	{
		LOG_INFO("control: endpoint fault %s set", fault_kind_name(kind));
		return done(out, cap, status);
	}
	fault_set_install(&dev->faults, &dev->fault_runtime, kind, &fault);
	LOG_INFO("control: device %u fault %s set", dev->unit_id, fault_kind_name(kind));
	return done(out, cap, status);
}

/* The link of an endpoint or a remote from a parsed body; returns an error text or NULL. */
static const char*
link_from_body(const body_t* b, bool remote, proto_control_link_t* out)
{
	static const char* const FRAMINGS[] = { "mbap", "rtu", "ascii", "mqtt" };
	const u32		framing_count = remote ? 3 : (u32)ARRAY_COUNT(FRAMINGS);	/* a remote is a Modbus client */

	*out = (proto_control_link_t){ .name = b->name };
	if (!b->has[F_NAME])
		return "name is required";
	if (b->has[F_LINK] &&
	    strcmp(b->link, "tcp") != 0 &&
	    strcmp(b->link, "udp") != 0)
		return "link must be tcp or udp";
	out->udp = strcmp(b->link, "udp") == 0;
	if (b->has[F_FRAMING])
	{
		while (out->framing < framing_count &&
		       strcmp(FRAMINGS[out->framing], b->framing) != 0)
			out->framing++;
		if (out->framing == framing_count)
			return remote ? "framing must be mbap, rtu or ascii" : "framing must be mbap, rtu, ascii or mqtt";
	}
	if (b->has[F_ADDRESS])
	{
		if (!b->host[0])
			return "address must be an IP address string";
		out->host = b->host;
	}
	if (b->has[F_PORT])
	{
		if (!whole(b->num[F_PORT], 65535))
			return "port must be a number from 0 to 65535";
		out->port = (u32)b->num[F_PORT];
	}
	if (remote)
	{
		if (!b->has[F_UNIT] ||
		    !whole(b->num[F_UNIT], 255))
			return "unit must be a number from 0 to 255";
		out->unit = (u32)b->num[F_UNIT];
	}
	return NULL;
}

u32
proto_control_handle(void* user, const char* method, const char* path, const char* query,
		     const char* body, char* out, u32 cap, int* status)
{
	const proto_control_t*	ctl = user;
	net_obs_t*		obs = ctl->obs;
	static body_t	parsed;		/* ~4 KB: kept off the stack; the server is single-threaded */
	const char*	seg[8];
	u32		seg_len[8];
	u32		nseg = 0;
	bool		get = strcmp(method, "GET") == 0;
	bool		put_m = strcmp(method, "PUT") == 0;
	bool		post  = strcmp(method, "POST") == 0;
	bool		del = strcmp(method, "DELETE") == 0;
	const char*	error;
	device_t*	dev;
	u32		unit;
	u32		address;
	u32		space = SPACE_COUNT;
	u32		used = 0;
	u64		now_ms = os_now_ms();

	/* Split "/api/a/b/c" into segments; more than 7 after "api" is simply unknown. */
	for (const char* p = path + strlen("/api/"); *p && nseg < 8;)
	{
		u32 len = (u32)strcspn(p, "/");

		seg[nseg]     = p;
		seg_len[nseg] = len;
		nseg++;
		p += len;
		if (*p == '/')
			p++;
	}
	if (ctl->ops &&
	    nseg >= 1 &&
	    nseg <= 2 &&
	    ((seg_len[0] == 7 && memcmp(seg[0], "remotes", 7) == 0) ||
	     (seg_len[0] == 9 && memcmp(seg[0], "endpoints", 9) == 0)) &&
	    ((nseg == 1 && post) || (nseg == 2 && del)))
	{
		const proto_control_ops_t*	ops = ctl->ops;
		bool				remote = seg_len[0] == 7;
		proto_control_link_t		link;
		char				name[DEVICE_ENDPOINT_NAME_MAX];

		if (nseg == 1)
		{
			error = parse_body(body, &parsed, FIELD(F_NAME) | FIELD(F_LINK) | FIELD(F_FRAMING) |
					   FIELD(F_ADDRESS) | FIELD(F_PORT) | (remote ? FIELD(F_UNIT) : 0));
			if (!error)
				error = link_from_body(&parsed, remote, &link);
			if (error)
				return fail(out, cap, status, 400, error);
			if (remote ? ops->has_remote(ops->user, link.name) :
				     ops->endpoint_state(ops->user, obs, link.name) != PROTO_ENDPOINT_NONE)
				return fail(out, cap, status, 409, remote ? "a remote has that name" : "an endpoint has that name");
			if (!(remote ? ops->add_remote(ops->user, &link) : ops->add_endpoint(ops->user, &link)))
				return refused(ops, out, cap, status);
			LOG_INFO("control: %s %s added", remote ? "remote" : "endpoint", link.name);
			return created(out, cap, status);
		}
		if (seg_len[1] == 0 ||
		    seg_len[1] >= sizeof(name))
			return fail(out, cap, status, 400, "name must be 1 to 31 characters");
		memcpy(name, seg[1], seg_len[1]);
		name[seg_len[1]] = '\0';
		if (remote)
		{
			if (!ops->has_remote(ops->user, name))
				return fail(out, cap, status, 404, "unknown remote");
			if (!ops->remove_remote(ops->user, name))
				return refused(ops, out, cap, status);
		}
		else
		{
			proto_control_endpoint_t state = ops->endpoint_state(ops->user, obs, name);

			if (state == PROTO_ENDPOINT_NONE)
				return fail(out, cap, status, 404, "unknown endpoint");
			if (state == PROTO_ENDPOINT_SELF)
				return fail(out, cap, status, 409, "this request is served by that endpoint; remove it from another one");
			if (!ops->remove_endpoint(ops->user, name))
				return refused(ops, out, cap, status);
		}
		LOG_INFO("control: %s %s removed", remote ? "remote" : "endpoint", name);
		return done(out, cap, status);
	}
	if (nseg == 1 &&
	    seg_len[0] == 7 &&
	    memcmp(seg[0], "remotes", 7) == 0)
	{
		if (!get)
			return fail(out, cap, status, 405, "method not allowed");
		used = list_remotes(obs, out, cap);
		*status = 200;
		return used < cap ? used : fail(out, cap, status, 500, "response too large");
	}
	if (nseg == 1 &&
	    seg_len[0] == 9 &&
	    memcmp(seg[0], "endpoints", 9) == 0)
	{
		if (!get)
			return fail(out, cap, status, 405, "method not allowed");
		used = list_endpoints(obs, out, cap);
		*status = 200;
		return used < cap ? used : fail(out, cap, status, 500, "response too large");
	}
	if (nseg >= 2 &&
	    seg_len[0] == 8 &&
	    memcmp(seg[0], "endpoint", 8) == 0 &&
	    seg_len[1] == 6 &&
	    memcmp(seg[1], "faults", 6) == 0)
	{
		fault_kind_t kind;

		if (nseg == 2)
		{
			if (!get)
				return fail(out, cap, status, 405, "method not allowed");
			used = list_endpoint_faults(&obs->link, out, cap);
			*status = 200;
			return used < cap ? used : fail(out, cap, status, 500, "response too large");
		}
		if (nseg != 3)
			return fail(out, cap, status, 404, "unknown path");
		kind = fault_kind_of(seg[2], seg_len[2]);
		if (kind == FAULT_KIND_COUNT)
			return fail(out, cap, status, 404, "unknown fault kind");
		if (del)
		{
			if (!proto_control_clear_endpoint_fault(&obs->link, kind))
				return fail(out, cap, status, 404, "fault is not set");
			LOG_INFO("control: endpoint fault %s cleared", fault_kind_name(kind));
			return done(out, cap, status);
		}
		if (!put_m)
			return fail(out, cap, status, 405, "method not allowed");
		error = parse_body(body, &parsed, FIELDS_VALUES);
		if (error)
			return fail(out, cap, status, 400, error);
		return put_fault(ctl, NULL, &obs->link, kind, &parsed, out, cap, status);
	}
	if (nseg < 1 ||
	    seg_len[0] != 7 ||
	    memcmp(seg[0], "devices", 7) != 0 ||
	    nseg > 7)
		return fail(out, cap, status, 404, "unknown path");

	*status = 200;
	if (nseg == 1)
	{
		const proto_control_ops_t* ops = ctl->ops;

		if (get)
		{
			used = list_devices(ctl, out, cap);
			return used < cap ? used : fail(out, cap, status, 500, "response too large");
		}
		if (!ops ||
		    !post)
			return fail(out, cap, status, 405, "method not allowed");
		error = parse_body(body, &parsed, FIELD(F_UNIT) | FIELD(F_NAME));
		if (error)
			return fail(out, cap, status, 400, error);
		if (!parsed.has[F_UNIT] ||
		    !whole(parsed.num[F_UNIT], 255))
			return fail(out, cap, status, 400, "body must be {\"unit\": 0-255, \"name\": STRING (optional)}");
		unit = (u32)parsed.num[F_UNIT];
		if (ops->has_unit(ops->user, unit))
			return fail(out, cap, status, 409, "a device already has that unit id");
		if (!ops->add_device(ops->user, unit, parsed.has[F_NAME] ? parsed.name : NULL))
			return refused(ops, out, cap, status);
		LOG_INFO("control: device %u added", unit);
		return created(out, cap, status);
	}
	if (!parse_uint(seg[1], seg_len[1], 255, &unit))
		return fail(out, cap, status, 400, "unit must be a number from 0 to 255");
	if (ctl->ops &&
	    ((nseg == 2 && del) ||
	     (nseg == 4 && seg_len[2] == 9 && memcmp(seg[2], "endpoints", 9) == 0) ||
	     (nseg >= 5 && seg_len[2] == 6 && memcmp(seg[2], "modbus", 6) == 0 && (put_m || del)) ||
	     (nseg == 3 && seg_len[2] == 9 && memcmp(seg[2], "functions", 9) == 0 && !get) ||
	     (nseg == 4 && seg_len[2] == 9 && memcmp(seg[2], "functions", 9) == 0 && del) ||
	     (nseg == 3 && seg_len[2] == 6 && memcmp(seg[2], "points", 6) == 0 && !get) ||
	     (nseg == 4 && seg_len[2] == 6 && memcmp(seg[2], "points", 6) == 0 && del)))
	{
		const proto_control_ops_t* ops = ctl->ops;
		char endpoint[DEVICE_ENDPOINT_NAME_MAX];

		/* The device may not be served by the endpoint that got the request, so these use the context's own list. */
		if (!ops->has_unit(ops->user, unit))
			return fail(out, cap, status, 404, "unknown unit");
		if (nseg == 2)
		{
			if (!ops->remove_device(ops->user, unit))
				return refused(ops, out, cap, status);
			LOG_INFO("control: device %u removed", unit);
			return done(out, cap, status);
		}
		if (seg_len[2] == 6 &&
		    memcmp(seg[2], "modbus", 6) == 0)
		{
			static const struct
			{
				const char*		name;
				proto_control_object_t	kind;
				u32			segments;	/**< the path length */
				u32			max_values;
				u32			max_value;
			} OBJECTS[] = {
				{ "fifo",    PROTO_OBJECT_FIFO,    5, 31,  65535 },
				{ "files",   PROTO_OBJECT_FILE,    6, 126, 65535 },
				{ "canopen", PROTO_OBJECT_CANOPEN, 7, 238, 255 },
			};
			static const u32	LIMITS[3][3] = { { 65535 }, { 65535, 9999 }, { 127, 65535, 255 } };
			static u16		values[MAX_VALUES];
			u32			k = 0;
			u32			ids[3] = { 0 };
			u32			count = 0;

			while (k < ARRAY_COUNT(OBJECTS) &&
			       (strlen(OBJECTS[k].name) != seg_len[3] ||
				memcmp(OBJECTS[k].name, seg[3], seg_len[3]) != 0))
				k++;
			if (k == ARRAY_COUNT(OBJECTS) ||
			    nseg != OBJECTS[k].segments)
				return fail(out, cap, status, 404, "unknown path");
			for (u32 i = 0; i < nseg - 4; i++)
			{
				if (!parse_uint(seg[4 + i], seg_len[4 + i], LIMITS[k][i], &ids[i]))
					return fail(out, cap, status, 400, "address, file, record, node, index and subindex must be numbers in range");
			}
			if (put_m)
			{
				error = parse_body(body, &parsed, FIELD(F_VALUES));
				if (error)
					return fail(out, cap, status, 400, error);
				count = parsed.value_count;
				if (count > OBJECTS[k].max_values)
					return fail(out, cap, status, 400, "too many values");
				for (u32 i = 0; i < count; i++)
				{
					if (!whole(parsed.values[i], OBJECTS[k].max_value))
						return fail(out, cap, status, 400, "values must be whole numbers in range (bytes for a CANopen object)");
					values[i] = (u16)parsed.values[i];
				}
			}
			if (!ops->modbus_object(ops->user, unit, OBJECTS[k].kind, ids[0], ids[1], ids[2], values, count, put_m))
				return refused(ops, out, cap, status);
			LOG_INFO("control: device %u %s %s", unit, OBJECTS[k].name, put_m ? "added" : "removed");
			return put_m ? created(out, cap, status) : done(out, cap, status);
		}
		if (seg_len[2] == 9 &&
		    memcmp(seg[2], "functions", 9) == 0)
		{
			char name[DEVICE_NAME_MAX];

			if (nseg == 4)
			{
				if (seg_len[3] == 0 ||
				    seg_len[3] >= sizeof(name))
					return fail(out, cap, status, 400, "function name must be 1 to 63 characters");
				memcpy(name, seg[3], seg_len[3]);
				name[seg_len[3]] = '\0';
				if (!ops->remove_function(ops->user, unit, name))
					return refused(ops, out, cap, status);
				LOG_INFO("control: device %u function %s removed", unit, name);
				return done(out, cap, status);
			}
			if (!post)
				return fail(out, cap, status, 405, "method not allowed");
			error = parse_body(body, &parsed, FIELD(F_NAME) | FIELD(F_EXCEPTION_CODE) | FIELD(F_CASES));
			if (error)
				return fail(out, cap, status, 400, error);
			if (!parsed.has[F_NAME] ||
			    !parsed.has[F_EXCEPTION_CODE] ||
			    !parsed.has[F_CASES] ||
			    !whole(parsed.num[F_EXCEPTION_CODE], 127))
				return fail(out, cap, status, 400,
					    "body must be {\"name\": STRING, \"code\": 1-127, \"cases\": STRING}");
			if (!ops->add_function(ops->user, unit, parsed.name, (u32)parsed.num[F_EXCEPTION_CODE], parsed.cases))
				return refused(ops, out, cap, status);
			LOG_INFO("control: device %u function %s added", unit, parsed.name);
			return created(out, cap, status);
		}
		if (seg_len[2] == 6)
		{
			proto_control_point_t	point = { 0 };
			char			name[DEVICE_POINT_NAME_MAX];
			u32			t = 0;

			if (nseg == 4)
			{
				if (seg_len[3] == 0 ||
				    seg_len[3] >= sizeof(name))
					return fail(out, cap, status, 400, "point name must be 1 to 63 characters");
				memcpy(name, seg[3], seg_len[3]);
				name[seg_len[3]] = '\0';
				if (!ops->remove_point(ops->user, unit, name))
					return refused(ops, out, cap, status);
				LOG_INFO("control: device %u point %s removed", unit, name);
				return done(out, cap, status);
			}
			if (!post)
				return fail(out, cap, status, 405, "method not allowed");
			error = parse_body(body, &parsed, FIELD(F_NAME) | FIELD(F_SPACE) | FIELD(F_ADDRESS) | FIELD(F_TYPE) |
					   FIELD(F_VALUE) | FIELD(F_UNIT) | FIELD(F_MIN) | FIELD(F_MAX));
			if (error)
				return fail(out, cap, status, 400, error);
			if (!parsed.has[F_NAME] ||
			    !parsed.has[F_TYPE] ||
			    (parsed.has[F_SPACE] != parsed.has[F_ADDRESS]) ||
			    parsed.has[F_MIN] != parsed.has[F_MAX] ||
			    (parsed.has[F_UNIT] && !parsed.unit_text[0]))
				return fail(out, cap, status, 400,
					    "body must be {\"name\": STRING, \"type\": STRING, \"space\": STRING, \"address\": NUMBER, "
					    "\"value\": NUMBER, \"unit\": STRING, \"min\": NUMBER, \"max\": NUMBER}; space and address go together, so do min and max");
			while (t < VT_COUNT &&
			       (t == VT_STRING ||
				strcmp(VALUE_TYPE_NAMES[t], parsed.type) != 0))
				t++;
			if (t == VT_COUNT)
				return fail(out, cap, status, 400, "type must be u16, s16, u32, s32, float32, u64, s64, float64 or bit");
			point.space = SPACE_NONE;
			if (parsed.has[F_SPACE])
			{
				point.space = SPACE_COUNT;
				for (u32 k = 0; k < SPACE_COUNT; k++)
				{
					if (strcmp(space_name((space_kind_t)k), parsed.space) == 0)
						point.space = (space_kind_t)k;
				}
				if (point.space == SPACE_COUNT)
					return fail(out, cap, status, 400, "space must be coil, discrete, input or holding");
				if (!whole(parsed.num[F_ADDRESS], 65535))
					return fail(out, cap, status, 400, "address must be a number from 0 to 65535");
				point.address = (u32)parsed.num[F_ADDRESS];
			}
			point.name   = parsed.name;
			point.type   = (value_type_t)t;
			point.value  = parsed.has[F_VALUE] ? parsed.num[F_VALUE] : 0;
			point.ranged = parsed.has[F_MIN];
			point.min    = parsed.num[F_MIN];
			point.max    = parsed.num[F_MAX];
			point.unit   = parsed.has[F_UNIT] ? parsed.unit_text : NULL;
			if (!ops->add_point(ops->user, unit, &point))
				return refused(ops, out, cap, status);
			LOG_INFO("control: device %u point %s added", unit, parsed.name);
			return created(out, cap, status);
		}
		if (!put_m &&
		    !del)
			return fail(out, cap, status, 405, "method not allowed");
		if (seg_len[3] == 0 ||
		    seg_len[3] >= sizeof(endpoint))
			return fail(out, cap, status, 400, "endpoint name must be 1 to 31 characters");
		memcpy(endpoint, seg[3], seg_len[3]);
		endpoint[seg_len[3]] = '\0';
		if (!ops->serve_by(ops->user, unit, endpoint, put_m))
			return refused(ops, out, cap, status);
		LOG_INFO("control: device %u %s endpoint %s", unit, put_m ? "assigned to" : "taken off", endpoint);
		return put_m ? created(out, cap, status) : done(out, cap, status);
	}
	dev = net_find_device(ctl->modbus->devices, ctl->modbus->device_count, (u8)unit, false);
	if (!dev || dev->unit_id != unit)
		dev = ctl->ops ? ctl->ops->find_device(ctl->ops->user, unit) : NULL;	/* a device no endpoint serves */
	if (!dev || dev->unit_id != unit)
		return fail(out, cap, status, 404, "unknown unit");
	if (nseg == 2)
		return fail(out, cap, status, 404, "unknown path");

	if (seg_len[2] == 6 && memcmp(seg[2], "points", 6) == 0)
	{
		u32		from = 0;
		u32		limit = POINTS_DEFAULT_LIMIT;
		const char*	sp = strstr(query, "space=");
		u32		sp_len = sp ? (u32)strcspn(sp + 6, "&") : 0;

		if (nseg != 3)
			return fail(out, cap, status, 404, "unknown path");
		if (!get)
			return fail(out, cap, status, 405, "method not allowed");
		for (u32 s = 0; sp && (sp == query || sp[-1] == '&') && s < SPACE_COUNT; s++)
		{
			if (strlen(space_name((space_kind_t)s)) == sp_len &&
			    memcmp(space_name((space_kind_t)s), sp + 6, sp_len) == 0)
				space = s;
		}
		if (space == SPACE_COUNT)
			return fail(out, cap, status, 400, "space must be coil, discrete, input or holding");
		if (!query_uint(query, "from", 65535, &from) ||
		    !query_uint(query, "limit", POINTS_MAX_LIMIT, &limit) ||
		    limit == 0)
			return fail(out, cap, status, 400, "from must be 0-65535 and limit 1-200");
		return list_points(dev, (space_kind_t)space, from, limit, out, cap, status);
	}

	if (seg_len[2] == 9 && memcmp(seg[2], "functions", 9) == 0)
	{
		if (nseg != 3)
			return fail(out, cap, status, 404, "unknown path");
		if (!get)
			return fail(out, cap, status, 405, "method not allowed");
		used = list_functions(dev, out, cap);
		return used < cap ? used : fail(out, cap, status, 500, "response too large");
	}

	if (seg_len[2] == 7 && memcmp(seg[2], "actions", 7) == 0)
	{
		u32		from = 0;
		u32		limit = ACTIONS_DEFAULT_LIMIT;
		u32		event = 0;
		val_t		current = { 0 };
		val_t		next = { 0 };

		if (nseg == 3)
		{
			if (!get)
				return fail(out, cap, status, 405, "method not allowed");
			if (!query_uint(query, "from", 65535, &from) ||
			    !query_uint(query, "limit", ACTIONS_MAX_LIMIT, &limit) ||
			    limit == 0)
				return fail(out, cap, status, 400, "from must be 0-65535 and limit 1-256");
			return list_actions(dev, from, limit, out, cap, status);
		}
		if (nseg != 6)
			return fail(out, cap, status, 404, "unknown path");
		if (!put_m)
			return fail(out, cap, status, 405, "method not allowed");
		for (u32 s = 0; s < SPACE_COUNT; s++)
		{
			if (strlen(space_name((space_kind_t)s)) == seg_len[3] &&
			    memcmp(space_name((space_kind_t)s), seg[3], seg_len[3]) == 0)
				space = s;
		}
		if (space == SPACE_COUNT)
			return fail(out, cap, status, 404, "unknown space");
		if (!parse_uint(seg[4], seg_len[4], 65535, &address))
			return fail(out, cap, status, 400, "address must be a number from 0 to 65535");
		while (event < ARRAY_COUNT(EVENT_NAMES) &&
		       (strlen(EVENT_NAMES[event]) != seg_len[5] ||
			memcmp(EVENT_NAMES[event], seg[5], seg_len[5]) != 0))
			event++;
		if (event == ARRAY_COUNT(EVENT_NAMES))
			return fail(out, cap, status, 404, "event must be read or write");
		error = parse_body(body, &parsed, FIELDS_VALUES);
		if (error)
			return fail(out, cap, status, 400, error);
		if (!parsed.has[F_NAME] ||
		    !parsed.has[F_VALUE] ||
		    parsed.has[F_VALUES] ||
		    parsed.has[F_PERCENT] ||
		    parsed.has[F_DELAY_MS] ||
		    parsed.has[F_EXCEPTION_CODE] ||
		    parsed.has[F_MODE])
			return fail(out, cap, status, 400, "body must be {\"name\": STRING, \"value\": NUMBER}");
		if (!device_action_param_get(dev, (space_kind_t)space, address, (action_event_t)event, parsed.name, &current))
			return fail(out, cap, status, 404, "no such action parameter");
		next.type = current.type;
		if (current.type == VAL_BOOL)
		{
			if (parsed.num[F_VALUE] != 0 &&
			    parsed.num[F_VALUE] != 1)
				return fail(out, cap, status, 422, "a boolean parameter takes 0 or 1");
			next.b = parsed.num[F_VALUE] != 0;
		}
		else
			next.n = parsed.num[F_VALUE];
		device_action_param_set(dev, (space_kind_t)space, address, (action_event_t)event, parsed.name, &next);
		LOG_INFO("control: device %u action %s %u %s param set", dev->unit_id,
			 space_name((space_kind_t)space), address, EVENT_NAMES[event]);
		return done(out, cap, status);
	}

	if (seg_len[2] == 6 && memcmp(seg[2], "faults", 6) == 0)
	{
		fault_kind_t kind;

		if (nseg == 3)
		{
			if (!get)
				return fail(out, cap, status, 405, "method not allowed");
			used = list_faults(dev, out, cap);
			return used < cap ? used : fail(out, cap, status, 500, "response too large");
		}
		if (nseg >= 4 &&
		    seg_len[3] == 6 &&
		    memcmp(seg[3], "custom", 6) == 0)
		{
			char name[FAULT_CUSTOM_NAME_MAX];

			/* A handler cannot be sent over HTTP: custom faults come from the config or the library. */
			if (!del ||
			    nseg != 5)
				return fail(out, cap, status, 405,
					    "custom faults can only be listed and cleared over HTTP; set them in the config or the library");
			if (seg_len[4] >= sizeof(name))
				return fail(out, cap, status, 404, "fault is not set");
			memcpy(name, seg[4], seg_len[4]);
			name[seg_len[4]] = '\0';
			if (!device_remove_custom_fault(dev, name))
				return fail(out, cap, status, 404, "fault is not set");
			LOG_INFO("control: device %u custom fault %s cleared", dev->unit_id, name);
			return done(out, cap, status);
		}
		if (nseg != 4)
			return fail(out, cap, status, 404, "unknown path");
		kind = fault_kind_of(seg[3], seg_len[3]);
		if (kind == FAULT_KIND_COUNT)
			return fail(out, cap, status, 404, "unknown fault kind");
		if (del)
		{
			if (!fault_set_remove(&dev->faults, &dev->fault_runtime, kind))
				return fail(out, cap, status, 404, "fault is not set");
			LOG_INFO("control: device %u fault %s cleared", dev->unit_id, fault_kind_name(kind));
			return done(out, cap, status);
		}
		if (!put_m)
			return fail(out, cap, status, 405, "method not allowed");
		error = parse_body(body, &parsed, FIELDS_VALUES);
		if (error)
			return fail(out, cap, status, 400, error);
		return put_fault(ctl, dev, NULL, kind, &parsed, out, cap, status);
	}

	for (u32 s = 0; s < SPACE_COUNT; s++)
	{
		if (strlen(space_name((space_kind_t)s)) == seg_len[2] &&
		    memcmp(space_name((space_kind_t)s), seg[2], seg_len[2]) == 0)
			space = s;
	}
	if (space == SPACE_COUNT)
		return fail(out, cap, status, 404, "unknown space");
	if (nseg < 4 ||
	    nseg > 5 ||
	    (nseg == 5 && (seg_len[4] != 5 || memcmp(seg[4], "value", 5) != 0)))
		return fail(out, cap, status, 404, "unknown path");
	if (!parse_uint(seg[3], seg_len[3], 65535, &address))
		return fail(out, cap, status, 400, "address must be a number from 0 to 65535");
	if (!get &&
	    !put_m &&
	    !(del && nseg == 5))
		return fail(out, cap, status, 405, "method not allowed");

	device_tick(dev, now_ms);
	if (nseg == 5)
	{
		val_t val = { 0 };
		u32 index = device_find_point(dev, (space_kind_t)space, address);

		if (del)
		{
			if (index == DEVICE_MAX_POINTS)
				return fail(out, cap, status, 404, "no point starts at that address");
			if (!device_release_point_at(dev, index, now_ms))
				return fail(out, cap, status, 422, "the point is not pinned by a value write");
			LOG_INFO("control: device %u point %s %u released", dev->unit_id, space_name((space_kind_t)space), address);
			return done(out, cap, status);
		}

		if (get)
		{
			if (!device_get_point(dev, (space_kind_t)space, address, &val))
				return fail(out, cap, status, 422, value_refusal(dev, (space_kind_t)space, address));
			if (val.type != VAL_BOOL && !isfinite(val.n))
				return (u32)snprintf(out, cap, "{\"value\":null}");
			if (val.type == VAL_BOOL)
				return (u32)snprintf(out, cap, "{\"value\":%d}", val.b ? 1 : 0);
			return (u32)snprintf(out, cap, "{\"value\":%.15g}", val.n);
		}
		error = parse_body(body, &parsed, FIELDS_VALUES);
		if (error)
			return fail(out, cap, status, 400, error);
		if (!parsed.has[F_VALUE] ||
		    parsed.has[F_VALUES] ||
		    parsed.has[F_PERCENT] ||
		    parsed.has[F_DELAY_MS] ||
		    parsed.has[F_EXCEPTION_CODE] ||
		    parsed.has[F_MODE] ||
		    parsed.has[F_NAME])
			return fail(out, cap, status, 400, "body must be {\"value\": NUMBER}");
		if (space_is_bit((space_kind_t)space))
		{
			val.type = VAL_BOOL;
			val.b    = parsed.num[F_VALUE] != 0;
		}
		else
		{
			val.type = VAL_NUM;
			val.n    = parsed.num[F_VALUE];
		}
		if (val.type == VAL_NUM &&
		    !device_value_in_limits(dev, index, val.n))
			return fail(out, cap, status, 422, "value is outside the range of the point");
		if (!device_set_point_at(dev, index, &val))
			return fail(out, cap, status, 422, value_refusal(dev, (space_kind_t)space, address));
		return done(out, cap, status);
	}

	if (get)
	{
		u16	regs[MAX_BITS];
		u32	count = 1;
		bool	bits = space_is_bit((space_kind_t)space);
		u32	limit = bits ? MAX_BITS : MAX_REGISTERS;
		const char* c = strstr(query, "count=");

		if (c && (c == query || c[-1] == '&'))
		{
			u32 len = (u32)strcspn(c + 6, "&");

			if (!parse_uint(c + 6, len, limit, &count) || count == 0)
				return fail(out, cap, status, 400, bits ? "count must be 1-2000" : "count must be 1-125");
		}
		if (!device_read(dev, (space_kind_t)space, address, count, regs))
			return fail(out, cap, status, 422, "address range is not defined");
		put(out, cap, &used, "{\"values\":[");
		for (u32 i = 0; i < count; i++)
			put(out, cap, &used, "%s%u", i ? "," : "", regs[i]);
		put(out, cap, &used, "]}");
		return used < cap ? used : fail(out, cap, status, 500, "response too large");
	}

	{
		u16	regs[MAX_VALUES];
		bool	bits = space_is_bit((space_kind_t)space);

		error = parse_body(body, &parsed, FIELDS_VALUES);
		if (error)
			return fail(out, cap, status, 400, error);
		if (!parsed.has[F_VALUES] ||
		    parsed.value_count == 0 ||
		    parsed.has[F_VALUE] ||
		    parsed.has[F_PERCENT] ||
		    parsed.has[F_DELAY_MS] ||
		    parsed.has[F_EXCEPTION_CODE] ||
		    parsed.has[F_MODE] ||
		    parsed.has[F_NAME])
			return fail(out, cap, status, 400, "body must be {\"values\": [NUMBER, ...]}");
		if (parsed.value_count > (bits ? MAX_BITS : MAX_REGISTERS))
			return fail(out, cap, status, 400, "too many values");
		for (u32 i = 0; i < parsed.value_count; i++)
		{
			if (!whole(parsed.values[i], bits ? 1 : 65535))
				return fail(out, cap, status, 400,
					    bits ? "values must be 0 or 1" : "values must be integers from 0 to 65535");
			regs[i] = (u16)parsed.values[i];
		}
		if (!device_write_in_limits(dev, (space_kind_t)space, address, parsed.value_count, regs))
			return fail(out, cap, status, 422, "write refused: a point would leave its range");
		if (!device_write(dev, (space_kind_t)space, address, parsed.value_count, regs))
			return fail(out, cap, status, 422,
				    "write refused: undefined address or a point driven by a machine or the host");
		return done(out, cap, status);
	}
}

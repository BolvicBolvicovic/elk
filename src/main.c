/**
 * @file
 * @brief elk: an industrial device simulator and test toolkit configured with a Scheme file.
 *
 * A pure client of the public library API (elk.h); nothing here touches an internal module.
 */
#include "elk.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FRAME_ARGS	256

typedef enum check_t check_t;
typedef struct cli_t cli_t;

/** @brief The context SIGINT/SIGTERM stop (see elk_stop_on_signals()). */
static elk_t* volatile	g_ctx;

/** @brief What --check does. */
enum check_t
{
	CHECK_OFF,
	CHECK_QUIET,	/**< validate, print only the error */
	CHECK_VERBOSE,	/**< also print the summary and "config OK" */
};

/** @brief Parsed command line. */
struct cli_t
{
	const char*	config_path;
	const char*	endpoint_id;	/* --endpoint: the endpoint --health probes and --web applies to */
	check_t		check;
	bool		health;
	uint32_t	timeout_ms;
	bool		verbose;
	bool		show_help;
	bool		show_version;
	bool		log_json;
	bool		web;
	uint32_t	tui_ms;		/* --tui interval, 0 = off */
	bool		decode;		/* --decode: the positional arguments are frames */
	bool		mqtt;		/* --framing mqtt */
	bool		framing_set;
	bool		direction_set;
	elk_modbus_framing_t	framing;
	elk_modbus_direction_t	direction;
	size_t		frame_count;
	const char*	frames[MAX_FRAME_ARGS];
};

static inline void
print_usage(void)
{
	puts("elk - industrial device simulator and test toolkit (Modbus, MQTT)\n"
	     "\n"
	     "Usage: elk [options] CONFIG.scm\n"
	     "       elk --decode [--framing F] [--direction D] [HEX...]\n"
	     "\n"
	     "Options:\n"
	     "  -c, --check[=verbose]\n"
	     "                       check the config and exit: prints nothing when it is valid,\n"
	     "                       the error when not; =verbose prints the summary and config OK\n"
	     "      --health         probe an endpoint of the config (FC 08 echo to its first device;\n"
	     "                       an MQTT endpoint: connect, subscribe and ping as a client)\n"
	     "                       and exit 0 if it answers, 1 if not; the first endpoint unless\n"
	     "                       --endpoint is given\n"
	     "      --endpoint ID    the endpoint --health probes and --web applies to (default: the\n"
	     "                       first one); every endpoint of the config is always started\n"
	     "      --timeout-ms N   --health reply timeout (default 2000)\n"
	     "  -w, --web            serve the web UI (and the control API it uses) on the HTTP endpoint;\n"
	     "                       without (endpoint (http ...)) in the config: 127.0.0.1 port 9102\n"
	     "  -t, --tui[=MS]     show the point values every MS ms (10-60000, default 1000): the\n"
	     "                       terminal UI, counterpart of --web; one table redrawn in place\n"
	     "                       on a terminal (logs go below it), else all points as text\n"
	     "                       lines, then only the changes; JSON lines with --log-format json\n"
	     "      --decode         decode captured frames (hex, or ASCII text starting with ':')\n"
	     "                       given as arguments or, with none, one per line on stdin; prints\n"
	     "                       the ADU and PDU fields (--log-format json: one object per frame);\n"
	     "                       exit 1 if a frame is malformed. No config is read\n"
	     "      --framing F      --decode framing: auto (default), mbap, rtu, ascii or mqtt\n"
	     "      --direction D    --decode direction: auto (default), request or response\n"
	     "  -v, --verbose        log every request\n"
	     "      --log-format F   log lines as text (default) or json\n"
	     "  -V, --version        print the version and exit\n"
	     "  -h, --help           show this help\n"
	     "\n"
	     "Transport/endpoint settings (transport, path, port, address, serial options) are\n"
	     "defined in (endpoint ...) in the config file; there are no endpoint CLI options.\n"
	     "A file with several (endpoint (id \"NAME\") ...) runs them all together; each\n"
	     "device lists its endpoints with (endpoints \"NAME\" ...).\n"
	     "\n"
	     "Exit status: 0 success, 1 config/serial/runtime error, 2 invalid CLI arguments\n"
	     "or listener/TLS start-up failure.\n"
	     "\n"
	     "RTU byte streams use a PTY or an existing serial-like device selected by\n"
	     "(endpoint (link pty|serial) (modbus rtu) ...). ASCII uses a byte stream (PTY or\n"
	     "device) selected by (link pty|serial) (modbus ascii), or a TCP listen socket\n"
	     "selected by (modbus ascii); both carry the same raw ASCII frames.\n"
	     "ASCII serial ttys default to 8N1; (data-bits 7) (parity even) (stop-bits 1) selects 7E1.\n"
	     "ASCII frames are ':' + hex + LRC + CRLF, delimited by CRLF, not by timing.\n"
	     "RTU-over-TCP serves Modbus RTU frames on a TCP listen socket (separate transport).\n"
	     "Frame boundaries use Modbus t3.5 when baud is known, or frame-gap-ms/default.\n"
	     "t1.5 discard and unit-0 broadcast execution are opt-in via (endpoint ...).\n"
	     "(link udp) serves Modbus UDP: one MBAP ADU per datagram on a UDP socket.\n"
	     "(link udp) (modbus ascii) carries one ASCII frame (:...CR LF) per UDP datagram.\n"
	     "(link udp) (modbus rtu) carries one RTU frame per UDP datagram (no frame-gap timing).\n"
	     "Modbus TCP may be TLS-wrapped with (endpoint (tls ...)); it then\n"
	     "defaults to port 802 unless (port N) is given, and requires OpenSSL at build time.\n"
	     "\n"
	     "Try:  elk profiles/minimal.scm\n"
	     "Docs: README.md and docs/user/");
}

/** @brief Parses a decimal number in [min, max]; false for anything else. */
static inline bool
parse_number(const char* text, long min, long max, uint32_t* out)
{
	char*	end   = "";
	long	value;

	if (!text ||
	    !*text)
		return false;
	value = strtol(text, &end, 10);
	if (value < min ||
	    value > max ||
	    *end != '\0')
		return false;
	*out = (uint32_t)value;
	return true;
}

/** @brief Returns false and prints a message when the arguments make no sense. */
static bool
parse_args(int argc, char** argv, cli_t* cli)
{
	static const struct flag_t
	{
		const char*	short_name;
		const char*	name;
		size_t		offset;
	} flags[] = {
		{ "-h", "--help",    offsetof(cli_t, show_help)    },
		{ "-V", "--version", offsetof(cli_t, show_version) },
		{ "-w", "--web",     offsetof(cli_t, web)          },
		{ "-v", "--verbose", offsetof(cli_t, verbose)      },
		{ NULL, "--health",  offsetof(cli_t, health)       },
	};

	for (int i = 1; i < argc; i++)
	{
		const char*	arg   = argv[i];
		const char*	value = i + 1 < argc ? argv[i + 1] : NULL;
		bool		known = false;

		for (size_t f = 0; f < sizeof(flags) / sizeof(flags[0]); f++)
		{
			if (strcmp(arg, flags[f].name) == 0 ||
			    (flags[f].short_name && strcmp(arg, flags[f].short_name) == 0))
			{
				*(bool*)((char*)cli + flags[f].offset) = true;
				known = true;
			}
		}
		if (known)
			continue;

		if (strcmp(arg, "-c") == 0 ||
		    strcmp(arg, "--check") == 0)
			cli->check = CHECK_QUIET;
		else if (strcmp(arg, "--check=verbose") == 0)
			cli->check = CHECK_VERBOSE;
		else if (strncmp(arg, "--check=", 8) == 0)
		{
			fprintf(stderr, "--check takes no value or =verbose\n");
			return false;
		}
		else if (strcmp(arg, "-t") == 0 ||
			 strcmp(arg, "--tui") == 0)
			cli->tui_ms = 1000;
		else if (strncmp(arg, "--tui=", 6) == 0)
		{
			if (!parse_number(arg + 6, 10, 60000, &cli->tui_ms))
			{
				fprintf(stderr, "--tui needs a number of milliseconds (10-60000)\n");
				return false;
			}
		}
		else if (strcmp(arg, "--endpoint") == 0)
		{
			if (!value)
			{
				fprintf(stderr, "--endpoint needs an endpoint name\n");
				return false;
			}
			cli->endpoint_id = argv[++i];
		}
		else if (strcmp(arg, "--timeout-ms") == 0)
		{
			if (!parse_number(value, 1, 600000, &cli->timeout_ms))
			{
				fprintf(stderr, "--timeout-ms needs a number of milliseconds (1-600000)\n");
				return false;
			}
			i++;
		}
		else if (strcmp(arg, "--log-format") == 0)
		{
			if (!value ||
			    (strcmp(value, "json") != 0 && strcmp(value, "text") != 0))
			{
				fprintf(stderr, "--log-format needs text or json\n");
				return false;
			}
			cli->log_json = strcmp(value, "json") == 0;
			i++;
		}
		else if (strcmp(arg, "--decode") == 0)
			cli->decode = true;
		else if (strcmp(arg, "--framing") == 0)
		{
			if (!value ||
			    !(strcmp(value, "auto") == 0 || strcmp(value, "mbap") == 0 ||
			      strcmp(value, "rtu") == 0 || strcmp(value, "ascii") == 0 || strcmp(value, "mqtt") == 0))
			{
				fprintf(stderr, "--framing needs auto, mbap, rtu, ascii or mqtt\n");
				return false;
			}
			cli->framing     = strcmp(value, "mbap") == 0 ? ELK_MODBUS_FRAMING_MBAP :
					   strcmp(value, "rtu") == 0 ? ELK_MODBUS_FRAMING_RTU :
					   strcmp(value, "ascii") == 0 ? ELK_MODBUS_FRAMING_ASCII : ELK_MODBUS_FRAMING_AUTO;
			cli->mqtt        = strcmp(value, "mqtt") == 0;	/* not auto-detected */
			cli->framing_set = true;
			i++;
		}
		else if (strcmp(arg, "--direction") == 0)
		{
			if (!value ||
			    !(strcmp(value, "auto") == 0 || strcmp(value, "request") == 0 ||
			      strcmp(value, "response") == 0))
			{
				fprintf(stderr, "--direction needs auto, request or response\n");
				return false;
			}
			cli->direction     = strcmp(value, "request") == 0 ? ELK_MODBUS_DIRECTION_REQUEST :
					     strcmp(value, "response") == 0 ? ELK_MODBUS_DIRECTION_RESPONSE :
					     ELK_MODBUS_DIRECTION_AUTO;
			cli->direction_set = true;
			i++;
		}
		else if (arg[0] == '-')
		{
			fprintf(stderr, "unknown option '%s' (try --help)\n", arg);
			return false;
		}
		else if (cli->frame_count < MAX_FRAME_ARGS)
			cli->frames[cli->frame_count++] = arg;	/* the config, or the frames with --decode */
		else
		{
			fprintf(stderr, "too many arguments (try --help)\n");
			return false;
		}
	}
	if (cli->mqtt &&
	    cli->direction_set)
	{
		fprintf(stderr, "--direction does not apply to --framing mqtt\n");
		return false;
	}
	if (!cli->decode &&
	    (cli->framing_set || cli->direction_set))
	{
		fprintf(stderr, "--framing and --direction need --decode\n");
		return false;
	}
	if (!cli->decode &&
	    cli->frame_count > 0)
	{
		cli->config_path = cli->frames[0];
		if (cli->frame_count > 1)
		{
			fprintf(stderr, "unexpected argument '%s' (try --help)\n", cli->frames[1]);
			return false;
		}
	}
	return true;
}

static const char* const FAULT_NAMES[ELK_FAULT_KIND_COUNT] = {
	[ELK_FAULT_DELAY]             = "delay",
	[ELK_FAULT_DROP]              = "drop",
	[ELK_FAULT_ERROR]             = "error",
	[ELK_FAULT_CORRUPT_PDU]       = "corrupt-pdu",
	[ELK_FAULT_CORRUPT_REGISTER]  = "corrupt-register",
	[ELK_FAULT_CORRUPT_CHECKSUM]  = "corrupt-checksum",
	[ELK_FAULT_DISCONNECT]        = "disconnect",
	[ELK_FAULT_RESTART]           = "restart",
	[ELK_FAULT_SENSOR_DISCONNECT] = "sensor-disconnect",
};

static const char*
fault_text(elk_t* ctx, const char* device, char* buf, size_t size)
{
	size_t used = 0;

	buf[0] = '\0';
	for (elk_fault_kind_t kind = 0; kind < ELK_FAULT_KIND_COUNT; kind++)
	{
		const elk_fault_owner_t	owner = { ELK_OBJECT_DEVICE, device };
		elk_fault_t		fault;
		const char*		trigger = "by schedule";
		char			percent[40];
		char			part[80];
		size_t			written;

		if (elk_get_fault(ctx, &owner, kind, &fault) != ELK_OK)
			continue;
		if (fault.schedule_count == 0)
		{
			snprintf(percent, sizeof(percent), "%u%% of responses", fault.percent);
			trigger = percent;
		}
		switch (kind)
		{
		case ELK_FAULT_DELAY:
		{
			snprintf(part, sizeof(part), "delay %s by %u ms", trigger, fault.delay_ms);
		} break;
		case ELK_FAULT_ERROR:
		{
			if (fault.modbus_exception != 0)
				snprintf(part, sizeof(part), "error %u on %s", fault.modbus_exception, trigger);
			else
				snprintf(part, sizeof(part), "error on %s", trigger);
		} break;
		default: { snprintf(part, sizeof(part), "%s %s", FAULT_NAMES[kind], trigger); } break;
		}
		written = (size_t)snprintf(buf + used, size - used, "%s%s",
					   used ? "; " : "", part);
		if (written >= size - used)
			break;
		used += written;
	}
	return used == 0 ? "none" : buf;
}

/** @brief Lists the endpoint faults of @p options ("none" is not printed: the caller checks). */
static const char*
endpoint_fault_text(const elk_endpoint_t* options, char* buf, size_t size)
{
	size_t used = 0;

	buf[0] = '\0';
	for (uint32_t i = 0; i < options->fault_count; i++)
	{
		const elk_fault_t*	fault = &options->faults[i];
		elk_fault_kind_t	kind  = fault->kind;
		char		trigger[40] = "by schedule";
		char		part[96];
		size_t		written;

		if (fault->schedule_count == 0)
			snprintf(trigger, sizeof(trigger), "%u%% of replies", fault->percent);
		if (kind == ELK_FAULT_DELAY)
			snprintf(part, sizeof(part), "delay %s by %u ms", trigger, fault->delay_ms);
		else
			snprintf(part, sizeof(part), "%s %s", FAULT_NAMES[kind], trigger);
		written = (size_t)snprintf(buf + used, size - used, "%s%s", used ? "; " : "", part);
		if (written >= size - used)
			break;
		used += written;
	}
	return buf;
}

/** @brief The line speed RTU timing is derived from: the Modbus one, else the serial line's. */
static inline uint32_t
rtu_baud(const elk_endpoint_t* options)
{
	if (options->modbus.baud)
		return options->modbus.baud;
	return options->link.kind == ELK_LINK_SERIAL || options->link.kind == ELK_LINK_PTY ? options->link.serial.baud : 0;
}

/** @brief Address and port of a TCP or UDP link. */
static inline const char*
link_address(const elk_endpoint_t* options)
{
	return options->link.kind == ELK_LINK_UDP ? options->link.udp.address : options->link.tcp.address;
}

static inline uint16_t
link_port(const elk_endpoint_t* options)
{
	return options->link.kind == ELK_LINK_UDP ? options->link.udp.port : options->link.tcp.port;
}

static inline void
print_rtu_timing(const elk_endpoint_t* options)
{
	uint32_t	t35_us;
	uint32_t	gap_ms;
	uint32_t	baud = rtu_baud(options);

	elk_modbus_rtu_timing(baud, 0, &t35_us, &gap_ms);
	if (options->modbus.frame_gap_ms > 0)
		printf(", frame-gap %u ms (override)", options->modbus.frame_gap_ms);
	else if (baud > 0)
		printf(", baud %u, t3.5 %u us (frame-gap %u ms)", baud, t35_us, gap_ms);
	else
		printf(", frame-gap %u ms (default; baud unknown)", gap_ms);
}

/** @brief Prints `prefix` and http://HOST:PORT/ (IPv6 hosts in brackets), no newline. */
static inline void
print_url(const char* prefix, const char* host, uint16_t port)
{
	bool ipv6 = strchr(host, ':') != NULL;

	printf("%shttp://%s%s%s:%u/", prefix, ipv6 ? "[" : "", host, ipv6 ? "]" : "", port);
}

/** @brief True if the endpoint with this id (NULL: an endpoint without id) serves the device. */
static inline bool
serves(elk_t* ctx, const char* device, const char* id)
{
	const char*	ids[ELK_MAX_ENDPOINTS];
	elk_list_t	list = { .names = ids, .capacity = ELK_MAX_ENDPOINTS };

	if (elk_list(ctx, ELK_OBJECT_ENDPOINT, device, &list) != ELK_OK)
		return false;
	if (!id)
		return list.count == 0;
	for (size_t i = 0; i < list.count; i++)
	{
		if (strcmp(ids[i], id) == 0)
			return true;
	}
	return false;
}

/** @brief Fills @p names with the device names of the context and returns how many there are. */
static size_t
device_names(elk_t* ctx, const char* names[ELK_MAX_DEVICES])
{
	elk_list_t	list = { .names = names, .capacity = ELK_MAX_DEVICES };

	if (elk_list(ctx, ELK_OBJECT_DEVICE, NULL, &list) != ELK_OK)
		return 0;
	return list.count;
}

static void
print_summary(elk_t* ctx, const elk_endpoint_t* options)
{
	char		fault[512];
	const char*	serial_path = "pty";
	size_t		count       = 0;
	const char*	names[ELK_MAX_DEVICES];
	size_t		device_count = device_names(ctx, names);

	for (size_t i = 0; i < device_count; i++)
		count += serves(ctx, names[i], options->name);
	if (options->name)
		printf("[%s] ", options->name);

	if (options->link.kind == ELK_LINK_SERIAL)
		serial_path = options->link.serial.path;

	switch (options->link.kind)
	{
	case ELK_LINK_TCP:
	{
		switch (options->framing)
		{
		case ELK_FRAMING_MODBUS_RTU:
		{
			printf("%zu device%s, RTU-over-TCP %s:%u",
			       count, count == 1 ? "" : "s", link_address(options), link_port(options));
			print_rtu_timing(options);
			if (options->modbus.broadcast_execute)
				printf(", broadcast-execute on");
			putchar('\n');
		} break;
		case ELK_FRAMING_MODBUS_ASCII:
		{
			printf("%zu device%s, ASCII-over-TCP %s:%u\n",
			       count, count == 1 ? "" : "s", link_address(options), link_port(options));
		} break;
		default:
		{
			printf("%zu device%s on %s:%u", count, count == 1 ? "" : "s",
			       link_address(options), link_port(options));
			if (options->link.tcp.tls.enabled)
				printf(" (TLS, client certificates %s)",
				       options->link.tcp.tls.optional_client_certificate ? "optional" : "required");
			putchar('\n');
		} break;
		}
	} break;
	case ELK_LINK_UDP:
	{
		switch (options->framing)
		{
		case ELK_FRAMING_MODBUS_ASCII:
		{
			printf("%zu device%s, ASCII-over-UDP %s:%u\n",
			       count, count == 1 ? "" : "s", link_address(options), link_port(options));
		} break;
		case ELK_FRAMING_MODBUS_RTU:
		{
			printf("%zu device%s, RTU-over-UDP %s:%u", count, count == 1 ? "" : "s",
			       link_address(options), link_port(options));
			if (options->modbus.broadcast_execute)
				printf(", broadcast-execute on");
			putchar('\n');
		} break;
		default:
		{
			printf("%zu device%s, UDP %s:%u\n",
			       count, count == 1 ? "" : "s", link_address(options), link_port(options));
		} break;
		}
	} break;
	case ELK_LINK_PTY:
	case ELK_LINK_SERIAL:
	{
		if (options->framing == ELK_FRAMING_MODBUS_ASCII)
			printf("%zu device%s, ASCII %s\n", count, count == 1 ? "" : "s", serial_path);
		else
		{
			printf("%zu device%s, RTU %s", count, count == 1 ? "" : "s", serial_path);
			print_rtu_timing(options);
			if (options->modbus.broadcast_execute)
				printf(", broadcast-execute on");
			putchar('\n');
		}
	} break;
	default: { } break;	/* the fd link is host-only, never loaded from config */
	}

	if (options->http_address)
		printf("  HTTP /healthz, /readyz and /metrics on %s:%u%s\n", options->http_address,
		       options->http_port, options->http_control || options->http_ui ? ", control on" : "");
	if (options->http_address &&
	    options->http_ui)
	{
		const char* host     = options->http_address;
		bool        wildcard = strcmp(host, "0.0.0.0") == 0 ||
				       strcmp(host, "::") == 0;

		print_url("  web UI on ", host, options->http_port);
		if (wildcard)
			print_url(" (reachable at ", host[0] == ':' ? "::1" : "127.0.0.1", options->http_port);
		puts(wildcard ? ")" : "");
	}
	if (endpoint_fault_text(options, fault, sizeof(fault))[0])
		printf("  fault: %s\n", fault);
	for (size_t i = 0; i < device_count; i++)
	{
		elk_device_info_t info;

		if (!serves(ctx, names[i], options->name))
			continue;
		elk_device_info(ctx, names[i], &info);
		printf("  unit %-3u %-32s coils %u, discrete %u, input %u, holding %u, fault: %s%s\n",
		       info.ids[0].address, info.name, info.point_count[ELK_MODBUS_COIL],
		       info.point_count[ELK_MODBUS_DISCRETE], info.point_count[ELK_MODBUS_INPUT],
		       info.point_count[ELK_MODBUS_HOLDING], fault_text(ctx, info.name, fault, sizeof(fault)),
		       info.modbus.any_unit ? ", any unit" : "");
		if (info.modbus.gateway.remote)
		{
			printf("           gateway to remote '%s'", info.modbus.gateway.remote);
			if (info.modbus.gateway.unit)
				printf(" as unit %u", info.modbus.gateway.unit);
			putchar('\n');
		}
		for (uint32_t f = 0; f < info.function_count; f++)
		{
			printf("           function %s (", info.functions[f].name);
			if (info.functions[f].id.modbus)
				printf("function code 0x%02X%s", info.functions[f].id.modbus, info.functions[f].id.mqtt ? ", " : "");
			if (info.functions[f].id.mqtt)
				printf("topic %s", info.functions[f].id.mqtt);
			printf(")\n");
		}
		const char*	fault_names[ELK_MAX_CUSTOM_FAULTS];
		elk_list_t	fault_list = { .names = fault_names, .capacity = ELK_MAX_CUSTOM_FAULTS };

		if (elk_list(ctx, ELK_OBJECT_CUSTOM_FAULT, names[i], &fault_list) != ELK_OK)
			fault_list.count = 0;
		for (size_t cf = 0; cf < fault_list.count; cf++)
		{
			elk_custom_fault_t	cfault;

			if (elk_custom_fault_info(ctx, names[i], fault_names[cf], &cfault) != ELK_OK)
				break;
			printf("           custom fault '%s', target ", cfault.name);
			printf("%s", cfault.point ? cfault.point : "device");
			if (cfault.schedule_count > 0)
				printf(", schedule of %u steps", cfault.schedule_count);
			else if (cfault.every > 0)
				printf(", %u of every %u requests", cfault.fire, cfault.every);
			else
				printf(", %u%% of requests", cfault.percent);
			if (cfault.modbus.fc_count > 0)
			{
				printf(", function codes");
				for (uint32_t c = 0; c < cfault.modbus.fc_count; c++)
					printf(" %u", cfault.modbus.fcs[c]);
			}
			if (cfault.modbus.address_filter)
				printf(", addresses %u-%u", cfault.modbus.address_first, cfault.modbus.address_last);
			putchar('\n');
		}
		const char*	point_names[ELK_MAX_POINTS];
		elk_list_t	point_list = { .names = point_names, .capacity = ELK_MAX_POINTS };

		if (elk_list(ctx, ELK_OBJECT_POINT, names[i], &point_list) != ELK_OK)
			point_list.count = 0;
		for (size_t pt = 0; pt < point_list.count && pt < ELK_MAX_POINTS; pt++)
		{
			elk_point_info_t pinfo;

			if (elk_point_info(ctx, names[i], point_names[pt], &pinfo) != ELK_OK)
				continue;
			for (int t = 0; t < ELK_ACTION_TRIGGER_COUNT; t++)
			{
				const elk_action_info_t* action = &pinfo.actions[t];

				if (!action->present)
					continue;
				printf("           %s %s%s%s", point_names[pt], t == ELK_ACTION_ON_WRITE ? "on-write" : "on-read",
				       action->name[0] ? " " : "", action->name);
				for (uint32_t p = 0; p < action->param_count; p++)
				{
					if (action->params[p].value.type == ELK_TYPE_BOOL)
						printf(" (%s %s)", action->params[p].name,
						       action->params[p].value.value.as_bool ? "#t" : "#f");
					else
						printf(" (%s %g)", action->params[p].name,
						       action->params[p].value.value.as_f64);
				}
				putchar('\n');
			}
		}
	}
}

/** @brief Index of the endpoint --endpoint names (0 without it); false when there is none. */
static bool
select_endpoint(const cli_t* cli, const elk_endpoint_t* options, size_t count, size_t* selected)
{
	*selected = 0;
	if (!cli->endpoint_id)
		return true;
	for (size_t i = 0; i < count; i++)
	{
		if (options[i].name &&
		    strcmp(options[i].name, cli->endpoint_id) == 0)
		{
			*selected = i;
			return true;
		}
	}
	return false;
}

/**
 * @brief --health of an MQTT endpoint: connects as a client with the login of the endpoint and reads a topic
 *        no point has; a broker that answers (a value, or none) is healthy.
 *
 * The probe is a CONNECT, a SUBSCRIBE and a PINGREQ, so a broker that accepts connections but does not
 * serve them is unhealthy, as is one that refuses the login. The server certificate is not checked: the
 * probe talks to the broker of its own config.
 */
static int
run_mqtt_health(const cli_t* cli, const elk_endpoint_t* options)
{
	elk_client_options_t	client_options = { .framing = ELK_FRAMING_MQTT, .link = options->link, .mqtt = options->mqtt };
	elk_target_t		target = { .ids[0] = ELK_MQTT("$SYS/elk/health"), .type = ELK_TYPE_U16 };
	elk_client_t*		client = NULL;
	elk_value_t		value;
	elk_result_t		result;
	const char*		address = options->link.tcp.address;

	client_options.timeout_ms = cli->timeout_ms ? cli->timeout_ms : 2000;
	/* An endpoint that listens on every interface is probed on the loopback. */
	if (!address ||
	    strcmp(address, "0.0.0.0") == 0)
		client_options.link.tcp.address = "127.0.0.1";
	else if (strcmp(address, "::") == 0)
		client_options.link.tcp.address = "::1";
	client_options.mqtt.retain    = false;
	client_options.mqtt.client_id = "elk-health";
	if (client_options.link.tcp.tls.enabled)
	{
		/* The endpoint's own certificate stands in for the client certificate it may ask for. */
		client_options.link.tcp.tls.insecure = true;
	}
	result = elk_client_open(&client_options, &client);
	if (result == ELK_OK)
		result = elk_client_read(client, &target, &value);
	if (result != ELK_OK &&
	    result != ELK_ERR_NO_VALUE)
	{
		fprintf(stderr, "unhealthy: %s\n", client ? elk_client_last_error(client) : elk_last_error(NULL));
		elk_client_close(client);
		return 1;
	}
	elk_client_close(client);
	return 0;
}

/** @brief --health: probes the first device of the selected endpoint; the exit status. */
static int
run_health(const cli_t* cli, elk_t* ctx, const elk_endpoint_t* options)
{
	elk_device_info_t	info;
	const char*	first = NULL;
	const char*	names[ELK_MAX_DEVICES];
	size_t		device_count = device_names(ctx, names);

	for (size_t i = 0; i < device_count && !first; i++)
	{
		if (serves(ctx, names[i], options->name))
			first = names[i];
	}
	if (!first ||
	    elk_device_info(ctx, first, &info) != ELK_OK)
	{
		fprintf(stderr, "%s: no device to probe\n", cli->config_path);
		return 1;
	}
	if (options->framing == ELK_FRAMING_MQTT)
		return run_mqtt_health(cli, options);
	if (elk_modbus_probe(options, (uint8_t)info.ids[0].address, cli->timeout_ms ? cli->timeout_ms : 2000) != ELK_OK)
	{
		fprintf(stderr, "unhealthy: %s\n", elk_last_error(NULL));
		return 1;
	}
	return 0;
}

/** @brief Runs the endpoints of @p ctx, built from @p options, until stopped; the exit status. */
static int
run_endpoints(elk_t* ctx, const elk_endpoint_t* options, size_t count)
{
	int status;

	elk_stop_on_signals(&g_ctx);
	for (size_t i = 0; i < count; i++)
	{
		if (elk_endpoint_pty_name(ctx, options[i].name))
		{
			printf("%s%s%s%s PTY slave: %s\n", options[i].name ? "[" : "", options[i].name ? options[i].name : "",
			       options[i].name ? "] " : "",
			       options[i].framing == ELK_FRAMING_MODBUS_RTU ? "RTU" : "ASCII",
			       elk_endpoint_pty_name(ctx, options[i].name));
			fflush(stdout);
		}
	}
	g_ctx  = ctx;
	status = elk_run(ctx) == ELK_ERR_IO ? 1 : 0;
	g_ctx  = NULL;
	return status;
}

/** @brief Fills @p names with the remote names of the context and returns how many there are. */
static size_t
remote_names(elk_t* ctx, const char* names[ELK_MAX_REMOTES])
{
	elk_list_t	list = { .names = names, .capacity = ELK_MAX_REMOTES };

	if (elk_list(ctx, ELK_OBJECT_REMOTE, NULL, &list) != ELK_OK)
		return 0;
	return list.count;
}

/** @brief --check=verbose and the start-up summary: one line per remote. */
static void
print_remotes(elk_t* ctx)
{
	const char*	names[ELK_MAX_REMOTES];
	size_t		count = remote_names(ctx, names);

	for (size_t i = 0; i < count; i++)
	{
		elk_remote_info_t remote;

		if (elk_remote_info(ctx, names[i], &remote) == ELK_OK)
		{
			printf("remote %s: %s", remote.name, remote.address);
			if (remote.device.protocol == ELK_PROTOCOL_MODBUS)
				printf(", unit %u", remote.device.address);
			putchar('\n');
		}
	}
}

/**
 * @brief Builds the context to work on from what the config described, and puts it in @p ctx.
 *
 * @p check_only validates the endpoints and opens none. The exit status when it fails is 1 for a
 * mistake of the config, a serial device or a failed check, 2 for an endpoint that cannot start, and
 * the message is printed unless the transport already logged why it could not listen.
 */
static int
build_context(const cli_t* cli, const elk_options_t* loaded, elk_endpoint_t* options, size_t count,
	      bool check_only, elk_t** ctx)
{
	elk_options_t	desc = *loaded;
	elk_result_t	failure;

	desc.endpoints      = options;
	desc.endpoint_count = (uint32_t)count;
	desc.check_only     = check_only;
	if (cli->tui_ms)
		desc.tui_ms = cli->tui_ms;
	failure = elk_build(&desc, ctx);
	if (failure == ELK_OK)
		return 0;
	if (check_only ||
	    failure != ELK_ERR_LISTEN)
		fprintf(stderr, "%s: %s\n", cli->config_path, elk_last_error(NULL));
	/* A mistake of the config, a serial device or any failure of a check is 1; an endpoint that cannot start is 2. */
	return check_only ||
	       failure == ELK_ERR_SERIAL ||
	       strncmp(elk_last_error(NULL), "endpoints[", 10) != 0 ? 1 : 2;
}

/** @brief Everything after the arguments are known; the exit status. */
static int
run(const cli_t* cli, elk_t* loader)
{
	elk_endpoint_t	options[ELK_MAX_ENDPOINTS];
	elk_options_t		loaded;
	elk_t*			ctx = NULL;
	size_t			count;
	size_t			selected = 0;
	int			status;

	if (elk_load_config(loader, ELK_CONFIG_FILE, cli->config_path, &loaded) != ELK_OK)
	{
		fprintf(stderr, "%s\n", elk_last_error(loader));
		return 1;
	}
	count = loaded.endpoint_count < ELK_MAX_ENDPOINTS ? loaded.endpoint_count : ELK_MAX_ENDPOINTS;
	for (size_t i = 0; i < count; i++)
		options[i] = loaded.endpoints[i];
	if (count == 0)
	{
		/* --web and --endpoint apply to an endpoint of the config; with none they would be ignored. */
		if (cli->endpoint_id)
		{
			fprintf(stderr, "%s: no endpoint with id '%s'\n", cli->config_path, cli->endpoint_id);
			return 2;
		}
		if (cli->web)
		{
			fprintf(stderr, "%s: --web needs an (endpoint ...) to serve the web UI on\n", cli->config_path);
			return 2;
		}
		if (cli->health &&
		    cli->check == CHECK_OFF)
		{
			fprintf(stderr, "%s: no endpoint to probe\n", cli->config_path);
			return 1;
		}
	}
	else if (!select_endpoint(cli, options, count, &selected))
	{
		fprintf(stderr, "%s: no endpoint with id '%s'\n", cli->config_path, cli->endpoint_id);
		return 2;
	}
	if (cli->web &&
	    count)
	{
		elk_endpoint_t* web = &options[selected];

		if (!web->http_address)
		{
			web->http_address = "127.0.0.1";
		}
		web->http_ui      = true;
		web->http_control = true;
	}
	/* --check and --health look at the config; only a run opens the endpoints. */
	status = build_context(cli, &loaded, options, count, cli->check != CHECK_OFF || cli->health, &ctx);
	if (status)
		return status;
	if (cli->health &&
	    count)
		status = run_health(cli, ctx, &options[selected]);
	else if (count == 0 &&
		 cli->check == CHECK_OFF)
		status = run_endpoints(ctx, options, 0);
	else
	{
		if (count == 0 &&
		    cli->check != CHECK_QUIET)
		{
			const char*	names[ELK_MAX_DEVICES];
			size_t		device_count = device_names(ctx, names);
			const char*	remote_list[ELK_MAX_REMOTES];

			printf("%zu device%s, no endpoint%s\n", device_count,
			       device_count == 1 ? "" : "s",
			       remote_names(ctx, remote_list) ? "" : ": the config only simulates the devices");
			print_remotes(ctx);
		}
		else if (cli->check != CHECK_QUIET)
		{
			for (size_t i = 0; i < count; i++)
				print_summary(ctx, &options[i]);
			print_remotes(ctx);
		}
		if (cli->check == CHECK_OFF)
			status = run_endpoints(ctx, options, count);
		else if (cli->check == CHECK_VERBOSE)
			puts("config OK");
	}
	elk_destroy(ctx);
	return status;
}

/** @brief A hex digit's value, or -1. */
static inline int
hex_value(char ch)
{
	switch (ch)
	{
	case '0' ... '9': { return ch - '0'; } break;
	case 'a' ... 'f': { return ch - 'a' + 10; } break;
	case 'A' ... 'F': { return ch - 'A' + 10; } break;
	default: { return -1; } break;
	}
}

/**
 * @brief Turns a frame argument into bytes: hex (spaces, ':', ',', '-' and 0x prefixes between
 *        bytes are ignored), or, when it starts with ':', the ASCII frame text itself (CR LF added
 *        when missing).
 */
static bool
parse_frame_text(const char* text, uint8_t* out, size_t cap, size_t* len)
{
	size_t	n = 0;
	int	high = -1;

	while (*text == ' ' ||
	       *text == '\t')
		text++;
	if (*text == ':')
	{
		size_t end = strlen(text);

		while (end > 0 &&
		       (text[end - 1] == '\r' || text[end - 1] == '\n' || text[end - 1] == ' ' ||
			text[end - 1] == '\t'))
			end--;
		if (end >= 4 &&
		    memcmp(text + end - 4, "\\r\\n", 4) == 0)
			end -= 4;
		if (end + 2 > cap)
			return false;
		memcpy(out, text, end);
		out[end]     = '\r';
		out[end + 1] = '\n';
		*len         = end + 2;
		return true;
	}
	for (; *text; text++)
	{
		int v;

		switch (*text)
		{
		case ' ':
		case '\t':
		case '\r':
		case '\n':
		case ':':
		case ',':
		case '-': { continue; } break;
		default: { } break;
		}
		if (*text == '0' &&
		    high < 0 &&
		    (text[1] == 'x' || text[1] == 'X'))
		{
			text++;
			continue;
		}
		v = hex_value(*text);
		if (v < 0)
		{
			fprintf(stderr, "invalid character '%c' in frame\n", *text);
			return false;
		}
		if (high < 0)
			high = v;
		else
		{
			if (n >= cap)
				return false;
			out[n++] = (uint8_t)((high << 4) | v);
			high     = -1;
		}
	}
	if (high >= 0)
	{
		fprintf(stderr, "odd number of hex digits in frame\n");
		return false;
	}
	*len = n;
	return true;
}

/** @brief Decodes one frame argument or stdin line; the exit status it contributes. */
static int
decode_one(const cli_t* cli, const char* text, bool first)
{
	static uint8_t	frame[4096];
	static char	out[ELK_MAX_DECODE_BUFFER];
	size_t		frame_len = 0;
	size_t		out_size   = 0;
	elk_result_t	result;

	if (!parse_frame_text(text, frame, sizeof(frame), &frame_len))
	{
		fprintf(stderr, "cannot read the frame '%.40s'\n", text);
		return 2;
	}
	result = cli->mqtt ?
		 elk_mqtt_decode_packet(frame, frame_len, cli->log_json, out, sizeof(out), &out_size) :
		 elk_modbus_decode_frame(frame, frame_len, cli->framing, cli->direction, cli->log_json, out,
					 sizeof(out), &out_size);
	if (result != ELK_OK &&
	    result != ELK_ERR_FRAME)
	{
		fprintf(stderr, "cannot decode the frame '%.40s'\n", text);
		return 2;
	}
	if (!cli->log_json &&
	    !first)
		putchar('\n');
	fputs(out, stdout);
	if (cli->log_json)
		putchar('\n');
	return result == ELK_ERR_FRAME ? 1 : 0;
}

/** @brief --decode: 0 if every frame decoded, 1 if one is malformed, 2 for unreadable input. */
static int
run_decode(const cli_t* cli)
{
	static char	line[16384];
	int		status = 0;
	bool		first  = true;

	for (size_t i = 0; i < cli->frame_count; i++)
	{
		int one = decode_one(cli, cli->frames[i], first);

		status = one > status ? one : status;
		first  = false;
	}
	if (cli->frame_count > 0)
		return status;
	while (fgets(line, sizeof(line), stdin))
	{
		const char*	p = line;
		int		one;

		while (*p == ' ' ||
		       *p == '\t')
			p++;
		switch (*p)
		{
		case '\0':
		case '\n':
		case '\r':
		case '#': { continue; } break;
		default: { } break;
		}
		one    = decode_one(cli, line, first);
		status = one > status ? one : status;
		first  = false;
	}
	return status;
}

int
main(int argc, char** argv)
{
	cli_t		cli = { 0 };
	elk_t*	ctx = NULL;
	int		status;

	if (!parse_args(argc, argv, &cli))
		return 2;

	if (cli.show_version)
	{
#ifdef ELK_GIT_REVISION
		printf("elk %s (%s)\n", elk_version(), ELK_GIT_REVISION);
#else
		printf("elk %s\n", elk_version());
#endif
		return 0;
	}

	if (cli.decode &&
	    !cli.show_help)
		return run_decode(&cli);

	if (cli.show_help ||
	    !cli.config_path)
	{
		print_usage();
		return cli.show_help ? 0 : 2;
	}

	elk_set_log_level(cli.verbose ? ELK_LOG_DEBUG : ELK_LOG_INFO);
	elk_set_log_format(cli.log_json ? ELK_LOG_JSON : ELK_LOG_TEXT);
	if (elk_create(&ctx) != ELK_OK)
	{
		fprintf(stderr, "%s\n", elk_last_error(NULL));
		return 1;
	}
	status = run(&cli, ctx);
	elk_destroy(ctx);
	return status;
}

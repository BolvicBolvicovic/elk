/* elk_load_config() describes a whole config as an elk_options_t: devices, remotes and defined actions. */
#define _GNU_SOURCE
#include "api/elk_internal.h"
#include "device/device.h"
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "build_config.h"
#include "elk.h"
#include "modbus/pdu.h"
#include "tests/tests_utils/test_config.h"
#include "tests/tests_utils/test_support.h"
#include <dirent.h>
#include <stdio.h>
#include <string.h>

#if WITH_CONFIG

static bool
str_eq(const char* a, const char* b)
{
	return (!a && !b) || (a && b && strcmp(a, b) == 0);
}

/** @brief Compares two points; the pointers inside are compared as text, the rest byte by byte. */
static bool
same_point(const elk_point_t* a, const elk_point_t* b)
{
	elk_point_t	x = *a;
	elk_point_t	y = *b;

	if (!str_eq(a->name, b->name) ||
	    !str_eq(a->text, b->text) ||
	    !str_eq(a->note, b->note) ||
	    !str_eq(a->unit, b->unit))
		return false;
	for (u32 i = 0; i < ELK_PROTOCOL_COUNT; i++)
	{
		if (!str_eq(a->ids[i].mqtt, b->ids[i].mqtt))
			return false;
		x.ids[i].mqtt = y.ids[i].mqtt = NULL;
	}
	if (a->kind == ELK_POINT_LAG)
	{
		if (!str_eq(a->lag.target_point, b->lag.target_point))
			return false;
		x.lag.target_point = y.lag.target_point = NULL;
	}
	x.name = y.name = NULL;
	x.text = y.text = NULL;
	x.note = y.note = NULL;
	x.unit = y.unit = NULL;
	return memcmp(&x, &y, sizeof(x)) == 0;
}

#define SAME(cond, what) \
	do { if (!(cond)) { snprintf(why, size, "%s", what); return false; } } while (0)

/** @brief Whether two device descriptions are the same; `why` says what differs. */
static bool
same_device(const elk_device_options_t* a, const elk_device_options_t* b, char* why, size_t size)
{
	SAME(str_eq(a->name, b->name), "name");
	for (u32 i = 0; i < ELK_PROTOCOL_COUNT; i++)
	{
		SAME(a->ids[i].protocol == b->ids[i].protocol && a->ids[i].address == b->ids[i].address &&
		     str_eq(a->ids[i].mqtt, b->ids[i].mqtt), "ids");
	}
	SAME(a->point_count == b->point_count, "point_count");
	for (u32 i = 0; i < a->point_count; i++)
		SAME(same_point(&a->points[i], &b->points[i]), a->points[i].name ? a->points[i].name : "a point");
	SAME(a->fault_count == b->fault_count, "fault_count");
	SAME(a->fault_count == 0 || memcmp(a->faults, b->faults, a->fault_count * sizeof(*a->faults)) == 0, "faults");
	SAME(a->function_count == b->function_count, "function_count");
	for (u32 i = 0; i < a->function_count; i++)
	{
		SAME(str_eq(a->functions[i].name, b->functions[i].name) && a->functions[i].id.modbus == b->functions[i].id.modbus &&
		     str_eq(a->functions[i].cases, b->functions[i].cases), "a function");
	}
	SAME(a->custom_fault_count == b->custom_fault_count, "custom_fault_count");
	for (u32 i = 0; i < a->custom_fault_count; i++)
	{
		elk_custom_fault_t	x = a->custom_faults[i];
		elk_custom_fault_t	y = b->custom_faults[i];

		SAME(str_eq(x.name, y.name) && str_eq(x.point, y.point) && str_eq(x.script, y.script) &&
		     str_eq(x.else_script, y.else_script), "a custom fault");
		x.name = y.name = x.point = y.point = x.script = y.script = x.else_script = y.else_script = NULL;
		SAME(memcmp(&x, &y, sizeof(x)) == 0, "a custom fault trigger or filter");
	}
	SAME(a->machine_count == b->machine_count, "machine_count");
	for (u32 i = 0; i < a->machine_count; i++)
		SAME(str_eq(a->machines[i], b->machines[i]), "a machine");
	SAME(a->point_action_count == b->point_action_count, "point_action_count");
	for (u32 i = 0; i < a->point_action_count; i++)
	{
		SAME(str_eq(a->point_actions[i].point, b->point_actions[i].point) &&
		     a->point_actions[i].trigger == b->point_actions[i].trigger &&
		     str_eq(a->point_actions[i].body, b->point_actions[i].body), "a point action");
	}
	SAME(a->modbus.any_unit == b->modbus.any_unit, "any_unit");
	SAME(str_eq(a->modbus.gateway.remote, b->modbus.gateway.remote) && a->modbus.gateway.unit == b->modbus.gateway.unit, "gateway");
	SAME(a->modbus.file_record_count == b->modbus.file_record_count, "file_record_count");
	for (u32 i = 0; i < a->modbus.file_record_count; i++)
	{
		const elk_modbus_file_record_t*	x = &a->modbus.file_records[i];
		const elk_modbus_file_record_t*	y = &b->modbus.file_records[i];

		SAME(x->file == y->file && x->record == y->record && x->count == y->count &&
		     memcmp(x->values, y->values, x->count * sizeof(*x->values)) == 0, "a file record");
	}
	SAME(a->modbus.fifo_count == b->modbus.fifo_count, "fifo_count");
	for (u32 i = 0; i < a->modbus.fifo_count; i++)
	{
		const elk_modbus_fifo_t*	x = &a->modbus.fifos[i];
		const elk_modbus_fifo_t*	y = &b->modbus.fifos[i];

		SAME(x->address == y->address && x->count == y->count &&
		     (x->count == 0 || memcmp(x->values, y->values, x->count * sizeof(*x->values)) == 0), "a fifo");
	}
	SAME(a->modbus.canopen_object_count == b->modbus.canopen_object_count, "canopen_object_count");
	for (u32 i = 0; i < a->modbus.canopen_object_count; i++)
	{
		const elk_modbus_canopen_object_t*	x = &a->modbus.canopen_objects[i];
		const elk_modbus_canopen_object_t*	y = &b->modbus.canopen_objects[i];

		SAME(x->node == y->node && x->index == y->index && x->subindex == y->subindex && x->size == y->size &&
		     memcmp(x->data, y->data, x->size) == 0, "a canopen object");
	}
	SAME(a->modbus.device_id_object_count == b->modbus.device_id_object_count, "device_id_object_count");
	for (u32 i = 0; i < a->modbus.device_id_object_count; i++)
	{
		SAME(a->modbus.device_id_objects[i].id == b->modbus.device_id_objects[i].id &&
		     str_eq(a->modbus.device_id_objects[i].value, b->modbus.device_id_objects[i].value), "an identification object");
	}
	SAME(a->modbus.server_id_additional_data_size == b->modbus.server_id_additional_data_size &&
	     (a->modbus.server_id_additional_data_size == 0 ||
	      memcmp(a->modbus.server_id_additional_data, b->modbus.server_id_additional_data,
		     a->modbus.server_id_additional_data_size) == 0), "server_id_additional_data");
	SAME(a->modbus.com_event_log_count == b->modbus.com_event_log_count &&
	     (a->modbus.com_event_log_count == 0 ||
	      memcmp(a->modbus.com_event_log, b->modbus.com_event_log, a->modbus.com_event_log_count) == 0), "com_event_log");
	SAME(a->modbus.server_id == b->modbus.server_id && a->modbus.has_run_indicator == b->modbus.has_run_indicator &&
	     a->modbus.run_indicator == b->modbus.run_indicator && a->modbus.exception_status == b->modbus.exception_status &&
	     a->modbus.com_status == b->modbus.com_status, "the Modbus status bytes");
	return true;
}

/** @brief Both devices answer a read of every mapped point alike, at the same time after their start. */
static void
same_answers(const char* path, device_t* a, device_t* b)
{
	static const u8	FC[SPACE_COUNT] = { [SPACE_COIL] = 1, [SPACE_DISCRETE] = 2, [SPACE_INPUT] = 4, [SPACE_HOLDING] = 3 };

	ASSERT_EQ(a->point_count, b->point_count);
	for (u32 i = 0; i < a->point_count; i++)
	{
		const point_t*	point = &a->points[i];
		u16		width = (u16)point_width(point);
		u8		req[5];
		u8		resp_a[260];
		u8		resp_b[260];
		u32		len_a;
		u32		len_b;

		if (point->space == SPACE_NONE ||
		    point->kind == POINT_CLOCK)
			continue;
		req[0] = FC[point->space];
		req[1] = (u8)(point->address >> 8);
		req[2] = (u8)point->address;
		req[3] = (u8)(width >> 8);
		req[4] = (u8)width;
		len_a = modbus_handle_pdu(a, a->start_ms + 1234, req, 5, resp_a);
		len_b = modbus_handle_pdu(b, b->start_ms + 1234, req, 5, resp_b);
		ASSERT_MSG(len_a == len_b && memcmp(resp_a, resp_b, len_a) == 0, "%s: device %s answers differently at %s %u",
			   path, a->name, space_name(point->space), point->address);
	}
}

/**
 * @brief Loads `path`, builds what elk_load_config() returned, and checks that describing the built
 *        context gives the same description: nothing was lost on the way to the options.
 */
static void
round_trip(const char* path)
{
	elk_t*			loaded = NULL;
	elk_t*			built = NULL;
	elk_options_t		out;
	elk_options_t		again;
	elk_device_options_t*	devices;
	config_t		original;
	char			why[256];
	static char		text[1 << 16];
	FILE*			file = fopen(path, "rb");
	size_t			size = file ? fread(text, 1, (1 << 16) - 1, file) : 0;

	if (file)
		fclose(file);
	text[size] = '\0';
	ASSERT_MSG(file != NULL && size > 0, "%s: cannot read the profile", path);
	ASSERT_MSG(ts_load_config_text(text, &original, why, sizeof(why)), "%s: %s", path, why);
	ASSERT_EQ(elk_create(&loaded), ELK_OK);
	DEFER(ts_defer_destroy, &loaded);
	ASSERT_MSG(elk_load_config(loaded, ELK_CONFIG_FILE, path, &out) == ELK_OK, "%s: %s", path, elk_last_error(loaded));
	ASSERT_EQ(ts_device_count(loaded), 0);	/* a load only describes: the context gets no device */
	ASSERT_EQ(out.device_count > 0, true);

	/* Build it without the endpoints (they listen on the ports of the file): the description minus them. */
	devices = ARENA_PUSH_ARRAY_ALIGNED(loaded->arena, elk_device_options_t, out.device_count, 16);
	ASSERT(devices != NULL);
	memcpy(devices, out.devices, out.device_count * sizeof(*devices));
	for (u32 i = 0; i < out.device_count; i++)
		devices[i].endpoint_count = 0;
	again = (elk_options_t){ .devices = devices, .device_count = out.device_count, .remotes = out.remotes,
				 .remote_count = out.remote_count, .defined_actions = out.defined_actions,
				 .defined_action_count = out.defined_action_count };
	ASSERT_MSG(elk_build(&again, &built) == ELK_OK, "%s: build: %s", path, elk_last_error(NULL));
	DEFER(ts_defer_destroy, &built);
	ASSERT_EQ(ts_device_count(built), out.device_count);
	for (u32 i = 0; i < out.device_count; i++)
	{
		elk_device_options_t	second;
		device_t*		dev = find_device_named(built, out.devices[i].name);

		ASSERT_MSG(dev != NULL, "%s: device %s is missing", path, out.devices[i].name);
		ASSERT_EQ(api_export_device(built, dev, out.remotes, out.remote_count, &second), ELK_OK);
		ASSERT_MSG(same_device(&devices[i], &second, why, sizeof(why)), "%s: device %s differs in %s", path,
			   out.devices[i].name, why);
		same_answers(path, original.devices[i], dev);
	}
}

TEST(EveryProfileRoundTripsThroughItsOptions)
{
	DIR*		dir = opendir("profiles");
	struct dirent*	entry;
	u32		seen = 0;

	ASSERT(dir != NULL);
	while ((entry = readdir(dir)) != NULL)
	{
		char	path[512];
		size_t	n = strlen(entry->d_name);

		if (n < 5 || strcmp(entry->d_name + n - 4, ".scm") != 0)
			continue;
		snprintf(path, sizeof(path), "profiles/%s", entry->d_name);
		round_trip(path);
		seen++;
	}
	closedir(dir);
	ASSERT_EQ(seen >= 20, true);
}

TEST(LoadConfigReturnsDevicesRemotesAndDefinedActions)
{
	static const char	TEXT[] =
		"(remote \"plc\" (address \"127.0.0.1\") (port 1))\n"
		"(define-action \"bump\" (param step 1) (set! self (+ self step)))\n"
		"(device \"d\" (id (modbus 3))\n"
		"  (point \"n\" (id (modbus (holding 0))) (static 5) (on-read (bump (step 2))))\n"
		"  (point \"c\" (id (modbus (coil 0))))\n"
		"  (machine m (initial a) (state a) (state b) (transition a b (when (coil 0)))))\n"
		"(device \"g\" (id (modbus 4)) (gateway \"plc\"))\n";
	elk_t*		ctx = NULL;
	elk_options_t	out;

	ASSERT_EQ(elk_create(&ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(elk_load_config(ctx, ELK_CONFIG_TEXT, TEXT, &out), ELK_OK);
	ASSERT_EQ(out.device_count, 2);
	ASSERT_EQ(out.remote_count, 1);
	ASSERT_EQ(out.defined_action_count, 1);
	ASSERT(strstr(out.defined_actions[0], "define-action") != NULL);
	ASSERT_EQ(out.remotes[0].name, "plc");
	ASSERT_EQ(out.devices[0].name, "d");
	ASSERT_EQ(out.devices[0].point_count, 2);
	ASSERT_EQ(out.devices[0].point_action_count, 1);
	ASSERT_EQ(out.devices[0].point_actions[0].point, "n");
	ASSERT_EQ(out.devices[0].point_actions[0].trigger, ELK_ACTION_ON_READ);
	ASSERT(strstr(out.devices[0].point_actions[0].body, "bump") != NULL);
	ASSERT_EQ(out.devices[0].machine_count, 1);
	ASSERT(strstr(out.devices[0].machines[0], "machine") != NULL);
	ASSERT_EQ(out.devices[1].modbus.gateway.remote, "plc");
}

TEST(LoadConfigAddsNothingToTheContext)
{
	static const char	TEXT[] =
		"(remote \"plc\" (port 1))\n"
		"(endpoint \"ep\" (port 1))\n"
		"(device \"d\" (id (modbus 3)) (endpoints \"ep\") (point \"n\" (id (modbus (holding 0))) (static 5)))\n";
	elk_t*		ctx = NULL;
	elk_options_t	out;

	ASSERT_EQ(elk_create(&ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(elk_load_config(ctx, ELK_CONFIG_TEXT, TEXT, &out), ELK_OK);
	ASSERT_EQ(out.device_count, 1);
	ASSERT_EQ(ts_device_count(ctx), 0);
	ASSERT_EQ(ts_remote_count(ctx), 0);
	ASSERT(ts_endpoint_at(ctx, 0) == NULL);

	/* Without somewhere to put it the config is only checked. */
	ASSERT_EQ(elk_load_config(ctx, ELK_CONFIG_TEXT, TEXT, NULL), ELK_OK);
	ASSERT_EQ(elk_load_config(ctx, ELK_CONFIG_TEXT, "(device \"d\" (statik 1))", NULL), ELK_ERR_CONFIG);
}

#else

TEST(LoadConfigWithoutConfigSupportReturnsNothing)
{
	elk_t*		ctx = NULL;
	elk_options_t	out = { .device_count = 7 };

	ASSERT_EQ(elk_create(&ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(elk_load_config(ctx, ELK_CONFIG_TEXT, "", &out), ELK_ERR_UNSUPPORTED);
	ASSERT_EQ(out.device_count, 0);
}

#endif

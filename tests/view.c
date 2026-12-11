/* The live register view: the table drawn for a fake terminal size and the line output. */
#include "api/elk_internal.h"
#include "vtest.h"
#include "tests/tests_utils/test_support.h"
#include "elk.h"
#include "view/view.h"
#include <stdio.h>
#include <string.h>

static device_t*
make_device(elk_t* ctx, uint8_t unit, uint32_t points)
{
	elk_device_id_t dev = ELK_DEVICE_NONE;

	elk_add_device(ctx, &(elk_protocol_ids_t){ .modbus = { .address = unit } }, "d", &dev);
	for (uint32_t i = 0; i < points; i++)
	{
		elk_point_t p = { .id.modbus.space = ELK_HOLDING, .id.modbus.address = i, .type = ELK_TYPE_U16, .value = 100 + i, .readable = true };

		elk_device_add_point(ctx, dev, &p);
	}
	return elk_device_internal(ctx, dev);
}

static u32
count_char(const char* text, char c)
{
	u32 n = 0;

	for (; *text; text++)
		n += *text == c;
	return n;
}

TEST(ViewTableShowsHeaderRateAndPoints)
{
	static char	out[VIEW_FRAME_MAX];
	elk_t*	ctx = NULL;
	device_t*	devices[1];
	view_t		view = { .interval_ms = 250, .table = true };

	elk_create(&ctx);
	DEFER(ts_defer_destroy, &ctx);
	devices[0] = make_device(ctx, 7, 3);
	view_render_table(&view, devices, 1, 24, 80, 1000, out, sizeof(out));
	ASSERT_EQ(strstr(out, "elk  1 device, 3 points  refresh 250 ms, achieved -") != NULL);
	ASSERT_EQ(strstr(out, "UNIT  TABLE") != NULL);
	ASSERT_EQ(strstr(out, "7     holding       1  u16     101") != NULL);
	ASSERT_EQ(view.height, 5);
	ASSERT_EQ(out[0] == '\r' && strstr(out, "\x1b[J") != NULL);
	ASSERT_EQ(strstr(out, "more point"), NULL);

	/* The second frame moves back over the first one and reports the achieved rate. */
	view.last_ms = 1000;
	view_render_table(&view, devices, 1, 24, 80, 1500, out, sizeof(out));
	ASSERT_EQ(strncmp(out, "\r\x1b[4A", 5) == 0);
	ASSERT_EQ(strstr(out, "achieved 2.00/s") != NULL);
}

TEST(ViewTableFitsTheTerminalHeight)
{
	static char	out[VIEW_FRAME_MAX];
	elk_t*	ctx = NULL;
	device_t*	devices[1];
	view_t		view = { .interval_ms = 1000, .table = true };

	elk_create(&ctx);
	DEFER(ts_defer_destroy, &ctx);
	devices[0] = make_device(ctx, 1, 40);
	view_render_table(&view, devices, 1, 10, 80, 1000, out, sizeof(out));
	ASSERT_EQ(view.height, 10);
	ASSERT_EQ(count_char(out, '\n'), 9);
	ASSERT_EQ(strstr(out, "... 33 more points") != NULL);
	ASSERT_EQ(strstr(out, "holding       6  u16") != NULL && strstr(out, "holding       7  u16") == NULL);
}

TEST(ViewTableCutsLinesToTheWidthAndKeepsALogPane)
{
	static char	out[VIEW_FRAME_MAX];
	elk_t*	ctx = NULL;
	device_t*	devices[1];
	view_t		view = { .interval_ms = 1000, .table = true };

	elk_create(&ctx);
	DEFER(ts_defer_destroy, &ctx);
	devices[0] = make_device(ctx, 1, 2);
	snprintf(view.log[0], VIEW_LOG_WIDTH, "[warn] something went wrong");
	view.log_count = 1;
	view.log_next  = 1;
	view_render_table(&view, devices, 1, 20, 30, 1000, out, sizeof(out));
	ASSERT_EQ(strstr(out, "-- log --") != NULL && strstr(out, "[warn] something went wrong") != NULL);
	ASSERT_EQ(strstr(out, "elk  1 device, 2 points  r") != NULL && strstr(out, "refresh") == NULL);
	ASSERT_EQ(view.height == 2 + 2 + 2 && view.pane == 2);
	/* Closing erases the pane (its lines go to stderr once) and shows the cursor. */
	view_render_close(&view, out, sizeof(out));
	ASSERT_EQ(out, "\r\x1b[1A\x1b[J\x1b[?25h");
	view.pane = 0;
	view_render_close(&view, out, sizeof(out));
	ASSERT_EQ(out, "\n\x1b[?25h");
}

TEST(ViewShowsPointNotes)
{
	static u64	shown[VIEW_MAX_DEVICES][DEVICE_MAX_POINTS];
	static char	out[VIEW_FRAME_MAX];
	elk_t*	ctx = NULL;
	elk_device_id_t dev = ELK_DEVICE_NONE;
	device_t*	devices[1];
	view_t		view = { .interval_ms = 1000, .table = true, .shown = shown };
	elk_point_t	p = { .id.modbus.space = ELK_HOLDING, .id.modbus.address = 0, .type = ELK_TYPE_U16, .value = 5,
			      .note = "Setpoint \"C\"", .readable = true };
	elk_point_t	q = { .id.modbus.space = ELK_HOLDING, .id.modbus.address = 1, .type = ELK_TYPE_U16, .value = 6, .readable = true };
	elk_point_t	back;
	char		text[512];
	FILE*		f = tmpfile();
	size_t		n;

	elk_create(&ctx);
	DEFER(ts_defer_destroy, &ctx);
	elk_add_device(ctx, &(elk_protocol_ids_t){ .modbus = { .address = 2 } }, "d", &dev);
	ASSERT_EQ(elk_device_add_point(ctx, dev, &p), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ctx, dev, &q), ELK_OK);
	ASSERT_EQ(elk_device_point_at(ctx, dev, 0, &back) && strcmp(back.note, "Setpoint \"C\"") == 0);
	ASSERT_EQ(elk_device_point_at(ctx, dev, 1, &back) && back.note == NULL);
	devices[0] = elk_device_internal(ctx, dev);
	view_render_table(&view, devices, 1, 24, 80, 1000, out, sizeof(out));
	ASSERT_EQ(strstr(out, "VALUE  NOTE") != NULL);
	ASSERT_EQ(strstr(out, "u16     5      Setpoint \"C\"") != NULL);
	view_render_lines(&view, devices, 1, true, 1000, f);
	view.json = true;
	view_render_lines(&view, devices, 1, true, 1000, f);
	rewind(f);
	n = fread(text, 1, sizeof(text) - 1, f);
	text[n] = '\0';
	fclose(f);
	ASSERT_EQ(strstr(text, "unit 2 holding 0 = 5  # Setpoint \"C\"\nunit 2 holding 1 = 6\n") != NULL);
	ASSERT_EQ(strstr(text, "\"value\":5,\"note\":\"Setpoint \\\"C\\\"\"}\n") != NULL);
	ASSERT_EQ(strstr(text, "\"value\":6}\n") != NULL);
	/* A 64-byte note is refused. */
	p.id.modbus.address = 9;
	p.note = "01234567890123456789012345678901234567890123456789012345678901230123456789012345678901234567890123456789012345678901234567890123";
	ASSERT_EQ(elk_device_add_point(ctx, dev, &p) != ELK_OK);
}

TEST(ViewLinesPrintTheSnapshotThenOnlyChanges)
{
	static u64	shown[VIEW_MAX_DEVICES][DEVICE_MAX_POINTS];
	elk_t*	ctx = NULL;
	device_t*	devices[1];
	view_t		view = { .interval_ms = 1000, .shown = shown };
	char		text[512];
	FILE*		f = tmpfile();
	size_t		n;

	elk_create(&ctx);
	DEFER(ts_defer_destroy, &ctx);
	devices[0] = make_device(ctx, 7, 2);
	view_render_lines(&view, devices, 1, true, 1000, f);
	elk_device_set_value(ctx, elk_device_at(ctx, 0), ELK_HOLDING, 1, 5);
	view_render_lines(&view, devices, 1, false, 2000, f);
	rewind(f);
	n = fread(text, 1, sizeof(text) - 1, f);
	text[n] = '\0';
	fclose(f);
	ASSERT_EQ(strstr(text, "unit 7 holding 0 = 100\nunit 7 holding 1 = 101\nunit 7 holding 1 = 5\n") != NULL);
	ASSERT_EQ(count_char(text, '\n'), 3);
}

/* Closing a view keeps its buffers for the next open: toggling the terminal UI all day does not
 * grow the arena (arena memory is never freed). */
TEST(ViewReopenReusesItsBuffers)
{
	arena_t*	arena = ARENA_ALLOC();
	view_t		view  = { 0 };
	u32		pos;

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(view_open(&view, arena, 100));
	view_close(&view);
	pos = arena_pos(arena);
	for (u32 i = 0; i < 1000; i++)
	{
		ASSERT_EQ(view_open(&view, arena, 100));
		ASSERT_EQ(view.interval_ms, 100);
		view_close(&view);
		ASSERT_EQ(view.interval_ms, 0);
	}
	ASSERT_EQ(arena_pos(arena), pos);
}

/* An unmapped point has no table and address: the view shows its own value and its name. */
TEST(ViewShowsUnmappedPointsByNameWithTheirValue)
{
	static char	out[VIEW_FRAME_MAX];
	static u64	shown[VIEW_MAX_DEVICES][DEVICE_MAX_POINTS];
	elk_t*		ctx = NULL;
	elk_device_id_t	dev = ELK_DEVICE_NONE;
	device_t*	devices[1];
	view_t		view = { .interval_ms = 250, .table = true, .shown = shown };
	elk_point_t	scratch = { .id.modbus.space = ELK_SPACE_NONE, .type = ELK_TYPE_U16, .value = 42, .name = "scratch" };
	elk_point_t	label = { .id.modbus.space = ELK_SPACE_NONE, .type = ELK_TYPE_STRING, .length = 4, .text = "hi", .name = "label" };
	char		text[512];
	FILE*		f = tmpfile();
	size_t		n;

	elk_create(&ctx);
	DEFER(ts_defer_destroy, &ctx);
	elk_add_device(ctx, &(elk_protocol_ids_t){ .modbus = { .address = 3 } }, "d", &dev);
	ASSERT_EQ(elk_device_add_point(ctx, dev, &scratch), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ctx, dev, &label), ELK_OK);
	devices[0] = elk_device_internal(ctx, dev);
	view_render_table(&view, devices, 1, 24, 100, 1000, out, sizeof(out));
	ASSERT_MSG(strstr(out, "none          -  u16     42     scratch") != NULL, "%s", out);
	
	ASSERT_EQ(strstr(out, "\"hi\"") != NULL);
	ASSERT_EQ(strstr(out, "label") != NULL);
	view_render_lines(&view, devices, 1, true, 1000, f);
	view.json = true;
	view_render_lines(&view, devices, 1, true, 1000, f);
	rewind(f);
	n = fread(text, 1, sizeof(text) - 1, f);
	text[n] = '\0';
	fclose(f);
	ASSERT_EQ(strstr(text, "unit 3 none scratch = 42\nunit 3 none label = \"hi\"\n") != NULL);
	ASSERT_EQ(strstr(text, "\"name\":\"scratch\",\"value\":42}") != NULL);
}

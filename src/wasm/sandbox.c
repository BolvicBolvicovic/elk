/**
 * @file
 * @brief Flat C entry points for the WebAssembly sandbox page.
 */
#include "wasm/sandbox.h"
#include "os/os_net_wasm.h"
#include "vlib/c_types.h"
#include <string.h>

/** @brief Export a function to the page even when nothing in C calls it. */
#define WASM_EXPORT __attribute__((used)) __attribute__((visibility("default")))

/** @brief Shared text-in and bytes-out buffer; the page reads and writes it through mb_buffer(). */
enum
{
	MB_WASM_BUFFER_SIZE = 65536,
};

static u8 mb_buffer_data[MB_WASM_BUFFER_SIZE];

WASM_EXPORT const char*
mb_version(void)
{
	return mogbus_version();
}

WASM_EXPORT u64
mb_now_ms(void)
{
	return mogbus_now_ms();
}

WASM_EXPORT mogbus_t*
mb_create(void)
{
	mogbus_t* ctx = NULL;

	if (mogbus_create(&ctx) != MOGBUS_OK)
		return NULL;
	return ctx;
}

WASM_EXPORT void
mb_destroy(mogbus_t* ctx)
{
	mogbus_destroy(ctx);
}

WASM_EXPORT const char*
mb_last_error(mogbus_t* ctx)
{
	return mogbus_last_error(ctx);
}

WASM_EXPORT int
mb_load_config(mogbus_t* ctx, const char* text)
{
	return (int)mogbus_load_config_text(ctx, text);
}

WASM_EXPORT int
mb_step(mogbus_t* ctx, int max_wait_ms)
{
	return mogbus_step(ctx, max_wait_ms);
}

WASM_EXPORT void
mb_stop(mogbus_t* ctx)
{
	mogbus_stop(ctx);
}

WASM_EXPORT u32
mb_server_count(mogbus_t* ctx)
{
	return (u32)mogbus_config_server_count(ctx);
}

WASM_EXPORT int
mb_server_start(mogbus_t* ctx, u32 index)
{
	mogbus_server_t* server = NULL;

	return (int)mogbus_server_create_from_config_at(ctx, index, &server);
}

WASM_EXPORT int
mb_server_start_all(mogbus_t* ctx)
{
	u32 count = (u32)mogbus_config_server_count(ctx);

	if (count == 0)
		return (int)MOGBUS_ERR_INVALID;
	for (u32 i = 0; i < count; i++)
	{
		int rc = mb_server_start(ctx, i);

		if (rc != (int)MOGBUS_OK)
			return rc;
	}
	return (int)MOGBUS_OK;
}

WASM_EXPORT mogbus_device_t*
mb_add_device(mogbus_t* ctx, u32 unit_id, const char* name)
{
	mogbus_device_t* dev = NULL;

	if (mogbus_add_device(ctx, (uint8_t)unit_id, name, &dev) != MOGBUS_OK)
		return NULL;
	return dev;
}

WASM_EXPORT int
mb_device_add_forms(mogbus_device_t* dev, const char* text)
{
	return (int)mogbus_device_add_forms(dev, text);
}

WASM_EXPORT int
mb_device_set_value(mogbus_device_t* dev, int space, u32 address, double value)
{
	return (int)mogbus_device_set_value(dev, (mogbus_space_t)space, address, value);
}

WASM_EXPORT int
mb_device_get_value(mogbus_device_t* dev, int space, u32 address, double* value)
{
	return (int)mogbus_device_get_value(dev, (mogbus_space_t)space, address, value);
}

WASM_EXPORT u8*
mb_buffer(void)
{
	return mb_buffer_data;
}

WASM_EXPORT u32
mb_buffer_size(void)
{
	return (u32)sizeof(mb_buffer_data);
}

WASM_EXPORT int
mb_net_connect(const char* host, u32 port)
{
	return (int)wasm_net_connect(host, (u16)port);
}

WASM_EXPORT int
mb_net_send(int fd, const void* data, u32 len)
{
	return (int)wasm_net_send((os_socket_t)fd, data, len);
}

WASM_EXPORT int
mb_net_recv(int fd, void* data, u32 cap)
{
	return (int)wasm_net_recv((os_socket_t)fd, data, cap);
}

WASM_EXPORT int
mb_net_readable(int fd)
{
	return wasm_net_readable((os_socket_t)fd) ? 1 : 0;
}

WASM_EXPORT void
mb_net_close(int fd)
{
	wasm_net_close((os_socket_t)fd);
}

WASM_EXPORT int
mb_net_udp_open(const char* host, u32 port)
{
	return (int)wasm_net_udp_open(host, (u16)port);
}

WASM_EXPORT int
mb_net_udp_send(int fd, const char* host, u32 port, const void* data, u32 len)
{
	return (int)wasm_net_udp_send((os_socket_t)fd, host, (u16)port, data, len);
}

WASM_EXPORT int
mb_net_udp_recv(int fd, void* data, u32 cap, char* peer, u32 peer_cap)
{
	return (int)wasm_net_udp_recv((os_socket_t)fd, data, cap, peer, peer_cap);
}

WASM_EXPORT void
mb_net_reset(void)
{
	wasm_net_reset();
}

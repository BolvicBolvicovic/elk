/**
 * @file
 * @brief Fuzzes the WebSocket upgrade request and frame header parsers: what they consume stays inside
 *        the input, and the answer inside its buffer.
 */
#include "fuzz_common.h"
#include "util/websocket.h"
#include <string.h>

int
LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
	websocket_frame_t	f;
	char			answer[WEBSOCKET_RESPONSE_MAX];
	u32			used = 0;
	int			n;

	if (size > 4096)
		return 0;
	n = websocket_upgrade(data, (u32)size, &used, answer, sizeof(answer));
	if (n > 0)
	{
		FUZZ_CHECK(used >= 4 && used <= size);
		FUZZ_CHECK((size_t)n < sizeof(answer) && strlen(answer) == (size_t)n);
	}
	FUZZ_CHECK(websocket_header_parse(data, (u32)size, &f) <= (size < WEBSOCKET_HEADER_MAX ? size : WEBSOCKET_HEADER_MAX));
	return 0;
}

/**
 * @file
 * @brief Tests of the WebSocket upgrade and frame headers (util/websocket).
 */
#include "util/websocket.h"
#include "vlib/vtest.h"
#include <string.h>

TEST(WebsocketAnswersTheUpgradeOfRfc6455)
{
	static const char	request[] =
		"GET /chat HTTP/1.1\r\nHost: server.example.com\r\nupgrade: WebSocket\r\nConnection: Upgrade\r\n"
		"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Protocol: chat, mqtt\r\n"
		"Sec-WebSocket-Version: 13\r\n\r\nmore";
	char	out[WEBSOCKET_RESPONSE_MAX];
	u32	used = 0;
	u32	len = (u32)sizeof(request) - 1;
	int	n = websocket_upgrade((const u8*)request, len, &used, out, sizeof(out));

	ASSERT(n > 0);
	ASSERT_EQ(used, len - 4);
	ASSERT(strstr(out, "101 Switching Protocols") != NULL);
	ASSERT(strstr(out, "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n") != NULL);
	ASSERT(strstr(out, "Sec-WebSocket-Protocol: mqtt\r\n") != NULL);
	ASSERT_EQ(websocket_upgrade((const u8*)request, 40, &used, out, sizeof(out)), 0);	/* incomplete */
}

TEST(WebsocketRefusesARequestThatIsNoUpgrade)
{
	static const char	request[] = "GET / HTTP/1.1\r\nHost: x\r\n\r\n";
	char			out[WEBSOCKET_RESPONSE_MAX];
	u32			used = 0;

	ASSERT_EQ(websocket_upgrade((const u8*)request, sizeof(request) - 1, &used, out, sizeof(out)), -1);
}

TEST(WebsocketFrameHeadersRoundTrip)
{
	static const u8		masked[] = { 0x82, 0xFE, 0x01, 0x00, 1, 2, 3, 4 };
	websocket_frame_t	f;
	u8			head[4];

	ASSERT_EQ(websocket_header_parse(masked, 5, &f), 0u);
	ASSERT_EQ(websocket_header_parse(masked, sizeof(masked), &f), 8u);
	ASSERT(f.fin && f.masked && !f.reserved);
	ASSERT_EQ(f.opcode, WEBSOCKET_BINARY);
	ASSERT_EQ(f.len, 256u);
	ASSERT_EQ(f.mask[3], 4);
	ASSERT_EQ(websocket_header_build(head, WEBSOCKET_BINARY, 125), 2u);
	ASSERT_EQ(head[1], 125);
	ASSERT_EQ(websocket_header_build(head, WEBSOCKET_BINARY, 300), 4u);
	ASSERT_EQ(websocket_header_parse(head, 4, &f), 4u);
	ASSERT_EQ(f.len, 300u);
}

/**
 * @file
 * @brief The WebSocket upgrade and frame headers; see websocket.h.
 */
#include "util/websocket.h"
#include <stdio.h>
#include <string.h>

static u32
rol(u32 v, u32 n)
{
	return v << n | v >> (32 - n);
}

/* SHA-1 (FIPS 180-4) of at most 119 bytes, which the key and the GUID never exceed: two blocks. It is
 * here because the handshake needs it in a build without TLS too; nothing secret depends on it. */
static void
sha1(const u8* data, u32 len, u8 out[20])
{
	u32	h[5] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u };
	u8	msg[128] = { 0 };
	u32	blocks = len + 9 > 64 ? 2 : 1;

	memcpy(msg, data, len);
	msg[len] = 0x80;
	msg[blocks * 64 - 2] = (u8)((len * 8) >> 8);
	msg[blocks * 64 - 1] = (u8)(len * 8);
	for (u32 b = 0; b < blocks; b++)
	{
		u32	w[80];
		u32	v[5];

		for (u32 i = 0; i < 16; i++)
		{
			const u8*	p = msg + b * 64 + i * 4;

			w[i] = (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
		}
		for (u32 i = 16; i < 80; i++)
			w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
		memcpy(v, h, sizeof(v));
		for (u32 i = 0; i < 80; i++)
		{
			u32	f = i < 20 ? (v[1] & v[2]) | (~v[1] & v[3]) :
				    i < 40 ? v[1] ^ v[2] ^ v[3] :
				    i < 60 ? (v[1] & v[2]) | (v[1] & v[3]) | (v[2] & v[3]) :
					     v[1] ^ v[2] ^ v[3];
			u32	k = i < 20 ? 0x5A827999u : i < 40 ? 0x6ED9EBA1u : i < 60 ? 0x8F1BBCDCu : 0xCA62C1D6u;
			u32	t = rol(v[0], 5) + f + v[4] + k + w[i];

			v[4] = v[3];
			v[3] = v[2];
			v[2] = rol(v[1], 30);
			v[1] = v[0];
			v[0] = t;
		}
		for (u32 i = 0; i < 5; i++)
			h[i] += v[i];
	}
	for (u32 i = 0; i < 20; i++)
		out[i] = (u8)(h[i / 4] >> (24 - 8 * (i % 4)));
}

/* Base64 of the 20 bytes of a digest, with a NUL. */
static void
base64_digest(const u8 in[20], char out[29])
{
	static const char	digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	u32			n = 0;

	for (u32 i = 0; i < 20; i += 3)
	{
		u32	v = (u32)in[i] << 16 | (u32)(i + 1 < 20 ? in[i + 1] : 0) << 8 | (i + 2 < 20 ? in[i + 2] : 0);

		out[n++] = digits[v >> 18 & 63];
		out[n++] = digits[v >> 12 & 63];
		out[n++] = digits[v >> 6 & 63];
		out[n++] = digits[v & 63];
	}
	out[n - 1] = '=';	/* 20 bytes leave one short of a triple */
	out[n]     = '\0';
}

static char
lower(char c)
{
	return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

static bool
same_fold(const char* a, const char* b, u32 n)
{
	for (u32 i = 0; i < n; i++)
	{
		if (lower(a[i]) != lower(b[i]))
			return false;
	}
	return true;
}

/* Whether the comma-separated header value holds @p token. */
static bool
has_token(const char* value, u32 len, const char* token)
{
	u32	n = (u32)strlen(token);
	u32	at = 0;

	while (at < len)
	{
		u32	start = at;
		u32	end;

		while (at < len && value[at] != ',')
			at++;
		end = at++;
		while (start < end && (value[start] == ' ' || value[start] == '\t'))
			start++;
		while (end > start && (value[end - 1] == ' ' || value[end - 1] == '\t'))
			end--;
		if (end - start == n &&
		    same_fold(value + start, token, n))
			return true;
	}
	return false;
}

int
websocket_upgrade(const u8* request, u32 len, u32* used, char* out, u32 cap)
{
	const char*	text = (const char*)request;
	const char*	key = NULL;
	const char*	protocol = NULL;
	u32		key_len = 0;
	u32		end = 0;
	u32		line = 0;
	bool		upgrade = false;
	bool		version = false;
	u8		joined[96];
	u8		digest[20];
	char		accept[29];
	int		n;

	for (u32 i = 3; i < len && end == 0; i++)
	{
		if (memcmp(text + i - 3, "\r\n\r\n", 4) == 0)
			end = i + 1;
	}
	if (end == 0)
		return 0;
	if (end < 4 ||
	    memcmp(text, "GET ", 4) != 0)
		return -1;
	for (u32 i = 0; i + 1 < end; i++)
	{
		const char*	colon;
		const char*	value;
		u32		name_len;
		u32		value_len;

		if (text[i] != '\r' || text[i + 1] != '\n')
			continue;
		colon = memchr(text + line, ':', i - line);
		if (line > 0 &&
		    colon)
		{
			name_len  = (u32)(colon - (text + line));
			value     = colon + 1;
			value_len = (u32)(text + i - value);
			while (value_len > 0 && (*value == ' ' || *value == '\t'))
				value++, value_len--;
			while (value_len > 0 && (value[value_len - 1] == ' ' || value[value_len - 1] == '\t'))
				value_len--;
			if (name_len == 7 && same_fold(text + line, "Upgrade", 7))
				upgrade = has_token(value, value_len, "websocket");
			else if (name_len == 21 && same_fold(text + line, "Sec-WebSocket-Version", 21))
				version = value_len == 2 && memcmp(value, "13", 2) == 0;
			else if (name_len == 17 && same_fold(text + line, "Sec-WebSocket-Key", 17))
				key = value, key_len = value_len;
			else if (name_len == 22 && same_fold(text + line, "Sec-WebSocket-Protocol", 22))
				protocol = has_token(value, value_len, "mqtt") ? "mqtt" :
					   has_token(value, value_len, "mqttv3.1") ? "mqttv3.1" : protocol;
		}
		line = i + 2;
	}
	if (!upgrade ||
	    !version ||
	    !key ||
	    key_len == 0 ||
	    key_len > 48)
		return -1;
	memcpy(joined, key, key_len);
	memcpy(joined + key_len, "258EAFA5-E914-47DA-95CA-C5AB0DC85B11", 36);
	sha1(joined, key_len + 36, digest);
	base64_digest(digest, accept);
	n = snprintf(out, cap,
		     "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
		     "Sec-WebSocket-Accept: %s\r\n%s%s%s\r\n",
		     accept, protocol ? "Sec-WebSocket-Protocol: " : "", protocol ? protocol : "",
		     protocol ? "\r\n" : "");
	if (n <= 0 ||
	    (u32)n >= cap)
		return -1;
	*used = end;
	return n;
}

u32
websocket_header_parse(const u8* buf, u32 len, websocket_frame_t* out)
{
	u32	at = 2;
	u64	size;

	if (len < 2)
		return 0;
	out->fin      = (buf[0] & 0x80) != 0;
	out->reserved = (buf[0] & 0x70) != 0;
	out->opcode   = buf[0] & 0x0F;
	out->masked   = (buf[1] & 0x80) != 0;
	size          = buf[1] & 0x7F;
	if (size >= 126)
	{
		u32	n = size == 126 ? 2 : 8;

		if (len < at + n)
			return 0;
		size = 0;
		for (u32 i = 0; i < n; i++)
			size = size << 8 | buf[at++];
	}
	if (out->masked)
	{
		if (len < at + 4)
			return 0;
		memcpy(out->mask, buf + at, 4);
		at += 4;
	}
	out->len = size;
	return at;
}

u32
websocket_header_build(u8* out, u8 opcode, u32 len)
{
	out[0] = (u8)(0x80 | opcode);
	if (len < 126)
	{
		out[1] = (u8)len;
		return 2;
	}
	out[1] = 126;
	out[2] = (u8)(len >> 8);
	out[3] = (u8)len;
	return 4;
}

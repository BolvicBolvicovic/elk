/**
 * @file
 * @brief Bind address resolution shared by the listeners and the datagram medium.
 */
#include "net/net_bind.h"
#include "util/log.h"

u32
net_bind_addrs(const char* bind_address, u16 port, bool datagram, os_addr_t* out)
{
	os_addr_t	found[NET_BIND_ADDR_MAX];
	u32		n;
	u32		count = 0;

	if (os_addr_parse(&out[0], bind_address, port))
		return 1;
	n = os_resolve(bind_address, port, datagram, found, NET_BIND_ADDR_MAX);
	if (n == 0)
	{
		LOG_WARN("bind address '%s' is not an IP address and does not resolve to one", bind_address);
		return 0;
	}
	/* IPv4 first, so "localhost" binds 127.0.0.1 whatever order the resolver answers in. */
	for (u32 i = 0; i < n; i++)
	{
		if (!os_addr_is_ipv6(&found[i]))
			out[count++] = found[i];
	}
	for (u32 i = 0; i < n; i++)
	{
		if (os_addr_is_ipv6(&found[i]))
			out[count++] = found[i];
	}
	return count;
}

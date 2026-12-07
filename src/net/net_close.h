/**
 * @file
 * @brief Why a client connection was closed: shared by the media, the adapters and the
 *        connection hook, protocol-neutral.
 */
#ifndef NET_CLOSE_H
#define NET_CLOSE_H

typedef enum net_close_reason_t net_close_reason_t;

/** @brief Why a client connection was closed, as shown to the connection hook. */
enum net_close_reason_t
{
	NET_CLOSE_NONE,		/**< the connection was opened */
	NET_CLOSE_PEER,		/**< the client closed it (EOF or hang-up) */
	NET_CLOSE_IDLE_TIMEOUT,	/**< no traffic for the idle timeout */
	NET_CLOSE_DISCONNECT_FAULT,	/**< a disconnect fault fired */
	NET_CLOSE_TLS,		/**< TLS setup, handshake failure or handshake timeout */
	NET_CLOSE_ENDPOINT_STOP,	/**< the server was closed with the client connected */
	NET_CLOSE_ERROR,	/**< socket error or protocol violation (bad header, buffer full) */
	NET_CLOSE_RESTART_FAULT,	/**< a restart fault of the endpoint fired */
};

#endif

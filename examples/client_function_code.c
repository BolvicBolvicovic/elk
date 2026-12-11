/**
 * @file
 * @brief A vendor function code (0x41) answered by a callback, and a elk client that calls it.
 *
 * The endpoint runs on its own thread; the client only talks to it over a TCP socket, as it would to
 * a real device. Only "elk.h" is included from the library. Exit status 0 means both calls
 * behaved as expected.
 */
#include "elk.h"
#include <sys/socket.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

/** @brief The vendor function code of this example. */
enum { STATUS_CODE = 0x41 };

/** @brief Asks the kernel for a free loopback port (the port is reused right away). */
static uint16_t
free_port(void)
{
	struct sockaddr_in	addr = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	socklen_t		len  = sizeof(addr);
	int			fd   = socket(AF_INET, SOCK_STREAM, 0);
	uint16_t		port = 0;

	if (fd < 0)
		return 0;
	if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) == 0 &&
	    getsockname(fd, (struct sockaddr*)&addr, &len) == 0)
		port = ntohs(addr.sin_port);
	close(fd);
	return port;
}

/* Request 41 01 answers with the live value of holding register 0; anything else is exception 03. */
static int
status(void* user, elk_t* ctx, elk_device_id_t dev, uint8_t unit_id, uint8_t code, const uint8_t* data, size_t len,
       uint8_t* reply, size_t reply_cap, size_t* reply_len)
{
	double value = 0;

	(void)user; (void)unit_id; (void)code; (void)reply_cap;
	if (len != 1 || data[0] != 0x01)
		return 3;
	if (elk_device_get_value(ctx, dev, ELK_HOLDING, 0, &value) != ELK_OK)
		return 4;
	reply[0]   = (uint8_t)((unsigned)value >> 8);
	reply[1]   = (uint8_t)value;
	*reply_len = 2;
	return 0;
}

static void*
serve(void* endpoint)
{
	(void)elk_endpoint_run(endpoint);
	return NULL;
}

int
main(void)
{
	elk_t*		ctx = NULL;
	elk_device_id_t	dev = ELK_DEVICE_NONE;
	elk_point_t		point   = { .id.modbus.space = ELK_HOLDING, .id.modbus.address = 0, .type = ELK_TYPE_U16, .value = 1234,
					     .name = "holding-0", .readable = true };
	elk_endpoint_options_t	so      = elk_endpoint_options_defaults();
	elk_client_options_t	co      = elk_client_options_defaults();
	elk_endpoint_t*	endpoint  = NULL;
	elk_client_t*	client  = NULL;
	pthread_t		thread;
	bool			running = false;
	int			status_code = 1;

	so.id = "demo-tcp";	/* the endpoint id is required: the device below must list it */
	if (elk_create(&ctx) != ELK_OK)
	{
		fprintf(stderr, "%s\n", elk_last_error(NULL));
		return 1;
	}
	if (elk_add_device(ctx, &(elk_protocol_ids_t){ .modbus = { .address = 1 } }, "meter", &dev) != ELK_OK ||
	    elk_device_add_point(ctx, dev, &point) != ELK_OK ||
	    elk_device_add_function_code(ctx, dev, STATUS_CODE, status, NULL) != ELK_OK ||
	    elk_device_add_endpoint(ctx, dev, so.id) != ELK_OK)
	{
		fprintf(stderr, "device: %s\n", elk_last_error(ctx));
		goto done;
	}

	so.port = co.port = free_port();
	if (elk_endpoint_create(ctx, &so, &endpoint) != ELK_OK)
	{
		fprintf(stderr, "server: %s\n", elk_last_error(ctx));
		goto done;
	}
	running = pthread_create(&thread, NULL, serve, endpoint) == 0;

	/* The client knows nothing about the endpoint object: host, port, unit and function code. */
	if (elk_client_open(&co, &client) != ELK_OK ||
	    !running)
	{
		fprintf(stderr, "client: %s\n", client ? "no server thread" : elk_last_error(NULL));
		goto done;
	}
	{
		static const uint8_t	ask[] = { 0x01 };
		static const uint8_t	bad[] = { 0x09 };
		uint8_t			reply[252];
		elk_request_t	request = { .unit = 1, .function_code = STATUS_CODE,
						    .data = ask, .data_len = sizeof(ask),
						    .reply = reply, .reply_cap = sizeof(reply) };

		if (elk_client_request(client, &request) != ELK_OK ||
		    request.reply_len != 2 ||
		    ((reply[0] << 8) | reply[1]) != 1234)
		{
			fprintf(stderr, "status: %s\n", elk_client_last_error(client));
			goto done;
		}
		printf("function code 0x%02X -> %d\n", STATUS_CODE, (reply[0] << 8) | reply[1]);

		request.data = bad;
		request.data_len = sizeof(bad);
		if (elk_client_request(client, &request) != ELK_ERR_EXCEPTION ||
		    elk_client_last_exception(client) != 3)
		{
			fprintf(stderr, "expected exception 3\n");
			goto done;
		}
		printf("bad request -> exception %u\n", elk_client_last_exception(client));
	}
	status_code = 0;

done:
	elk_client_close(client);
	if (running)
	{
		elk_endpoint_stop(endpoint);
		pthread_join(thread, NULL);
	}
	elk_endpoint_close(endpoint);
	elk_destroy(ctx);
	return status_code;
}

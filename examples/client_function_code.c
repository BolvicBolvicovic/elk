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
static void
status(void* user, elk_t* ctx, const char* device, const elk_call_t* call, elk_reply_t* reply)
{
	elk_value_t value = { 0 };

	(void)user;
	if (call->payload.modbus.size != 1 ||
	    call->payload.modbus.data[0] != 0x01)
	{
		reply->kind = ELK_REPLY_MODBUS_EXCEPTION;
		reply->modbus_exception = 3;
		return;
	}
	if (elk_device_read(ctx, device, "holding-0", &value) != ELK_OK)
	{
		reply->kind = ELK_REPLY_MODBUS_EXCEPTION;
		reply->modbus_exception = 4;
		return;
	}
	reply->data[0] = (uint8_t)((unsigned)value.value.as_u16 >> 8);
	reply->data[1] = (uint8_t)value.value.as_u16;
	reply->size     = 2;
}

/** @brief What the server thread runs: the context and the id of its endpoint. */
struct server
{
	elk_t*		ctx;
	const char*	endpoint;
};

static void*
serve(void* argument)
{
	struct server*	s = argument;

	(void)elk_run(s->ctx);
	return NULL;
}

int
main(void)
{
	elk_t*		ctx = NULL;
	elk_point_t		point   = { .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16, .value.as_u16 = 1234,
					     .name = "holding-0" };
	elk_endpoint_t	so      = { 0 };
	elk_client_options_t	co      = { 0 };
	struct server	server;
	elk_client_t*	client  = NULL;
	pthread_t		thread;
	bool			running = false;
	int			status_code = 1;

	/* Setup is one description: the device, its point, function and endpoint binding, and the
	 * endpoint. The device must list the endpoint's name to be served by it. */
	static const char* const	endpoints[] = { "demo-tcp" };
	const elk_function_t		functions[] = { { .name = "status", .id.modbus = STATUS_CODE, .fn = status } };
	const elk_device_t	devices[]   = { {
		.name = "meter", .ids = { ELK_MODBUS_UNIT(1) },
		.points = &point, .point_count = 1,
		.functions = functions, .function_count = 1,
		.endpoints = endpoints, .endpoint_count = 1,
	} };

	so.name = endpoints[0];
	so.link.tcp.port = co.link.tcp.port = free_port();
	if (elk_build(&(elk_options_t){ .devices = devices, .device_count = 1, .endpoints = &so, .endpoint_count = 1 }, &ctx) != ELK_OK)
	{
		fprintf(stderr, "build: %s\n", elk_last_error(NULL));
		return 1;
	}
	server  = (struct server){ ctx, so.name };
	running = pthread_create(&thread, NULL, serve, &server) == 0;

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
		elk_modbus_request_t	request = { .unit = 1, .payload.raw.function_code = STATUS_CODE,
						    .payload.raw.data = ask, .payload.raw.data_size = sizeof(ask),
						    .payload.raw.reply = reply, .payload.raw.reply_capacity = sizeof(reply) };

		if (elk_modbus_request(client, &request) != ELK_OK ||
		    request.payload.raw.reply_size != 2 ||
		    ((reply[0] << 8) | reply[1]) != 1234)
		{
			fprintf(stderr, "status: %s\n", elk_client_last_error(client));
			goto done;
		}
		printf("function code 0x%02X -> %d\n", STATUS_CODE, (reply[0] << 8) | reply[1]);

		request.payload.raw.data = bad;
		request.payload.raw.data_size = sizeof(bad);
		if (elk_modbus_request(client, &request) != ELK_ERR_MODBUS_EXCEPTION ||
		    elk_modbus_last_exception(client) != 3)
		{
			fprintf(stderr, "expected exception 3\n");
			goto done;
		}
		printf("bad request -> exception %u\n", elk_modbus_last_exception(client));
	}
	status_code = 0;

done:
	elk_client_close(client);
	if (running)
	{
		(void)elk_stop_endpoint(ctx, so.name);
		pthread_join(thread, NULL);
	}
	elk_remove_endpoint(ctx, so.name);
	elk_destroy(ctx);
	return status_code;
}

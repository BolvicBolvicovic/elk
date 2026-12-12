#ifndef TESTS_MQTT_BROKER_H
#define TESTS_MQTT_BROKER_H

#include "vlib/c_types.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>

/* A stub MQTT 3.1.1 broker on its own thread, for the tests of the publisher and of the client. It
 * serves one connection at a time: answers CONNECT with CONNACK, SUBSCRIBE (sending the retained
 * messages that match), UNSUBSCRIBE and PINGREQ, and records every PUBLISH it receives. Start it
 * from a zero-initialised struct, setting the knobs first. */

enum
{
	MQTT_BROKER_RECORDS_MAX  = 128,
	MQTT_BROKER_RETAINED_MAX = 16,
	MQTT_BROKER_TEXT_MAX     = 160,
};

typedef struct mqtt_broker_t mqtt_broker_t;

struct mqtt_broker_t
{
	int		fd;
	u16		port;
	pthread_t	thread;
	atomic_bool	stop;
	atomic_bool	connected;	/* a CONNECT arrived */
	atomic_uint	connects;	/* connections accepted so far */
	atomic_uint	records;	/* publishes recorded so far */
	atomic_uint	subscribes;
	atomic_uint	unsubscribes;
	atomic_int	conn_fd;	/* the connection being served, -1 when none */
	atomic_bool	drop;		/* close the connection at once */
	/* knobs, set before mqtt_broker_start() */
	bool		mute;		/* accept and read, never answer */
	u8		connack_code;	/* return code of the CONNACK */
	bool		refuse_subscribe;
	bool		drop_second_request;	/* closes the first connection when its second request arrives */
	const char*	want_user;	/* refuses (code 4) a CONNECT with other credentials */
	const char*	want_pass;
	/* what the broker was given and saw */
	char		retained_topic[MQTT_BROKER_RETAINED_MAX][MQTT_BROKER_TEXT_MAX];
	char		retained_payload[MQTT_BROKER_RETAINED_MAX][MQTT_BROKER_TEXT_MAX];
	u32		retained_count;
	char		topics[MQTT_BROKER_RECORDS_MAX][MQTT_BROKER_TEXT_MAX];
	char		payloads[MQTT_BROKER_RECORDS_MAX][MQTT_BROKER_TEXT_MAX];
	bool		retained[MQTT_BROKER_RECORDS_MAX];	/* the retain flag of each publish */
	char		client_id[MQTT_BROKER_TEXT_MAX];
	char		user[MQTT_BROKER_TEXT_MAX];	/* what the CONNECT carried */
	char		pass[MQTT_BROKER_TEXT_MAX];
};

bool	mqtt_broker_start(mqtt_broker_t* b);
/* DEFER callback: stops the thread and closes the listener. Safe to call twice. */
void	mqtt_broker_stop(void* arg);
/* Publishes to the connected client, as a broker does when another client publishes. */
void	mqtt_broker_push(mqtt_broker_t* b, const char* topic, const char* payload);
/* Keeps a message that a later SUBSCRIBE matching its topic receives at once. */
void	mqtt_broker_retain(mqtt_broker_t* b, const char* topic, const char* payload);

#endif

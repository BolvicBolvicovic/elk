/**
 * @file
 * @brief The result of one poll iteration inside the library (transports, endpoints, the context).
 */
#ifndef STEP_H
#define STEP_H

typedef enum step_t step_t;

/** @brief Result of one poll iteration; elk_step() reports it as an elk_result_t. */
enum step_t
{
	STEP_CONTINUE = 0,	/**< keep stepping */
	STEP_DONE     = 1,	/**< stopped, or the byte-stream peer went away */
	STEP_ERROR    = 2,	/**< poll failed */
};

#endif

/**
 * @file
 * @brief Reader for (remote "NAME" ...) forms.
 */
#ifndef CONFIG_REMOTE_H
#define CONFIG_REMOTE_H

#include "config/config.h"
#include "config/form.h"

/**
 * @brief Reads one (remote ...) form into config->remotes and registers its name in ctx.
 *
 * Reports errors through ctx->err. The remote's index for actions is ctx->remote_count before the call.
 */
bool	config_remote_parse(form_ctx_t* ctx, s7_pointer form, config_t* config);

#endif

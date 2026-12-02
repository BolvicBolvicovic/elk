/**
 * @file
 * @brief C entry points of the WebAssembly sandbox.
 *
 * A page cannot pass structured C arguments, so this is a thin, flat surface over the public API
 * plus the virtual network: create a context, load Scheme config text, start the config's
 * servers, step the context, and open page-side sockets that talk to those servers. Everything
 * here is exported to JavaScript by the `make wasm` target; the page keeps the handles as opaque
 * pointers. The buffer is a single scratch area for text in and bytes out, because every call is
 * synchronous in the wasm instance.
 */
#ifndef WASM_SANDBOX_H
#define WASM_SANDBOX_H

#include "mogbus.h"

#endif

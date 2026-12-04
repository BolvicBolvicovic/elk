#!/bin/sh
# Installs the pinned Emscripten SDK into DIR (default: $RUNNER_TEMP/emsdk) for `make wasm` and
# `make playground`, and adds emcc to $GITHUB_PATH when it is set. Used by CI; locally, any recent
# emcc on PATH works.
set -eu

EMSDK_COMMIT=35659964bc2762fffec0d257997fb61475f765b7	# tag 6.0.13
EMSDK_VERSION=6.0.13
dir=${1:-${RUNNER_TEMP:-/tmp}/emsdk}

git clone --quiet https://github.com/emscripten-core/emsdk.git "$dir"
git -C "$dir" checkout --quiet "$EMSDK_COMMIT"
"$dir/emsdk" install "$EMSDK_VERSION"
"$dir/emsdk" activate "$EMSDK_VERSION"	# writes the .emscripten config emcc reads
if [ -n "${GITHUB_PATH:-}" ]; then
	echo "$dir/upstream/emscripten" >> "$GITHUB_PATH"
fi

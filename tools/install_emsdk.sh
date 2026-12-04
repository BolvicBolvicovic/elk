#!/bin/sh
# Installs the pinned Emscripten SDK into DIR (default: $RUNNER_TEMP/emsdk) for `make wasm` and
# `make playground`, and adds emcc to $GITHUB_PATH when it is set. Used by CI; locally, any recent
# emcc on PATH works.
set -eu

EMSDK_COMMIT=0939a8fc46e98816b0b62ec69568f59791d7f1a6
EMSDK_VERSION=5.0.3	# the Emscripten of the Pyodide in website/playground/js/python.js: the
			# Python side module (libmogbus.so) must be built with the same one
dir=${1:-${RUNNER_TEMP:-/tmp}/emsdk}

git clone --quiet https://github.com/emscripten-core/emsdk.git "$dir"
git -C "$dir" checkout --quiet "$EMSDK_COMMIT"
"$dir/emsdk" install "$EMSDK_VERSION"
"$dir/emsdk" activate "$EMSDK_VERSION"	# writes the .emscripten config emcc reads
if [ -n "${GITHUB_PATH:-}" ]; then
	echo "$dir/upstream/emscripten" >> "$GITHUB_PATH"
fi

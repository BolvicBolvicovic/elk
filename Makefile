ifeq ($(wildcard vlib/arena.h),)
$(error vlib submodule missing: run git submodule update --init)
endif

# elk build. Modeled on the Makefile vlib/gen_makefile.py generates, but the
# source tree has sub-folders (one per module), so sources are found recursively.

# OS layer: src/os/os_*_<PLATFORM>.c are the only per-platform sources. PLATFORM=win32 cross-compiles
# a native Windows build with MinGW-w64 (CROSS is the toolchain prefix); see docs/user/windows/windows-route.md.
PLATFORM    ?= posix
HOST_OS     := $(shell uname -s)
PYTHON      ?= python3
ifeq ($(PLATFORM),posix)
EXE         =
OTHER_PLATFORM_SRCS = $(SRC_DIR)/os/%_win32.c $(SRC_DIR)/os/%_wasm.c $(SRC_DIR)/wasm/%
else ifeq ($(PLATFORM),win32)
CROSS       ?= x86_64-w64-mingw32-
EXE         = .exe
OTHER_PLATFORM_SRCS = $(SRC_DIR)/os/%_posix.c $(SRC_DIR)/os/%_wasm.c $(SRC_DIR)/wasm/%
ifeq ($(origin AR),default)
AR          = $(CROSS)ar
endif
else
$(error PLATFORM must be posix or win32 (got '$(PLATFORM)'))
endif

BIN         = elk$(EXE)
TESTS       = elk-tests$(EXE)
ASAN_BIN    = elk-asan
ASAN_TESTS  = elk-asan-tests
ifeq ($(PLATFORM),win32)
LIB_STATIC  = libelk.win32.a
LIB_SHARED  = elk.dll
LIB_IMPORT  = libelk.dll.a
else ifeq ($(HOST_OS),Darwin)
LIB_STATIC  = libelk.a
LIB_SHARED  = libelk.dylib
else
LIB_STATIC  = libelk.a
LIB_SHARED  = libelk.so
endif
# How a binary linked against ./$(LIB_SHARED) finds it at run time (examples/ and examples/tutorial/).
ifeq ($(HOST_OS),Darwin)
RPATH_UP    = -Wl,-rpath,@loader_path/..
RPATH_UP2   = -Wl,-rpath,@loader_path/../..
else
RPATH_UP    = -Wl,-rpath,'$$ORIGIN/..'
RPATH_UP2   = -Wl,-rpath,'$$ORIGIN/../..'
endif
EXAMPLE_SRC = examples/embed_tcp.c
EXAMPLE_SO  = examples/embed_tcp_shared
EXAMPLE_A   = examples/embed_tcp_static
CLIENT_SRC  = examples/client_function_code.c
CLIENT_SO   = examples/client_function_code_shared
CLIENT_A    = examples/client_function_code_static
TUTORIAL_SRC = examples/tutorial/pump_station.c
TUTORIAL_SO  = examples/tutorial/pump_station_shared
TUTORIAL_A   = examples/tutorial/pump_station_static
# The tutorial program also loads a profile when the build has the config loader.
TUTORIAL_ARGS = --self-test $(if $(filter 1,$(WITH_CONFIG)),--unit 10 --config profiles/two-devices.scm)

# Prefer clang, fall back to gcc then cc. ccache and mold are independent
# speed-ups, each used only when installed.
# GNU make predefines CC with origin 'default'. Replace only that built-in value:
# an explicit CC from the environment or command line must still win.
ifeq ($(origin CC),default)
ifeq ($(PLATFORM),win32)
DEFAULT_CC  := $(CROSS)gcc
else
DEFAULT_CC  := $(shell if command -v clang >/dev/null 2>&1; then echo clang; \
                       elif command -v gcc >/dev/null 2>&1; then echo gcc; \
                       else echo cc; fi)
endif
CCACHE      := $(shell command -v ccache >/dev/null 2>&1 && echo ccache)
CC          := $(if $(CCACHE),$(CCACHE) $(DEFAULT_CC),$(DEFAULT_CC))
endif

# BUILD=dev skips optimization and _FORTIFY_SOURCE (which warns without -O) and
# uses separate objects, so switching back and forth never rebuilds blindly.
BUILD       ?= prod

# `dev` selects dev mode for the whole invocation; nested makes (asan, commands)
# must inherit it too. Without this, the parent make would rebuild the forwarded
# goals in prod mode after the sub-make.
ifneq ($(filter dev,$(MAKECMDGOALS)),)
override BUILD := dev
endif
export BUILD

ifeq ($(BUILD),dev)
DEV_OBJ_TAG   = .dev
OPT_FLAGS     = -O0 -g
FORTIFY_FLAGS =
else ifeq ($(BUILD),prod)
DEV_OBJ_TAG   =
OPT_FLAGS     = -O2 -g
FORTIFY_FLAGS = -D_FORTIFY_SOURCE=2
else
$(error BUILD must be dev or prod (got '$(BUILD)'))
endif

# Windows has no PIC (code is position independent by relocation) and exports through dllexport.
# MinGW's printf format attribute means the old MSVCRT dialect (no %zu) even with the C99 stdio
# switched on, so format checking stays with the Linux build (-Wno-format after -Wformat=2).
ifeq ($(PLATFORM),win32)
PIC_FLAGS   = -DELK_BUILD -D__USE_MINGW_ANSI_STDIO=1 -Wno-format -Wno-format-extra-args
else
PIC_FLAGS   = -fPIC
endif
CFLAGS      ?= -std=gnu11 $(OPT_FLAGS) -Werror -Wextra -Wall -Wformat=2 -Wshadow $(FORTIFY_FLAGS) -fstack-protector-strong $(PIC_FLAGS) -fvisibility=hidden
# -fPIC (not -fPIE) so the same objects serve the executables, libelk.a and
# libelk.so; PIC code is valid in a PIE and costs next to nothing on x86-64.
# -fvisibility=hidden leaves only the ELK_API symbols exported from the .so.
# Hardening applies to every link, even when LDFLAGS is overridden; skip flags
# the user already supplied so overrides stay free of duplicates.
ifeq ($(PLATFORM),win32)
# ASLR (dynamicbase, high-entropy-va) and DEP (nxcompat); static so the .exe needs no MinGW DLLs; no PE timestamp, so builds are reproducible.
HARDEN_LDFLAGS = -static -Wl,--dynamicbase,--nxcompat,--high-entropy-va,--no-insert-timestamp
else ifeq ($(HOST_OS),Darwin)
# Apple clang links PIE executables by default (-pie is flagged unused) and has no -z relro/now (on by default).
HARDEN_LDFLAGS =
else ifneq ($(filter FreeBSD DragonFly OpenBSD NetBSD,$(HOST_OS)),)
# libc does not carry the pthread functions there (libthr does): the tests and examples create threads.
HARDEN_LDFLAGS = -pie -Wl,-z,relro,-z,now -pthread
else
HARDEN_LDFLAGS = -pie -Wl,-z,relro,-z,now
endif
# Probe the chosen compiler (including a ccache prefix) before adding mold; old
# gcc versions reject -fuse-ld=mold. An explicit LDFLAGS skips the probe entirely.
ifeq ($(origin LDFLAGS),undefined)
ifeq ($(PLATFORM),posix)
MOLD_LDFLAGS := $(shell if command -v mold >/dev/null 2>&1 && \
                            printf 'int main(void){return 0;}\n' | $(CC) -x c - -fuse-ld=mold -o /dev/null >/dev/null 2>&1; then \
                        echo -fuse-ld=mold; \
                 fi)
endif
LDFLAGS     ?= $(MOLD_LDFLAGS)
endif
LINK_FLAGS   = $(LDFLAGS) $(filter-out $(LDFLAGS),$(HARDEN_LDFLAGS))
DEPFLAGS    = -MMD -MP
# Reproducible output: strip the build directory from debug info and __FILE__
# (compile commands run from $(CURDIR) with relative paths). Nothing may embed
# __DATE__/__TIME__ or the clock; archives are written deterministically (rcsD).
REPRO_FLAGS = -ffile-prefix-map=$(CURDIR)=.
# Source revision shown by `elk --version`; only main.c sees it, only when
# building from a git checkout. GIT_REVISION= (empty) disables it.
GIT_REVISION ?= $(shell git describe --always --dirty 2>/dev/null)
REV_STAMP   = .revision
INC         = -I. -Isrc -Iinclude
# A Windows build asks the cross toolchain's pkg-config (MSYS2 has CROSS= and plain pkg-config), so
# WITH_TLS=auto never picks the host's OpenSSL; it links -static, so it needs the static library list.
ifeq ($(PLATFORM),win32)
PKG_CONFIG  ?= $(CROSS)pkg-config
PKG_STATIC  = --static
else
PKG_CONFIG  ?= pkg-config
PKG_STATIC  =
endif

# WITH_TLS=auto (default) enables TLS only when OpenSSL development files are
# available. WITH_TLS=1 is an explicit request and fails early otherwise;
# WITH_TLS=0 never invokes pkg-config or passes OpenSSL flags to the compiler.
WITH_TLS ?= auto
ifneq ($(WITH_TLS),0)
OPENSSL_AVAILABLE := $(shell $(PKG_CONFIG) --exists openssl 2>/dev/null && echo 1 || echo 0)
ifeq ($(WITH_TLS),auto)
override WITH_TLS := $(OPENSSL_AVAILABLE)
else ifeq ($(WITH_TLS),1)
ifeq ($(OPENSSL_AVAILABLE),0)
$(error WITH_TLS=1 requires pkg-config and OpenSSL development files ($(PKG_CONFIG) --exists openssl failed))
endif
else
$(error WITH_TLS must be auto, 0 or 1 (got '$(WITH_TLS)'))
endif
endif

# WITH_CONFIG=0 leaves out the Scheme config loader and vendored s7: the libraries
# then serve only devices built in code, and there is no elk binary (it needs a
# config), so `all` builds the libraries instead.
WITH_CONFIG ?= 1
ifneq ($(filter-out 0 1,$(WITH_CONFIG)),)
$(error WITH_CONFIG must be 0 or 1 (got '$(WITH_CONFIG)'))
endif

TLS_CFLAGS  = -DWITH_TLS=$(WITH_TLS) -DWITH_CONFIG=$(WITH_CONFIG)
LIBS        = -lm
PC_PRIVATE_LIBS = -lm
ifeq ($(PLATFORM),win32)
LIBS        += -lws2_32
else ifneq ($(filter FreeBSD DragonFly OpenBSD NetBSD,$(HOST_OS)),)
LIBS        += -lutil
PC_PRIVATE_LIBS += -lutil
endif
ifeq ($(WITH_TLS),1)
OPENSSL_CFLAGS := $(shell $(PKG_CONFIG) --cflags openssl)
OPENSSL_LIBS   := $(shell $(PKG_CONFIG) $(PKG_STATIC) --libs openssl)
TLS_CFLAGS     += $(OPENSSL_CFLAGS)
LIBS           += $(OPENSSL_LIBS)
endif

# Keep no-TLS objects separate so switching WITH_TLS without cleaning cannot
# reuse objects compiled with the other TLS setting.
TLS_OBJ_TAG =
ifeq ($(WITH_TLS),0)
TLS_OBJ_TAG = .notls
endif

CONFIG_OBJ_TAG =
ifeq ($(WITH_CONFIG),0)
CONFIG_OBJ_TAG = .nocfg
endif

PLAT_OBJ_TAG =
ifeq ($(PLATFORM),win32)
PLAT_OBJ_TAG = .win32
endif

# SAN=1 and BUILD=dev build separate objects and link their runtimes/flags.
SAN ?= 0

ifeq ($(SAN),1)
OBJEXT      = $(DEV_OBJ_TAG)$(TLS_OBJ_TAG)$(CONFIG_OBJ_TAG)$(PLAT_OBJ_TAG).asan.o
BIN         = $(ASAN_BIN)
TESTS       = $(ASAN_TESTS)
SAN_FLAGS   = -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=undefined,float-cast-overflow -fno-omit-frame-pointer
else
OBJEXT      = $(DEV_OBJ_TAG)$(TLS_OBJ_TAG)$(CONFIG_OBJ_TAG)$(PLAT_OBJ_TAG).o
SAN_FLAGS   =
endif

SRC_DIR     = src
TREE_SRCS   = $(filter-out $(OTHER_PLATFORM_SRCS),$(shell find $(SRC_DIR) -name '*.c' ! -name main.c | LC_ALL=C sort))
MAIN        = $(SRC_DIR)/main.c
ifeq ($(WITH_TLS),1)
SRCS        = $(filter-out $(SRC_DIR)/net/net_tls_stub.c,$(TREE_SRCS))
else
SRCS        = $(filter-out $(SRC_DIR)/net/net_tls.c,$(TREE_SRCS))
endif
MAIN_OBJ    = $(MAIN:.c=$(OBJEXT))
OBJS        = $(SRCS:.c=$(OBJEXT)) $(MAIN_OBJ)

# s7 is third-party code: built with its own relaxed flags, without sanitizers.
# UBSan reports a misaligned load in its local_strncmp (third_party/s7/s7.c).
# It only parses config at startup, so -O0 avoids paying most of the build cost.
S7_OBJ      = third_party/s7/s7$(OBJEXT)
S7_FLAGS    = -std=gnu11 -O0 -w -fstack-protector-strong -fPIC -fvisibility=hidden -DWITH_SYSTEM_EXTRAS=0 -DWITH_C_LOADER=0 $(REPRO_FLAGS)

# Without config there is no binary, no s7 and nothing that loads a config file.
ifeq ($(WITH_CONFIG),0)
SRCS        := $(filter-out $(SRC_DIR)/config/%,$(SRCS))
CFG_S7_OBJ  =
else
CFG_S7_OBJ  = $(S7_OBJ)
endif

TEST_MAIN   = vlib/vtest.c
ALL_TEST_SRCS = $(sort $(wildcard tests/*.c tests/tests_utils/*.c))
TEST_SRCS   = $(ALL_TEST_SRCS)
ifneq ($(WITH_TLS),1)
TEST_SRCS   := $(filter-out tests/tests_utils/tls_client.c tests/tests_utils/tls_proxy.c,$(TEST_SRCS))
endif
# These tests start the real binary or call config_load; the others run unchanged.
ifeq ($(WITH_CONFIG),0)
TEST_SRCS   := $(filter-out tests/actions.c tests/config.c tests/remote.c tests/mqtt.c tests/ascii_cli.c tests/decode_cli.c tests/rtu_cli.c tests/tui_cli.c tests/multi_endpoint_cli.c tests/mqtt_serve_cli.c tests/host_name_cli.c tests/tcp_server.c \
                            tests/machine_e2e.c tests/ascii_tcp_server.c tests/rtu_tcp_server.c tests/tcp_family_server.c \
                            tests/udp_server.c tests/udp_modes.c tests/%_udp_server.c tests/tests_utils/test_config.c,$(TEST_SRCS))
endif
# These need a PTY or termios (no PTY exists on Windows); everything else builds for Windows through
# tests/tests_utils/test_support_win32.c and the POSIX name shims in tests/tests_utils/compat/ (docs/dev/architecture.md).
TESTS_POSIX_ONLY = tests/remote.c tests/ascii_cli.c tests/rtu_cli.c tests/rtu_server.c tests/serial.c tests/serial_rs485.c
ifeq ($(PLATFORM),win32)
TEST_SRCS   := $(filter-out $(TESTS_POSIX_ONLY),$(TEST_SRCS))
endif
# vtest.c defines the arena implementation itself, so the project's is left out.
TEST_OBJS   = $(filter-out $(SRC_DIR)/util/arena_impl$(OBJEXT) $(SRC_DIR)/util/swissmap_impl$(OBJEXT),$(SRCS:.c=$(OBJEXT))) $(TEST_MAIN:.c=$(OBJEXT)) $(TEST_SRCS:.c=$(OBJEXT))

# Everything but main.c, plus s7 so the library is self-contained.
LIB_OBJS    = $(SRCS:.c=$(OBJEXT)) $(CFG_S7_OBJ)

# The binary is main.o linked against a static library of the same build variant
# (libelk.dev.a, libelk.notls.asan.a, ...). The prod variant is LIB_STATIC itself.
LIB_VARIANT = libelk$(OBJEXT:.o=.a)

# Relink when switching BUILD, WITH_TLS or WITH_CONFIG even though the output
# names stay the same (objects of every variant may already be up to date).
BUILD_STAMP = .build-mode

# -MMD writes a .d file next to every object; -MP adds dummy rules so renaming a
# header does not break the build. Including them makes header edits trigger rebuilds.
DEPS        = $(foreach obj,$(OBJS) $(TEST_OBJS) $(S7_OBJ),$(basename $(obj)).d)
# Include every object variant so clean always removes the other configurations.
ALL_SRCS    = $(TREE_SRCS) $(MAIN) $(TEST_MAIN) $(ALL_TEST_SRCS) third_party/s7/s7.c
ALL_OBJ_SUFFIXES = $(foreach d,.- .dev,$(foreach t,.- .notls,$(foreach c,.- .nocfg,$(foreach p,.- .win32,$(foreach a,.o .asan.o,$(subst .-,,$d)$(subst .-,,$t)$(subst .-,,$c)$(subst .-,,$p)$a)))))
ALL_OBJS    = $(foreach suffix,$(ALL_OBJ_SUFFIXES),$(ALL_SRCS:.c=$(suffix)))
ALL_DEPS    = $(ALL_OBJS:.o=.d)
ALL_LIBS    = $(foreach suffix,$(ALL_OBJ_SUFFIXES),libelk$(suffix:.o=.a))

# `all` builds only the binary; `make lib` adds libelk.a and libelk.so.
# Without config there is no binary, so `all` builds the libraries.
ifeq ($(WITH_CONFIG),1)
PROGRAMS    = $(BIN)
all: $(BIN)
else
PROGRAMS    =
all: lib
endif

lib: $(LIB_STATIC) $(LIB_SHARED)

# Python package (python/): `python` copies the shared library next to the sources so that
# `pip install ./python` ships it; `python-tests` runs the unittest suite against it.
python: $(LIB_SHARED)
	cp $(LIB_SHARED) python/elk/$(LIB_SHARED)

# layout.c prints the C struct layouts that the ctypes classes must match (test_layout).
python-tests: $(LIB_SHARED)
	mkdir -p build
	$(CC) -Iinclude python/tests/layout.c -o build/py_layout
	build/py_layout > build/py_layout.txt
	ELK_LIB=$(CURDIR)/$(LIB_SHARED) ELK_LAYOUT=$(CURDIR)/build/py_layout.txt PYTHONPATH=python $(PYTHON) -m unittest discover -s python/tests

# embed.py, pump_station.py and the unittest tests need only the library; test_device.py, test_station.py
# and conftest.py need pytest and are not run here.
python-examples: $(LIB_SHARED)
	ELK_LIB=$(CURDIR)/$(LIB_SHARED) PYTHONPATH=python $(PYTHON) examples/python/embed.py
	ELK_LIB=$(CURDIR)/$(LIB_SHARED) PYTHONPATH=python $(PYTHON) examples/python/asyncio_endpoint.py
	ELK_LIB=$(CURDIR)/$(LIB_SHARED) PYTHONPATH=python $(PYTHON) examples/python/pump_station.py
	ELK_LIB=$(CURDIR)/$(LIB_SHARED) PYTHONPATH=python $(PYTHON) -m unittest discover -s examples/python -p test_pump_station.py

# Fast local build: make -j$(nproc) dev [tests|clean|...]. With no other goal,
# `dev` builds the default binary; with extra goals it is just a mode switch.
ifeq ($(filter-out dev,$(MAKECMDGOALS)),)
dev: all
else
dev:
	@:
endif

ifeq ($(WITH_CONFIG),1)
$(BIN): $(BUILD_STAMP) $(MAIN_OBJ) $(LIB_VARIANT)
	$(CC) $(CFLAGS) $(SAN_FLAGS) $(LINK_FLAGS) $(filter-out $(BUILD_STAMP),$^) -o $@ $(LIBS)
endif

# `make tests` runs the scopes selected by WHAT (comma-separated: c, python, docs, webui, wasm, all, auto;
# tools/changes.sh explains its choice on stderr). auto picks scopes from the changed files;
# when CI is set the default is c. SUITES (comma-separated vtest suite names, empty = all) limits
# the c scope.
ifdef CI
WHAT ?= c
else
WHAT ?= auto
endif
SUITES ?=
ifneq ($(filter tests,$(MAKECMDGOALS)),)
# No .SHELLSTATUS: the make 3.81 that macOS ships lacks it.
TEST_SCOPES := $(shell ./tools/changes.sh scope '$(WHAT)' || echo invalid)
ifneq ($(filter invalid,$(TEST_SCOPES)),)
$(error invalid WHAT)
endif
endif
tests: $(addprefix tests-,$(TEST_SCOPES))
tests-python: python-tests python-examples $(PROGRAMS)
tests-docs: docs $(PROGRAMS)
	./tools/check_docs.sh examples ./$(BIN)
# The shared web UI modules (src/webui/js/) in Node, through a DOM stub (tests/webui/harness.mjs).
tests-webui:
	@if command -v node >/dev/null 2>&1; then node tests/webui/webui.mjs; \
	else echo "tests: webui skipped (node not found; see docs/dev/webui.md)"; fi
tests-wasm:
	@if command -v $(WASM_CC) >/dev/null 2>&1; then $(MAKE) wasm-test; \
	else echo "tests: wasm skipped ($(WASM_CC) not found; see docs/dev/wasm.md)"; fi

# Windows tests run under Wine; the toolchain shims and the nm export check are Linux-only.
ifeq ($(PLATFORM),win32)
WINE        ?= wine
tests-c: $(TESTS) $(PROGRAMS)
	WINEDEBUG=-all RUN_TESTS_WRAPPER='$(WINE)' RUN_TESTS_SUITES='$(SUITES)' ELK_BIN=./$(BIN) ./tools/run_tests.sh ./$(TESTS)
lib-check:
	@echo "lib-check: skipped for PLATFORM=win32 (nm -D export check is Linux-only)"
else
tests-c: $(TESTS) $(PROGRAMS) lib-check
ifeq ($(WITH_CONFIG),1)
	MAKE='$(MAKE)' ./tools/check_toolchain.sh
endif
	RUN_TESTS_SUITES='$(SUITES)' ./tools/run_tests.sh ./$(TESTS)
endif

# Apple's ar has no D flag; ZERO_AR_DATE=1 zeroes the member timestamps instead.
ifeq ($(HOST_OS),Darwin)
AR_DETERMINISTIC = ZERO_AR_DATE=1 $(AR) rcs
else
AR_DETERMINISTIC = $(AR) rcsD
endif

# ar only adds members, so start from scratch to drop objects of another build mode.
$(LIB_VARIANT): $(BUILD_STAMP) $(LIB_OBJS)
	$(RM) $@
	$(AR_DETERMINISTIC) $@ $(filter-out $(BUILD_STAMP),$^)

# The user-facing archive is the current variant (the same file in a prod build).
ifneq ($(LIB_VARIANT),$(LIB_STATIC))
$(LIB_STATIC): $(BUILD_STAMP) $(LIB_VARIANT)
	cp $(LIB_VARIANT) $@
endif

# -pie is for executables only; relro/now stay.
ifeq ($(PLATFORM),win32)
# elk.dll plus its import library; libgcc and OpenSSL are linked statically so the DLL needs nothing
# from MinGW.
$(LIB_SHARED): $(BUILD_STAMP) $(LIB_OBJS)
	$(CC) $(CFLAGS) $(REPRO_FLAGS) -shared -static -Wl,--out-implib,$(LIB_IMPORT) $(LDFLAGS) -Wl,--dynamicbase,--nxcompat,--high-entropy-va,--no-insert-timestamp $(filter-out $(BUILD_STAMP),$^) -o $@ $(LIBS)
else ifeq ($(HOST_OS),Darwin)
# Mach-O: install_name @rpath makes the dylib relocatable; there is no soname and no relro/now flag.
$(LIB_SHARED): $(BUILD_STAMP) $(LIB_OBJS)
	$(CC) $(CFLAGS) $(REPRO_FLAGS) -dynamiclib -install_name @rpath/$@ $(filter-out -pie,$(LDFLAGS)) $(filter-out $(BUILD_STAMP),$^) -o $@ $(LIBS)
else
$(LIB_SHARED): $(BUILD_STAMP) $(LIB_OBJS)
	$(CC) $(CFLAGS) $(REPRO_FLAGS) -shared -Wl,-soname,$@ $(filter-out -pie,$(LDFLAGS)) -Wl,-z,relro,-z,now $(filter-out $(BUILD_STAMP),$^) -o $@ $(LIBS)
endif

# The example sees only include/elk.h, which proves the public header and the
# exported symbols are enough. The shared library is found through an $ORIGIN (macOS: @loader_path) rpath.
$(EXAMPLE_SO): $(EXAMPLE_SRC) include/elk.h include/elk_client.h include/elk_protocols/modbus.h include/elk_protocols/mqtt.h $(LIB_SHARED)
	$(CC) $(CFLAGS) -Iinclude $< ./$(LIB_SHARED) $(LINK_FLAGS) $(RPATH_UP) -o $@

$(EXAMPLE_A): $(EXAMPLE_SRC) include/elk.h include/elk_client.h include/elk_protocols/modbus.h include/elk_protocols/mqtt.h $(LIB_STATIC)
	$(CC) $(CFLAGS) -Iinclude $< $(LIB_STATIC) $(LINK_FLAGS) -o $@ $(LIBS)

# Builds the libraries, requires the .so to export only elk_* symbols, and runs
# the example against both.
# Exported symbols of the shared library (Mach-O names carry a leading underscore).
ifeq ($(HOST_OS),Darwin)
NM_EXPORTS  = nm -gU
else
NM_EXPORTS  = nm -D --defined-only
endif
ifeq ($(PLATFORM),posix)
$(CLIENT_SO): $(CLIENT_SRC) include/elk.h include/elk_client.h include/elk_protocols/modbus.h include/elk_protocols/mqtt.h $(LIB_SHARED)
	$(CC) $(CFLAGS) -Iinclude $< ./$(LIB_SHARED) $(LINK_FLAGS) $(RPATH_UP) -o $@

$(CLIENT_A): $(CLIENT_SRC) include/elk.h include/elk_client.h include/elk_protocols/modbus.h include/elk_protocols/mqtt.h $(LIB_STATIC)
	$(CC) $(CFLAGS) -Iinclude $< $(LIB_STATIC) $(LINK_FLAGS) -o $@ $(LIBS)

$(TUTORIAL_SO): $(TUTORIAL_SRC) include/elk.h include/elk_client.h include/elk_protocols/modbus.h include/elk_protocols/mqtt.h $(LIB_SHARED)
	$(CC) $(CFLAGS) -Iinclude $< ./$(LIB_SHARED) $(LINK_FLAGS) $(RPATH_UP2) -o $@

$(TUTORIAL_A): $(TUTORIAL_SRC) include/elk.h include/elk_client.h include/elk_protocols/modbus.h include/elk_protocols/mqtt.h $(LIB_STATIC)
	$(CC) $(CFLAGS) -Iinclude $< $(LIB_STATIC) $(LINK_FLAGS) -o $@ $(LIBS)

lib-check: $(EXAMPLE_SO) $(EXAMPLE_A) $(CLIENT_SO) $(CLIENT_A) $(TUTORIAL_SO) $(TUTORIAL_A) $(PROGRAMS)
	@bad=$$($(NM_EXPORTS) $(LIB_SHARED) | awk '{print $$3}' | sed 's/^_elk_/elk_/' | \
		grep -vE '^(elk_|_init$$|_fini$$|_edata$$|_end$$|__bss_start$$)' || true); \
	if [ -n "$$bad" ]; then echo "$(LIB_SHARED) exports non-API symbols:" $$bad >&2; exit 1; fi; \
	$(NM_EXPORTS) $(LIB_SHARED) | grep -qE ' _?elk_create$$' || { echo "$(LIB_SHARED) lacks elk_create" >&2; exit 1; }
	./$(EXAMPLE_SO)
	./$(EXAMPLE_A)
	./$(CLIENT_SO)
	./$(CLIENT_A)
	./$(TUTORIAL_SO) $(TUTORIAL_ARGS) > /dev/null
	./$(TUTORIAL_A) $(TUTORIAL_ARGS) > /dev/null
	MAKE='$(MAKE)' CC='$(CC)' ./tools/check_install.sh
endif

$(TESTS): $(BUILD_STAMP) $(TEST_OBJS) $(CFG_S7_OBJ)
	$(CC) $(CFLAGS) $(SAN_FLAGS) $(LINK_FLAGS) $(filter-out $(BUILD_STAMP),$^) -o $@ $(LIBS)

# The web page: tools/webui_bundle.sh merges src/webui (index.html with its stylesheet, scripts and
# fragments) into one minified page, which becomes a C array, all with POSIX tools only (sh, awk,
# od): the same bytes on every host, no paths or timestamps. It is included by src/webui/webui.c and
# removed by `make clean`.
WEBUI_DATA  = src/webui/page_data.h
WEBUI_SRCS  = $(sort $(wildcard src/webui/*.html src/webui/*.css src/webui/js/*.js))
$(WEBUI_DATA): tools/webui_bundle.sh $(WEBUI_SRCS)
	sh tools/webui_bundle.sh src/webui/index.html > $@.page
	od -An -v -tu1 $@.page | awk 'BEGIN { print "/** @file\n * @brief Generated from src/webui by tools/webui_bundle.sh and the Makefile: the web page bytes. */"; print "static const unsigned char webui_index_html[] = {" } \
		{ for (i = 1; i <= NF; i++) { printf "%s,", $$i; if (++n % 20 == 0) printf "\n" } } \
		END { print "\n};" }' > $@.tmp
	rm -f $@.page
	mv $@.tmp $@

src/webui/webui$(OBJEXT): $(WEBUI_DATA)

$(S7_OBJ): third_party/s7/s7.c third_party/s7/s7.h
	$(CC) $(S7_FLAGS) $(DEPFLAGS) -c $< -o $@

$(BUILD_STAMP): FORCE
	@printf '%s\n' '$(BUILD) tls=$(WITH_TLS) config=$(WITH_CONFIG) platform=$(PLATFORM)' | cmp -s - $@ 2>/dev/null || \
		printf '%s\n' '$(BUILD) tls=$(WITH_TLS) config=$(WITH_CONFIG) platform=$(PLATFORM)' > $@

$(MAIN_OBJ): $(REV_STAMP)
$(MAIN_OBJ): REV_FLAGS = $(if $(GIT_REVISION),-DELK_GIT_REVISION='"$(GIT_REVISION)"')

$(REV_STAMP): FORCE
	@printf '%s\n' '$(GIT_REVISION)' | cmp -s - $@ 2>/dev/null || printf '%s\n' '$(GIT_REVISION)' > $@

ifeq ($(PLATFORM),win32)
TEST_INC    = -Itests/tests_utils/compat -include tests/tests_utils/test_os.h
else ifneq ($(filter Darwin FreeBSD,$(HOST_OS)),)
TEST_INC    = -include tests/tests_utils/test_os.h
endif
tests/%$(OBJEXT): tests/%.c
	$(CC) $(CFLAGS) $(SAN_FLAGS) $(TLS_CFLAGS) $(DEPFLAGS) -Wno-unused-function $(INC) $(TEST_INC) -Ivlib -c $< -o $@

# vtest.c relies on a newer gcc default for bool/true/false; force-include it so vlib stays untouched.
vlib/vtest$(OBJEXT): vlib/vtest.c
	$(CC) -std=gnu11 $(OPT_FLAGS) -fPIC $(SAN_FLAGS) $(TLS_CFLAGS) -include stdbool.h -Wno-unused-function $(DEPFLAGS) -Ivlib -c $< -o $@

%$(OBJEXT): %.c
	$(CC) $(CFLAGS) $(REPRO_FLAGS) $(REV_FLAGS) $(SAN_FLAGS) $(TLS_CFLAGS) $(DEPFLAGS) $(INC) -c $< -o $@

# Leak detection is off: the config tests intentionally keep arenas alive because
# the parsed config points into them. UBSan failures abort (-fno-sanitize-recover).
asan:
	$(MAKE) SAN=1 $(if $(PROGRAMS),$(ASAN_BIN)) $(ASAN_TESTS)
	ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1 ELK_BIN=./$(ASAN_BIN) ./tools/run_tests.sh ./$(ASAN_TESTS)

# Release tarball: the prod build plus headers, docs and profiles, packed with sorted
# names, owner 0, a fixed mtime and gzip -n so the same commit gives the same bytes.
# SOURCE_DATE_EPOCH (default: the commit time) fixes mtimes and the SBOM timestamp.
VERSION     = $(shell awk '/^\#define ELK_VERSION_(MAJOR|MINOR|PATCH)/ { v = v (v ? "." : "") $$3 } END { print v }' include/elk.h)
ARCH        = $(shell uname -m)
DIST_NAME   = elk-$(VERSION)-linux-$(ARCH)
DIST_DIR    = dist

# `make install` puts the binary, both libraries, the header, a pkg-config file, the profiles and
# the user docs under $(DESTDIR)$(PREFIX); `make uninstall` removes them again. The shared library
# keeps the plain name libelk.so (macOS: libelk.dylib, install_name @rpath/libelk.dylib); pre-1.0 there is no ABI version to put in a soname yet.
# elk.pc is written here, not built: it holds the prefix, the version and, in a TLS build, the
# OpenSSL requirement of the static library. PC_RELOCATABLE=1 (make dist) makes it relative to its
# own directory, so an unpacked tarball works wherever it is put.
PREFIX      ?= /usr/local
DESTDIR     ?=
BINDIR      ?= $(PREFIX)/bin
LIBDIR      ?= $(PREFIX)/lib
INCLUDEDIR  ?= $(PREFIX)/include
DATADIR     ?= $(PREFIX)/share
ifeq ($(PLATFORM),posix)
install: $(PROGRAMS) lib
	install -d $(DESTDIR)$(LIBDIR)/pkgconfig $(DESTDIR)$(INCLUDEDIR)/elk_protocols $(DESTDIR)$(DATADIR)/doc/elk/docs
	install -m 644 $(LIB_STATIC) $(DESTDIR)$(LIBDIR)/libelk.a
	install -m 755 $(LIB_SHARED) $(DESTDIR)$(LIBDIR)/$(LIB_SHARED)
	install -m 644 include/elk.h include/elk_client.h $(DESTDIR)$(INCLUDEDIR)/
	install -m 644 include/elk_protocols/modbus.h $(DESTDIR)$(INCLUDEDIR)/elk_protocols/modbus.h
	install -m 644 include/elk_protocols/mqtt.h $(DESTDIR)$(INCLUDEDIR)/elk_protocols/mqtt.h
	@{ if [ -n "$(PC_RELOCATABLE)" ]; then \
		echo 'prefix=$${pcfiledir}/../..'; echo 'libdir=$${prefix}/lib'; echo 'includedir=$${prefix}/include'; \
	else \
		echo 'prefix=$(PREFIX)'; echo 'libdir=$(LIBDIR)'; echo 'includedir=$(INCLUDEDIR)'; \
	fi; \
	echo; echo 'Name: elk'; echo 'Description: Industrial device simulator, test toolkit and client library'; \
	echo 'URL: https://github.com/BolvicBolvicovic/elk'; echo 'Version: $(VERSION)'; \
	echo 'Cflags: -I$${includedir}'; echo 'Libs: -L$${libdir} -lelk'; \
	$(if $(filter 1,$(WITH_TLS)),echo 'Requires.private: openssl';) echo 'Libs.private: $(PC_PRIVATE_LIBS)'; \
	} > $(DESTDIR)$(LIBDIR)/pkgconfig/elk.pc
	chmod 644 $(DESTDIR)$(LIBDIR)/pkgconfig/elk.pc
	cp README.md LICENSE NOTICE.md $(DESTDIR)$(DATADIR)/doc/elk/
	cp -R docs/user/. $(DESTDIR)$(DATADIR)/doc/elk/docs/
	find $(DESTDIR)$(DATADIR)/doc/elk -type d -exec chmod 755 {} + && \
		find $(DESTDIR)$(DATADIR)/doc/elk -type f -exec chmod 644 {} +
ifneq ($(PROGRAMS),)
	install -d $(DESTDIR)$(BINDIR) $(DESTDIR)$(DATADIR)/elk/profiles
	install -m 755 $(BIN) $(DESTDIR)$(BINDIR)/$(BIN)
	install -m 644 profiles/*.scm $(DESTDIR)$(DATADIR)/elk/profiles/
endif

uninstall:
	$(RM) $(DESTDIR)$(BINDIR)/$(BIN) $(DESTDIR)$(LIBDIR)/libelk.a $(DESTDIR)$(LIBDIR)/$(LIB_SHARED) \
		$(DESTDIR)$(LIBDIR)/pkgconfig/elk.pc $(DESTDIR)$(INCLUDEDIR)/elk.h $(DESTDIR)$(INCLUDEDIR)/elk_client.h $(DESTDIR)$(INCLUDEDIR)/elk_protocols/modbus.h $(DESTDIR)$(INCLUDEDIR)/elk_protocols/mqtt.h
	$(RM) -r $(DESTDIR)$(DATADIR)/doc/elk $(DESTDIR)$(DATADIR)/elk
else
install uninstall:
	$(error make install is for PLATFORM=posix)
endif

ifeq ($(PLATFORM),win32)
# Windows: one zip with bin/ (elk.exe, elk.dll), lib/ (import library, static library as libelk.a so
# -lelk finds it; the import library wins for dynamic linking), include/, profiles/, docs/ and, since OpenSSL
# is linked in, its licence under licenses/openssl/, plus the SPDX SBOM and SHA256SUMS. Needs SOURCE_DATE_EPOCH
# or git history; see docs/dev/release.md. OPENSSL_LICENSE defaults to where MSYS2 installs it.
DIST_NAME   = elk-$(VERSION)-windows-x86_64
OPENSSL_LICENSE ?= $(firstword $(wildcard $(shell $(PKG_CONFIG) --variable=prefix openssl 2>/dev/null)/share/licenses/openssl/LICENSE*))
dist:
ifneq ($(BUILD)$(SAN)$(WITH_CONFIG)$(WITH_TLS),prod011)
	$(error make dist for PLATFORM=win32 needs BUILD=prod, SAN=0, WITH_CONFIG=1 and WITH_TLS=1)
endif
ifeq ($(wildcard $(OPENSSL_LICENSE)),)
	$(error make dist: OpenSSL's licence file not found; set OPENSSL_LICENSE=/path/to/LICENSE.txt)
endif
	@$(MAKE) $(BIN) lib
	@epoch=$${SOURCE_DATE_EPOCH:-$$(git log -1 --format=%ct 2>/dev/null)}; \
	[ -n "$$epoch" ] || { echo "make dist: set SOURCE_DATE_EPOCH (no git history)" >&2; exit 1; }; \
	stage=$(DIST_DIR)/$(DIST_NAME); \
	$(RM) -r $(DIST_DIR) && mkdir -p $$stage/bin $$stage/lib $$stage/include $$stage/profiles $$stage/docs \
		$$stage/licenses/openssl && \
	cp $(BIN) $(LIB_SHARED) $$stage/bin/ && cp $(OPENSSL_LICENSE) $$stage/licenses/openssl/LICENSE.txt && \
	cp $(LIB_IMPORT) $$stage/lib/ && cp $(LIB_STATIC) $$stage/lib/libelk.a && \
	cp -R include/elk.h include/elk_client.h include/elk_protocols $$stage/include/ && cp profiles/*.scm $$stage/profiles/ && \
	cp README.md LICENSE NOTICE.md $$stage/ && cp -R docs/user/. $$stage/docs/ && \
	$(PYTHON) tools/make_zip.py $(DIST_DIR)/$(DIST_NAME).zip $(DIST_DIR) $(DIST_NAME) $$epoch && \
	SOURCE_DATE_EPOCH=$$epoch PKG_CONFIG='$(PKG_CONFIG)' ./tools/gen_sbom.sh $(DIST_DIR)/$(DIST_NAME).zip $$stage/bin/$(BIN) \
		$(VERSION) $(WITH_TLS) $(DIST_DIR)/$(DIST_NAME).spdx.json && \
	$(RM) -r $$stage && \
	(cd $(DIST_DIR) && sha256sum $(DIST_NAME).zip $(DIST_NAME).spdx.json > SHA256SUMS) && \
	cat $(DIST_DIR)/SHA256SUMS
else
dist:
ifneq ($(BUILD)$(SAN)$(WITH_CONFIG)$(PLATFORM),prod01posix)
	$(error make dist needs BUILD=prod, SAN=0, WITH_CONFIG=1 and PLATFORM=posix)
endif
	@$(MAKE) $(BIN) lib
	@epoch=$${SOURCE_DATE_EPOCH:-$$(git log -1 --format=%ct 2>/dev/null)}; \
	[ -n "$$epoch" ] || { echo "make dist: set SOURCE_DATE_EPOCH (no git history)" >&2; exit 1; }; \
	stage=$(DIST_DIR)/$(DIST_NAME); \
	$(RM) -r $(DIST_DIR) && mkdir -p $$stage && \
	$(MAKE) install DESTDIR=$(CURDIR)/$$stage PREFIX= PC_RELOCATABLE=1 && \
	tar -C $(DIST_DIR) --sort=name --mtime=@$$epoch --owner=0 --group=0 --numeric-owner \
		--format=gnu -cf - $(DIST_NAME) | gzip -n -9 > $(DIST_DIR)/$(DIST_NAME).tar.gz && \
	SOURCE_DATE_EPOCH=$$epoch ./tools/gen_sbom.sh $(DIST_DIR)/$(DIST_NAME).tar.gz $$stage/bin/$(BIN) \
		$(VERSION) $(WITH_TLS) $(DIST_DIR)/$(DIST_NAME).spdx.json && \
	$(RM) -r $$stage && \
	(cd $(DIST_DIR) && sha256sum $(DIST_NAME).tar.gz $(DIST_NAME).spdx.json > SHA256SUMS) && \
	cat $(DIST_DIR)/SHA256SUMS
endif

# libFuzzer harnesses (tests/fuzz/*.c) with ASan + UBSan, built straight from the parser and device
# sources (no TLS, no config loader, no s7). `make fuzz-run FUZZ_SECONDS=N` runs each for N s.
# tests/fuzz/ is a subdirectory on purpose: the tests wildcard (tests/*.c) does not recurse, so the
# harnesses (each defines LLVMFuzzerTestOneInput) are never linked into the vtest binary.
FUZZ_CC      ?= clang
FUZZ_DIR      = build/fuzz
FUZZ_NAMES    = $(patsubst tests/fuzz/fuzz_%.c,%,$(sort $(wildcard tests/fuzz/fuzz_*.c)))
FUZZ_BINS     = $(addprefix $(FUZZ_DIR)/fuzz_,$(FUZZ_NAMES))
FUZZ_SRCS     = $(sort $(wildcard src/modbus/*.c src/decode/*.c src/device/*.c src/util/*.c src/os/*_$(PLATFORM).c src/os/os_time.c)) \
		src/net/net_bind.c src/net/net_link.c src/net/net_obs.c src/proto/proto_common.c src/proto/proto_control.c src/proto/proto_obs.c src/proto/rtu_framer.c src/webui/webui.c
FUZZ_FLAGS    = -std=gnu11 -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined \
		-DWITH_TLS=0 -DWITH_CONFIG=0 $(INC) -Itests/fuzz
FUZZ_SECONDS ?= 60

$(FUZZ_DIR)/fuzz_%: tests/fuzz/fuzz_%.c tests/fuzz/fuzz_common.h $(FUZZ_SRCS) $(WEBUI_DATA)
	@mkdir -p $(FUZZ_DIR)
	$(FUZZ_CC) $(FUZZ_FLAGS) $< $(FUZZ_SRCS) -o $@ -lm

fuzz: $(FUZZ_BINS)

fuzz-run: fuzz
	python3 tools/fuzz.py $(FUZZ_SECONDS) $(FUZZ_NAMES)

# WebAssembly build for the browser playground (Emscripten; see docs/dev/wasm.md). The OS layer is
# the posix one except sockets and os_wait (an in-instance virtual network, src/os/os_socket_wasm.c)
# and serial (the stub os_serial_wasm.c). Every ELK_API function is exported.
WASM_CC       ?= emcc
WASM_DIR       = build/wasm
WASM_SRCS      = $(filter-out $(SRC_DIR)/os/%_win32.c $(SRC_DIR)/os/os_socket_posix.c \
		 $(SRC_DIR)/os/os_wait_posix.c $(SRC_DIR)/os/os_serial_posix.c $(SRC_DIR)/net/net_tls.c \
		 $(SRC_DIR)/wasm/%,$(shell find $(SRC_DIR) -name '*.c' ! -name main.c | LC_ALL=C sort)) \
		 $(wildcard $(SRC_DIR)/wasm/*.c)
WASM_OBJS      = $(patsubst %.c,$(WASM_DIR)/%.o,$(WASM_SRCS)) $(WASM_DIR)/third_party/s7/s7.o
# One object set serves the module, the smoke test and the Pyodide side module, so every object
# (and every link) uses Pyodide's flavour: position-independent, wasm exceptions and longjmp.
WASM_EH_FLAGS  = -fPIC -fwasm-exceptions -sSUPPORT_LONGJMP=wasm
WASM_CFLAGS    = -std=gnu11 -O2 -Werror -Wextra -Wall -Wformat=2 -Wshadow -DWITH_TLS=0 -DWITH_CONFIG=1 \
		 -I. -Isrc -Iinclude $(REPRO_FLAGS) $(WASM_EH_FLAGS)
WASM_API_SED   = s/^ELK_API[^(]*[ \t*]\(elk_[a-z0-9_]*\)(.*/_\1/p
WASM_OWN_SED   = s/^\(wasm_[a-z0-9_]*\)(.*/_\1/p
WASM_EXPORTS   = $(shell { sed -n '$(WASM_API_SED)' include/elk.h include/elk_client.h include/elk_protocols/modbus.h include/elk_protocols/mqtt.h; \
		 sed -n '$(WASM_OWN_SED)' $(wildcard $(SRC_DIR)/wasm/*.c); echo _malloc; echo _free; \
		 printf '_%s\n' $(WASM_LIBC); } | \
		 LC_ALL=C sort | paste -sd, -)
# libc functions a C node of the playground may call (it links against the library's own libc).
WASM_LIBC      = printf puts putchar snprintf strlen strcmp strncmp strcpy strncpy memset memcpy memcmp \
		 abs atoi sqrt sin cos fabs floor ceil pow
WASM_LDFLAGS   = -O2 $(WASM_EH_FLAGS) --no-entry -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=createElk \
		 -sENVIRONMENT=web,worker,node -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1048576 \
		 -sALLOW_TABLE_GROWTH=1 -sEXPORTED_FUNCTIONS=$(WASM_EXPORTS) \
		 -sEXPORTED_RUNTIME_METHODS=UTF8ToString,stringToUTF8,lengthBytesUTF8,HEAPU8,HEAPU16,HEAP32,HEAPF64,wasmMemory,wasmTable

wasm: $(WASM_DIR)/elk.mjs

# Node smoke test (tests/wasm/smoke.c): the same objects as the module, linked into a program; the
# playground target adds the runtime test of the page (tests/wasm/playground.mjs).
wasm-test: $(WASM_DIR)/smoke.js playground
	node $(WASM_DIR)/smoke.js

$(WASM_DIR)/smoke.js: $(WASM_OBJS) $(WASM_DIR)/tests/wasm/smoke.o
	$(WASM_CC) -O2 $(WASM_EH_FLAGS) -sENVIRONMENT=node -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1048576 $^ -o $@ -lm

# Python nodes run in Pyodide (loaded from its CDN by the page, from npm by the runtime test) with the
# library as an Emscripten side module, linked from the same objects as the module (hence their
# wasm exception handling, which every current browser and Node support). The version lives in website/playground/js/python.js.
PYODIDE_VERSION = $(shell sed -n "s/^const PYODIDE_VERSION = '\(.*\)';/\1/p" website/playground/js/python.js)
PYODIDE_NODE    = build/pyodide/node_modules/pyodide/pyodide.mjs

# The playground page (website/playground/) loads the module, the C compiler, the editor and the
# data they need from its own directory; the copies are gitignored. The tools that make them are in
# tools/playground/. `make site` builds the whole website.
PLAYGROUND_DIR = website/playground
PLAYGROUND_FILES = $(WASM_DIR)/elk.mjs $(WASM_DIR)/elk.wasm $(WASM_DIR)/cc.wasm $(WASM_DIR)/c-headers.json \
		   $(WASM_DIR)/libelk.so $(WASM_DIR)/codemirror.js $(WASM_DIR)/completions.json

# The graph and the control API client of the page are the web UI's (docs/dev/webui.md): its files are
# served from webui/, not kept twice; playground-webui alone refreshes them after an edit. api_worker.js
# is the page's own `api` (the web UI's api.js goes over fetch) and is copied from the page's directory.
PLAYGROUND_WEBUI = src/webui/js/dom.js src/webui/js/codec.js src/webui/js/session.js src/webui/js/table.js \
		   src/webui/js/plot.js src/webui/js/plot_add.js src/webui/js/poll.js src/webui/js/writer.js src/webui/js/slider.js src/webui/js/manage.js src/webui/js/faults.js src/webui/js/actions.js src/webui/js/graph.js src/webui/js/endpoint_faults.js src/webui/graph.css \
		   website/playground/js/api_worker.js

# device.css is copied inside `.pg-device { ... }` (CSS nesting), so its rules apply to the device panel only.
playground-webui:
	mkdir -p $(PLAYGROUND_DIR)/webui && cp $(PLAYGROUND_WEBUI) $(PLAYGROUND_DIR)/webui/
	{ echo '.pg-device {'; cat src/webui/device.css; echo '}'; } > $(PLAYGROUND_DIR)/webui/device.css

playground: $(PLAYGROUND_FILES) $(PYODIDE_NODE) playground-webui
	cp $(PLAYGROUND_FILES) $(PLAYGROUND_DIR)/
	mkdir -p $(PLAYGROUND_DIR)/py/elk && cp python/elk/*.py $(PLAYGROUND_DIR)/py/elk/
	PYODIDE_DIR=$(abspath $(dir $(PYODIDE_NODE))) node tests/wasm/playground.mjs
	node tests/wasm/editor.mjs
	node tests/wasm/nodes.mjs
	node tests/wasm/api_worker.mjs
	node tests/wasm/device_page.mjs

# The editor is CodeMirror (MIT), bundled with the versions locked in tools/playground/; completion
# data comes from elk.h, the Python package and the config reference (see completions.py).
EDITOR_DIR = build/editor

$(WASM_DIR)/codemirror.js: tools/playground/editor.js tools/playground/package.json tools/playground/package-lock.json
	rm -rf $(EDITOR_DIR) && mkdir -p $(EDITOR_DIR) $(dir $@)
	cp $^ $(EDITOR_DIR)/
	cd $(EDITOR_DIR) && npm ci --silent --no-audit --no-fund
	$(EDITOR_DIR)/node_modules/.bin/esbuild $(EDITOR_DIR)/editor.js --bundle --format=esm --minify \
		--legal-comments=eof --outfile=$@

$(WASM_DIR)/completions.json: tools/playground/completions.py include/elk.h include/elk_client.h include/elk_protocols/modbus.h include/elk_protocols/mqtt.h python/elk/core.py docs/site.json \
			      $(shell find docs/user/config -name '*.md' | sort)
	@mkdir -p $(dir $@)
	python3 tools/playground/completions.py $@


$(PYODIDE_NODE): website/playground/js/python.js
	npm install --silent --no-save --prefix build/pyodide pyodide@$(PYODIDE_VERSION)
	touch $@

$(WASM_DIR)/libelk.so: $(WASM_OBJS)
	@mkdir -p $(dir $@)
	$(WASM_CC) -O2 $(WASM_EH_FLAGS) -sSIDE_MODULE=1 $^ -o $@ -lm

# C nodes are compiled in the page by xcc (MIT), pinned here and patched by tools/playground/xcc.patch so its
# output links into the library's memory and function table. The native wcc builds cc.wasm, the
# compiler as WebAssembly, which the page runs.
XCC_COMMIT = 761375d2841ec3648dd3d53dd6a3b9a2f9e2eb55
XCC_DIR    = build/xcc
XCC_AR    ?= $(if $(shell command -v llvm-ar),llvm-ar,emar)# xcc archives its libc with llvm-ar

$(XCC_DIR)/wcc: tools/playground/xcc.patch
	rm -rf $(XCC_DIR) && mkdir -p $(XCC_DIR)
	curl -sSfL https://github.com/tyfkda/xcc/archive/$(XCC_COMMIT).tar.gz | tar xz --strip-components=1 -C $(XCC_DIR)
	patch -s -d $(XCC_DIR) -p1 < tools/playground/xcc.patch
	mkdir -p $(XCC_DIR)/bin && printf '#!/bin/sh\nexec "%s" "$$@"\n' "$$(command -v $(XCC_AR))" > $(XCC_DIR)/bin/llvm-ar
	chmod +x $(XCC_DIR)/bin/llvm-ar
	env -u CC -u CFLAGS -u LDFLAGS PATH="$(abspath $(XCC_DIR))/bin:$$PATH" $(MAKE) -C $(XCC_DIR) wcc

$(WASM_DIR)/cc.wasm: $(XCC_DIR)/wcc
	env -u CC -u CFLAGS -u LDFLAGS $(MAKE) -C $(XCC_DIR) wcc-gen2
	@mkdir -p $(dir $@)
	cp $(XCC_DIR)/cc.wasm $@

$(WASM_DIR)/c-headers.json: $(XCC_DIR)/wcc include/elk.h include/elk_client.h include/elk_protocols/modbus.h include/elk_protocols/mqtt.h tools/playground/headers.py
	python3 tools/playground/headers.py $@ $(XCC_DIR)/include include/elk.h

site: docs playground

$(WASM_DIR)/elk.wasm: $(WASM_DIR)/elk.mjs ;

$(WASM_DIR)/elk.mjs: $(WASM_OBJS) include/elk.h include/elk_client.h include/elk_protocols/modbus.h include/elk_protocols/mqtt.h Makefile
	$(WASM_CC) $(WASM_LDFLAGS) $(WASM_OBJS) -o $@ -lm

$(WASM_DIR)/third_party/s7/s7.o: third_party/s7/s7.c
	@mkdir -p $(dir $@)
	$(WASM_CC) -std=gnu11 -O2 -w $(WASM_EH_FLAGS) -DWITH_SYSTEM_EXTRAS=0 -DWITH_C_LOADER=0 $(REPRO_FLAGS) -c $< -o $@

$(WASM_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(WASM_CC) $(WASM_CFLAGS) -MMD -MP -c $< -o $@

$(WASM_DIR)/src/webui/webui.o: $(WEBUI_DATA)

-include $(WASM_OBJS:.o=.d)

# Documentation site in website/docs (needs doxygen and python3; warnings are errors): Doxygen XML
# and the source browser (website/docs/internals), a check that every file, struct, union, enum and
# opaque typedef has a brief, then tools/docs/build.py renders the site from the XML.
docs:
	mkdir -p website/docs && doxygen Doxyfile
	./tools/check_docs.sh briefs
	python3 tools/docs/build.py

clean:
	$(RM) -r $(DIST_DIR) website/docs $(FUZZ_DIR) $(WASM_DIR) build/pyodide $(EDITOR_DIR)
	rm -f $(REV_STAMP) $(WEBUI_DATA) $(WEBUI_DATA).tmp $(WEBUI_DATA).page
	rm -f $(ALL_OBJS) $(ALL_DEPS) $(ALL_LIBS) $(BUILD_STAMP) $(BIN) $(TESTS) $(ASAN_BIN) $(ASAN_TESTS) \
		$(LIB_STATIC) $(LIB_SHARED) $(EXAMPLE_SO) $(EXAMPLE_A) $(CLIENT_SO) $(CLIENT_A) $(TUTORIAL_SO) $(TUTORIAL_A) $(TESTS).times $(ASAN_TESTS).times \
		python/elk/libelk.so python/elk/libelk.dylib elk elk.exe elk-tests elk-tests.exe elk-tests.exe.times elk.dll libelk.dll.a

distclean: clean

re: clean all

commands:
	bear -- $(MAKE)

-include $(DEPS)

.PHONY: all dev lib install uninstall python python-tests python-examples lib-check tests tests-c tests-python tests-docs tests-webui asan dist docs fuzz fuzz-run wasm wasm-test tests-wasm playground playground-webui site clean distclean re commands FORCE

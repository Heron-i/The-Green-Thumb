# make predefines CC=cc, so `?=` never fires; only replace make's default.
ifeq ($(origin CC),default)
CC := gcc
endif
BUILD ?= build
# Each component folder (include/hub/, include/storage/, ...) is its own -I
# path, so code keeps writing #include "hub.h" with no folder prefix.
INCLUDE_DIRS := include $(wildcard include/*/) tests
BASE_CFLAGS := -std=c17 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -g -O1 $(addprefix -I,$(INCLUDE_DIRS)) -pthread
CFLAGS := $(BASE_CFLAGS) $(EXTRA_CFLAGS)
# Libraries every link needs, placed after the objects: -lm is the C math
# library (sqrt, fabs), used by the probes' repeatability numbers and the
# analysis engine.
LDLIBS := -lm

# Library sources are everything in src/ and its component folders (process
# main()s live in <name>_main.c and are filtered out so tests don't link them).
MAIN_SRC := $(wildcard src/*_main.c src/*/*_main.c)
LIB_SRC := $(filter-out $(MAIN_SRC),$(wildcard src/*.c src/*/*.c))
HEADERS := $(wildcard include/*.h include/*/*.h tests/*.h)

# Each library .c is compiled once into an object file (.o: compiled machine
# code, not yet linked into a program) under $(BUILD)/obj/, mirroring src/'s
# folders. Every test and program then links these instead of recompiling.
LIB_OBJ := $(patsubst src/%.c,$(BUILD)/obj/%.o,$(LIB_SRC))
# Without this, make treats the objects as throwaway in-between files (they
# are only named in pattern rules) and deletes them after every build.
.SECONDARY: $(LIB_OBJ)

# Every test_*.c (in tests/ or a tests/ component folder) becomes a flat
# $(BUILD)/test_* binary linked against the library objects (LIB_OBJ). vpath tells make
# which folders to search for test_%.c.
TEST_SRC := $(wildcard tests/test_*.c tests/*/test_*.c)
TEST_BINS := $(addprefix $(BUILD)/,$(basename $(notdir $(TEST_SRC))))
vpath test_%.c $(sort $(dir $(TEST_SRC)))

# The dashboard's page files (web/), as copied into $(BUILD)/web/. Set up
# here, before any rule names it: make expands a rule's prerequisites as it
# reads the rule.
WEB_ASSETS := $(patsubst web/%,$(BUILD)/web/%,$(wildcard web/*))

VALGRIND := valgrind --leak-check=full --show-leak-kinds=all --error-exitcode=1

all: $(TEST_BINS) $(BUILD)/light_probe $(BUILD)/soil_probe $(BUILD)/soil_sensor $(BUILD)/hub_listen $(BUILD)/hub_main $(BUILD)/storage_main $(BUILD)/storage_feed $(BUILD)/log_verify
all: $(TEST_BINS) $(BUILD)/light_probe $(BUILD)/light_sensor $(BUILD)/hub_listen $(BUILD)/hub_main $(BUILD)/storage_main $(BUILD)/storage_feed $(BUILD)/log_verify $(BUILD)/log_dump $(BUILD)/supervisor_main $(BUILD)/plant_analyze $(BUILD)/plant_notify $(BUILD)/web_server

# Compile one library file. -MMD writes a .d file next to the .o listing the
# headers it includes, so a header edit recompiles only the files that use
# it; -MP keeps make from failing when one of those headers moves or goes.
$(BUILD)/obj/%.o: src/%.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

-include $(LIB_OBJ:.o=.d)

$(BUILD)/test_%: test_%.c $(LIB_OBJ) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $< $(LIB_OBJ) $(LDLIBS) -o $@

# On-Pi BH1750 bring-up check (see src/light/light_probe_main.c). Not run by
# `make test`: it needs real I2C hardware.
$(BUILD)/light_probe: src/light/light_probe_main.c $(LIB_OBJ) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(LIB_OBJ) $< $(LDLIBS) -o $@

light_probe: $(BUILD)/light_probe

# On-Pi STEMMA seesaw bring-up check (see src/soil/soil_probe_main.c). Not
# run by `make test`: it needs real I2C hardware.
$(BUILD)/soil_probe: src/soil/soil_probe_main.c $(LIB_OBJ) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(LIB_OBJ) $< $(LDLIBS) -o $@

soil_probe: $(BUILD)/soil_probe

# The soil sensor process (see src/soil/soil_sensor_main.c): reads the
# seesaw and sends to hub.sock. Not run by `make test`: it runs until SIGTERM.
$(BUILD)/soil_sensor: src/soil/soil_sensor_main.c $(LIB_OBJ) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(LIB_OBJ) $< $(LDLIBS) -o $@

soil_sensor: $(BUILD)/soil_sensor
# The light sensor process (see src/light/light_sensor_main.c): BH1750
# readings to hub.sock. Not run by `make test`: it runs until SIGTERM, and
# reads real I2C (without it, it logs i2c_open_error and retries every 5 s).
$(BUILD)/light_sensor: src/light/light_sensor_main.c $(LIB_OBJ) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(LIB_OBJ) $< $(LDLIBS) -o $@

light_sensor: $(BUILD)/light_sensor

# On-Pi stand-in for the hub on hub.sock (see src/hub/hub_listen_main.c).
# Not run by `make test`: it serves until killed.
$(BUILD)/hub_listen: src/hub/hub_listen_main.c $(LIB_OBJ) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(LIB_OBJ) $< $(LDLIBS) -o $@

hub_listen: $(BUILD)/hub_listen

# The hub process (see src/hub/hub_main.c): sensors on hub.sock, records to
# storage.sock. Not run by `make test`: it serves until SIGTERM.
$(BUILD)/hub_main: src/hub/hub_main.c $(LIB_OBJ) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(LIB_OBJ) $< $(LDLIBS) -o $@

hub_main: $(BUILD)/hub_main

# The storage process (see src/storage/storage_main.c). Not run by
# `make test`: it serves until SIGTERM.
$(BUILD)/storage_main: src/storage/storage_main.c $(LIB_OBJ) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(LIB_OBJ) $< $(LDLIBS) -o $@

storage_main: $(BUILD)/storage_main

# The supervisor (see src/supervisor/supervisor_main.c): starts storage, hub,
# light and soil from BIN_DIR, watches their heartbeats on sup.sock, restarts
# them. Not run by `make test`: it runs until SIGTERM. Needs the four
# programs built too (make supervisor builds them).
$(BUILD)/supervisor_main: src/supervisor/supervisor_main.c $(LIB_OBJ) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(LIB_OBJ) $< $(LDLIBS) -o $@

supervisor: $(BUILD)/supervisor_main $(BUILD)/storage_main $(BUILD)/hub_main \
            $(BUILD)/light_sensor $(BUILD)/soil_sensor $(BUILD)/plant_notify \
            $(BUILD)/web_server $(WEB_ASSETS)

# Load generator standing in for the hub on storage.sock (see
# src/storage/storage_feed_main.c). Not run by `make test`: it needs
# storage_main.
$(BUILD)/storage_feed: src/storage/storage_feed_main.c $(LIB_OBJ) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(LIB_OBJ) $< $(LDLIBS) -o $@

storage_feed: $(BUILD)/storage_feed

# Offline log verifier (see src/verify/log_verify_main.c), used after every
# fault test. Not run by `make test`: it needs a real log directory.
$(BUILD)/log_verify: src/verify/log_verify_main.c $(LIB_OBJ) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(LIB_OBJ) $< $(LDLIBS) -o $@

log_verify: $(BUILD)/log_verify

# Offline log dumper (see src/verify/log_dump_main.c): every record as one
# CSV line, for reading stored times and values. Not run by `make test`:
# it needs a real log directory.
$(BUILD)/log_dump: src/verify/log_dump_main.c $(LIB_OBJ) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(LIB_OBJ) $< $(LDLIBS) -o $@

log_dump: $(BUILD)/log_dump

# Offline analysis: alerts, soil drift and watering response from a stored
# log (see src/analysis/plant_analyze_main.c). Not run by `make test`: it
# needs a real log directory.
$(BUILD)/plant_analyze: src/analysis/plant_analyze_main.c $(LIB_OBJ) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(LIB_OBJ) $< $(LDLIBS) -o $@

plant_analyze: $(BUILD)/plant_analyze

# The SMS notifier (see src/notify/plant_notify_main.c): tails the log read
# only and texts plant-care alerts through Twilio. Not run by `make test`:
# it serves until SIGTERM.
$(BUILD)/plant_notify: src/notify/plant_notify_main.c $(LIB_OBJ) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(LIB_OBJ) $< $(LDLIBS) -o $@

plant_notify: $(BUILD)/plant_notify

# The web dashboard (see src/web/web_main.c): tails the log read only and
# serves the page on the home network (supervisor_main -W PORT). Not run by
# `make test`: it serves until SIGTERM. Its page files (web/) are copied to
# $(BUILD)/web/, where the supervisor tells it to look; web_server reads
# them on each request, so an edited page needs only `make web_assets`.
$(BUILD)/web_server: src/web/web_main.c $(LIB_OBJ) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(LIB_OBJ) $< $(LDLIBS) -o $@

$(BUILD)/web/%: web/%
	@mkdir -p $(@D)
	cp $< $@

web_server: $(BUILD)/web_server
web_assets: $(WEB_ASSETS)

# LD_PRELOAD fault shim for storage_main (see
# tools/fault_shim/storage_fault_shim.c): fails pwrite / fsync on segment
# files on purpose (SoakTargets.md C1). Linux only; not run by `make test`.
# Lives outside src/ so it is never linked into the tests or programs. Its
# own flags: _GNU_SOURCE for RTLD_NEXT, -fPIC -shared for a .so.
$(BUILD)/storage_fault_shim.so: tools/fault_shim/storage_fault_shim.c
	@mkdir -p $(BUILD)
	$(CC) -std=c17 -D_GNU_SOURCE -Wall -Wextra -Werror -g -O1 -fPIC -shared $< -o $@ -ldl

# LD_PRELOAD socket shim (see tools/fault_shim/sock_fault_shim.c): cuts a
# sensor's hub.sock or the hub's storage.sock connection on purpose, for
# tools/child_faults.sh disconnect (SoakTargets.md C4). Same flags.
$(BUILD)/sock_fault_shim.so: tools/fault_shim/sock_fault_shim.c
	@mkdir -p $(BUILD)
	$(CC) -std=c17 -D_GNU_SOURCE -Wall -Wextra -Werror -g -O1 -fPIC -shared $< -o $@ -ldl

fault_shim: $(BUILD)/storage_fault_shim.so $(BUILD)/sock_fault_shim.so

# Every test binary runs even if an earlier one fails; failures are listed
# at the end and the target still exits nonzero for CI.
test: $(TEST_BINS)
	@failed=""; for b in $(TEST_BINS); do echo "== $$b"; ./$$b || failed="$$failed $$b"; done; \
	if [ -n "$$failed" ]; then echo "FAILED:$$failed"; exit 1; fi

# Sanitizers get their own build dirs so they never reuse plain objects.
asan:
	$(MAKE) test BUILD=build/asan \
	  EXTRA_CFLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"

ubsan:
	$(MAKE) test BUILD=build/ubsan \
	  EXTRA_CFLAGS="-fsanitize=undefined -fno-sanitize-recover=undefined"

# valgrind and ASan don't mix, so memcheck runs the plain build.
memcheck: $(TEST_BINS)
	@failed=""; for b in $(TEST_BINS); do echo "== valgrind $$b"; $(VALGRIND) ./$$b || failed="$$failed $$b"; done; \
	if [ -n "$$failed" ]; then echo "FAILED:$$failed"; exit 1; fi

clean:
	rm -rf build

.PHONY: all test asan ubsan memcheck clean light_probe soil_probe soil_sensor hub_listen hub_main storage_main storage_feed log_verify
.PHONY: all test asan ubsan memcheck clean light_probe light_sensor hub_listen hub_main storage_main storage_feed log_verify log_dump supervisor fault_shim plant_analyze plant_notify web_server web_assets

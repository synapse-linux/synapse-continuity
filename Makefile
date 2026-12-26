# SPDX-License-Identifier: MIT
CC ?= cc
PKG_CONFIG ?= pkg-config
PREFIX ?= /usr
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share
LIBDIR ?= $(PREFIX)/lib
BUILD_DIR ?= build
VERSION := 0.1.0-alpha.1

BASE_CPPFLAGS = -D_FORTIFY_SOURCE=3 -DSYNAPSE_CONTINUITY_VERSION='"$(VERSION)"'
BASE_CFLAGS = -O2 -g -std=c17 -Wall -Wextra -Wpedantic -Werror -fstack-protector-strong -fPIE -march=x86-64 -mtune=generic $(BASE_ASFLAGS)
BASE_LDFLAGS = -Wl,-z,relro,-z,now -pie
ISA_NOTE := $(shell $(CC) -c -x c -Wa,-mx86-used-note=yes -o /dev/null /dev/null 2>/dev/null && echo -Wa,-mx86-used-note=yes)
BASE_ASFLAGS = $(ISA_NOTE)

CORE_ROOT ?=
TEST_LIBRARY_DIRS :=
ifeq ($(strip $(CORE_ROOT)),)
CORE_CFLAGS = $(shell $(PKG_CONFIG) --cflags synapse-core)
CORE_LIBS = $(shell $(PKG_CONFIG) --libs synapse-core)
else
CORE_CFLAGS = -I$(CORE_ROOT)$(PREFIX)/include
CORE_LIBS = -L$(CORE_ROOT)$(LIBDIR) -lsynapse-core
TEST_LIBRARY_DIRS += $(CORE_ROOT)$(LIBDIR)
endif

# Versioned installed/staged SDK only: never compile a sibling's source.
MDNS_ROOT ?=
MDNS_REQUIREMENT := synapse-mdns >= 0.1.0-alpha.1
ifeq ($(strip $(MDNS_ROOT)),)
MDNS_PKG_CONFIG = $(PKG_CONFIG)
else
MDNS_PKG_CONFIG = env PKG_CONFIG_PATH= PKG_CONFIG_SYSROOT_DIR="$(MDNS_ROOT)" PKG_CONFIG_LIBDIR="$(MDNS_ROOT)$(LIBDIR)/pkgconfig" $(PKG_CONFIG)
TEST_LIBRARY_DIRS += $(MDNS_ROOT)$(LIBDIR)
endif
MDNS_CFLAGS = $(shell $(MDNS_PKG_CONFIG) --cflags '$(MDNS_REQUIREMENT)')
MDNS_LIBS = $(shell $(MDNS_PKG_CONFIG) --libs '$(MDNS_REQUIREMENT)')
MDNS_HEADER = $(shell $(MDNS_PKG_CONFIG) --exists '$(MDNS_REQUIREMENT)' && printf '%s/synapse/mdns.h' "$$($(MDNS_PKG_CONFIG) --variable=includedir synapse-mdns)")
empty :=
space := $(empty) $(empty)
TEST_ENV = $(if $(strip $(TEST_LIBRARY_DIRS)),LD_LIBRARY_PATH="$(subst $(space),:,$(strip $(TEST_LIBRARY_DIRS)))$(if $(LD_LIBRARY_PATH),:$(LD_LIBRARY_PATH))")

CPPFLAGS ?=
CFLAGS ?=
LDFLAGS ?=
LDLIBS ?=
PKGS = libsystemd wayland-client json-c libcrypto
PKG_CFLAGS = $(shell $(PKG_CONFIG) --cflags $(PKGS))
PKG_LIBS = $(shell $(PKG_CONFIG) --libs $(PKGS)) -pthread
WAYLAND_SCANNER ?= wayland-scanner

PROTOCOLS = protocols/ext-data-control-v1.xml protocols/wlr-data-control-unstable-v1.xml
GENERATED_HEADERS = $(patsubst protocols/%.xml,$(BUILD_DIR)/gen/%-protocol.h,$(PROTOCOLS))
GENERATED_CODE = $(patsubst protocols/%.xml,$(BUILD_DIR)/gen/%-protocol.c,$(PROTOCOLS))
GEN_OBJECTS = $(patsubst $(BUILD_DIR)/gen/%.c,$(BUILD_DIR)/gen/%.o,$(GENERATED_CODE))
SOURCES = src/main.c src/inventory.c src/output.c src/state.c src/identity.c src/ipc.c src/loopback.c src/route.c src/clipboard.c src/discovery.c src/ndiscovery.c src/nadvertise.c src/ntransport.c src/client.c src/device.c src/notify.c src/trust.c src/crypto_channel.c src/touch_display.c src/touch_adapter.c src/touch_dashboard.c
DAEMON_SOURCES = src/daemon.c src/inventory.c src/output.c src/state.c src/identity.c src/ipc.c src/loopback.c src/route.c src/clipboard.c src/discovery.c src/ndiscovery.c src/nadvertise.c src/ntransport.c src/device.c src/trust.c src/crypto_channel.c src/touch_display.c src/touch_adapter.c src/touch_dashboard.c
OBJECTS = $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(SOURCES))
DAEMON_OBJECTS = $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(DAEMON_SOURCES))
TARGET = $(BUILD_DIR)/synapse-continuity
DAEMON_TARGET = $(BUILD_DIR)/synapse-continuityd

.PHONY: all clean test mdns-test trust-test display-test input-lease-test build-directory-test check-mdns install isa-check gate
all: $(TARGET) $(DAEMON_TARGET) | check-mdns

check-mdns:
	@$(MDNS_PKG_CONFIG) --exists '$(MDNS_REQUIREMENT)' || { echo 'libsynapse-mdns >= 0.1.0-alpha.1 SDK is required; no source/provider fallback' >&2; exit 1; }

$(BUILD_DIR):
	install -d -m 0755 "$@"

$(BUILD_DIR)/gen:
	install -d -m 0755 "$@"

$(BUILD_DIR)/gen/%-protocol.h: protocols/%.xml | $(BUILD_DIR)/gen
	$(WAYLAND_SCANNER) client-header "$<" "$@"

$(BUILD_DIR)/gen/%-protocol.c: protocols/%.xml | $(BUILD_DIR)/gen
	$(WAYLAND_SCANNER) private-code "$<" "$@"

$(BUILD_DIR)/gen/%.o: $(BUILD_DIR)/gen/%.c $(BUILD_DIR)/gen/%.h
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(PKG_CFLAGS) -c -o "$@" "$<"

$(BUILD_DIR)/%.o: src/%.c src/continuity_internal.h src/trust.h src/crypto_channel.h src/touch_display.h src/touch_adapter.h src/touch_dashboard.h $(MDNS_HEADER) $(GENERATED_HEADERS) | $(BUILD_DIR) check-mdns
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(CORE_CFLAGS) $(MDNS_CFLAGS) $(PKG_CFLAGS) -I"$(BUILD_DIR)/gen" -c -o "$@" "$<"

$(TARGET): $(OBJECTS) $(GEN_OBJECTS)
	$(CC) -o "$@" $(OBJECTS) $(GEN_OBJECTS) $(BASE_LDFLAGS) $(LDFLAGS) $(CORE_LIBS) $(MDNS_LIBS) $(PKG_LIBS) $(LDLIBS)

$(DAEMON_TARGET): $(DAEMON_OBJECTS) $(GEN_OBJECTS)
	$(CC) -o "$@" $(DAEMON_OBJECTS) $(GEN_OBJECTS) $(BASE_LDFLAGS) $(LDFLAGS) $(CORE_LIBS) $(MDNS_LIBS) $(PKG_LIBS) $(LDLIBS)

# Mechanical fixtures belong to the independent library. Continuity retains
# only its own policy projection over test-supplied neutral API observations.
$(BUILD_DIR)/mdns-policy: tests/mdns-policy.c src/continuity_internal.h $(MDNS_HEADER) $(BUILD_DIR)/ndiscovery.o $(BUILD_DIR)/nadvertise.o $(BUILD_DIR)/identity.o
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(CORE_CFLAGS) $(MDNS_CFLAGS) -Isrc -o "$@" tests/mdns-policy.c $(BUILD_DIR)/ndiscovery.o $(BUILD_DIR)/nadvertise.o $(BUILD_DIR)/identity.o $(BASE_LDFLAGS) $(LDFLAGS) $(CORE_LIBS) $(shell $(PKG_CONFIG) --libs libsystemd)

mdns-test: $(BUILD_DIR)/mdns-policy
	$(TEST_ENV) "$(BUILD_DIR)/mdns-policy"

trust-test: $(TARGET) $(DAEMON_TARGET)
	$(TEST_ENV) python3 -B tests/trust-crypto-run.py --bin "$(abspath $(TARGET))" --daemon "$(abspath $(DAEMON_TARGET))" -v

display-test: $(TARGET)
	$(TEST_ENV) python3 -B tests/touch-display-run.py --bin "$(abspath $(TARGET))" -v

$(BUILD_DIR)/input-lease-test: tests/input-lease.c src/input_lease.c src/input_lease.h | $(BUILD_DIR)
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) -Isrc -o "$@" tests/input-lease.c src/input_lease.c $(BASE_LDFLAGS) $(LDFLAGS) $(LDLIBS)

input-lease-test: $(BUILD_DIR)/input-lease-test
	"$(BUILD_DIR)/input-lease-test"

# Copy only source inputs into an owned temporary directory, never lib sources.
build-directory-test: | check-mdns
	CORE_ROOT="$(CORE_ROOT)" MDNS_ROOT="$(MDNS_ROOT)" CC="$(CC)" CFLAGS="$(CFLAGS)" CPPFLAGS="$(CPPFLAGS)" LDFLAGS="$(LDFLAGS)" $(TEST_ENV) python3 -I -B tests/build-directory.py

test: $(TARGET) $(DAEMON_TARGET) $(BUILD_DIR)/mdns-policy build-directory-test input-lease-test | check-mdns
	$(TEST_ENV) "$(BUILD_DIR)/mdns-policy"
	$(TEST_ENV) ./tests/run.sh "$(abspath $(TARGET))" "$(abspath $(DAEMON_TARGET))"

install: $(TARGET) $(DAEMON_TARGET)
	install -D -m 0755 "$(TARGET)" "$(DESTDIR)$(BINDIR)/synapse-continuity"
	install -D -m 0755 "$(DAEMON_TARGET)" "$(DESTDIR)$(BINDIR)/synapse-continuityd"
	install -D -m 0644 README.md "$(DESTDIR)$(DATADIR)/doc/synapse-continuity/README.md"
	install -D -m 0644 CHANGELOG.md "$(DESTDIR)$(DATADIR)/doc/synapse-continuity/CHANGELOG.md"
	install -D -m 0644 docs/architecture.md "$(DESTDIR)$(DATADIR)/doc/synapse-continuity/architecture.md"
	install -D -m 0644 docs/json-contracts.md "$(DESTDIR)$(DATADIR)/doc/synapse-continuity/json-contracts.md"
	install -D -m 0644 LICENSE "$(DESTDIR)$(DATADIR)/licenses/synapse-continuity/LICENSE"

clean:
	rm -rf "$(BUILD_DIR)"

gate: isa-check

isa-check: all
	@for target in "$(TARGET)" "$(DAEMON_TARGET)"; do \
	  note=$$(readelf -n "$$target" 2>/dev/null | sed -n 's/.*x86 ISA needed: //p' | head -1); \
	  if [ "$$note" != "x86-64-baseline" ]; then \
	    echo "ISA gate failed for $$target: x86 ISA needed=$$note" >&2; \
	    echo 'build this artifact on the target image or in a neutral container' >&2; \
	    exit 1; \
	  fi; \
	  echo "ISA gate: $$target is x86-64-baseline"; \
	done

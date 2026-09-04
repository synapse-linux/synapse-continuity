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
BASE_CFLAGS = -O2 -g -std=c17 -Wall -Wextra -Wpedantic -Werror -fstack-protector-strong -fPIE -march=x86-64 -mtune=generic
BASE_LDFLAGS = -Wl,-z,relro,-z,now -pie

CORE_ROOT ?=
ifeq ($(strip $(CORE_ROOT)),)
CORE_CFLAGS = $(shell $(PKG_CONFIG) --cflags synapse-core)
CORE_LIBS = $(shell $(PKG_CONFIG) --libs synapse-core)
TEST_ENV =
else
CORE_CFLAGS = -I$(CORE_ROOT)$(PREFIX)/include
CORE_LIBS = -L$(CORE_ROOT)$(LIBDIR) -lsynapse-core
TEST_ENV = LD_LIBRARY_PATH=$(CORE_ROOT)$(LIBDIR)
endif

CPPFLAGS ?=
CFLAGS ?=
LDFLAGS ?=
LDLIBS ?=

PKGS = libsystemd wayland-client avahi-client
PKG_CFLAGS = $(shell $(PKG_CONFIG) --cflags $(PKGS))
PKG_LIBS = $(shell $(PKG_CONFIG) --libs $(PKGS))
WAYLAND_SCANNER ?= wayland-scanner

PROTOCOLS = protocols/ext-data-control-v1.xml protocols/wlr-data-control-unstable-v1.xml
GENERATED_HEADERS = $(patsubst protocols/%.xml,$(BUILD_DIR)/gen/%-protocol.h,$(PROTOCOLS))
GENERATED_CODE = $(patsubst protocols/%.xml,$(BUILD_DIR)/gen/%-protocol.c,$(PROTOCOLS))
GEN_OBJECTS = $(patsubst $(BUILD_DIR)/gen/%.c,$(BUILD_DIR)/gen/%.o,$(GENERATED_CODE))

SOURCES = src/main.c src/inventory.c src/output.c src/state.c src/ipc.c src/loopback.c src/route.c src/clipboard.c src/discovery.c src/ndiscovery.c src/nadvertise.c src/ntransport.c src/client.c
DAEMON_SOURCES = src/daemon.c src/inventory.c src/output.c src/state.c src/ipc.c src/loopback.c src/route.c src/clipboard.c src/discovery.c src/ndiscovery.c src/nadvertise.c src/ntransport.c
OBJECTS = $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(SOURCES))
DAEMON_OBJECTS = $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(DAEMON_SOURCES))
TARGET = $(BUILD_DIR)/synapse-continuity
DAEMON_TARGET = $(BUILD_DIR)/synapse-continuityd

.PHONY: all clean test install
all: $(TARGET) $(DAEMON_TARGET)

$(BUILD_DIR):
	install -d -m 0755 "$@"

$(BUILD_DIR)/gen:
	install -d -m 0755 "$@"

$(BUILD_DIR)/gen/%-protocol.h: protocols/%.xml | $(BUILD_DIR)/gen
	$(WAYLAND_SCANNER) client-header "$<" "$@"

$(BUILD_DIR)/gen/%-protocol.c: protocols/%.xml | $(BUILD_DIR)/gen
	$(WAYLAND_SCANNER) private-code "$<" "$@"

$(BUILD_DIR)/gen/%.o: $(BUILD_DIR)/gen/%.c $(BUILD_DIR)/gen/%-protocol.h
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(PKG_CFLAGS) -c -o "$@" "$<"

$(BUILD_DIR)/%.o: src/%.c src/continuity_internal.h $(GENERATED_HEADERS) | $(BUILD_DIR)
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(CORE_CFLAGS) $(PKG_CFLAGS) -c -o "$@" "$<"

$(TARGET): $(OBJECTS) $(GEN_OBJECTS)
	$(CC) -o "$@" $(OBJECTS) $(GEN_OBJECTS) $(BASE_LDFLAGS) $(LDFLAGS) $(CORE_LIBS) $(PKG_LIBS) $(LDLIBS)

$(DAEMON_TARGET): $(DAEMON_OBJECTS) $(GEN_OBJECTS)
	$(CC) -o "$@" $(DAEMON_OBJECTS) $(GEN_OBJECTS) $(BASE_LDFLAGS) $(LDFLAGS) $(CORE_LIBS) $(PKG_LIBS) $(LDLIBS)

test: $(TARGET) $(DAEMON_TARGET)
	$(TEST_ENV) ./tests/run.sh "$(abspath $(TARGET))" "$(abspath $(DAEMON_TARGET))"

install: $(TARGET)
	install -D -m 0755 "$(TARGET)" "$(DESTDIR)$(BINDIR)/synapse-continuity"
	install -D -m 0755 "$(DAEMON_TARGET)" "$(DESTDIR)$(BINDIR)/synapse-continuityd"
	install -D -m 0644 README.md "$(DESTDIR)$(DATADIR)/doc/synapse-continuity/README.md"
	install -D -m 0644 CHANGELOG.md "$(DESTDIR)$(DATADIR)/doc/synapse-continuity/CHANGELOG.md"
	install -D -m 0644 docs/architecture.md "$(DESTDIR)$(DATADIR)/doc/synapse-continuity/architecture.md"
	install -D -m 0644 docs/json-contracts.md "$(DESTDIR)$(DATADIR)/doc/synapse-continuity/json-contracts.md"
	install -D -m 0644 LICENSE "$(DESTDIR)$(DATADIR)/licenses/synapse-continuity/LICENSE"

clean:
	rm -rf "$(BUILD_DIR)"

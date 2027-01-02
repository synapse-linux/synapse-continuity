# SPDX-License-Identifier: MIT
CC ?= cc
CXX ?= c++
PKG_CONFIG ?= pkg-config
PYTHON ?= python3
PREFIX ?= /usr
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share
LIBDIR ?= $(PREFIX)/lib
INCLUDEDIR ?= $(PREFIX)/include
BUILD_DIR ?= build
BUILD_GUI ?= 0
VERSION := 0.1.0-alpha.1
MOC6 ?= /usr/lib/qt6/moc
RCC6 ?= /usr/lib/qt6/rcc
LRELEASE6 ?= $(shell command -v lrelease6 2>/dev/null || echo /usr/lib/qt6/bin/lrelease)
QMLLINT ?= /usr/lib/qt6/bin/qmllint
QMLTESTRUNNER ?= /usr/lib/qt6/bin/qmltestrunner
TOUCH_GUI_PKGS = Qt6Core Qt6Gui Qt6Qml Qt6Quick Qt6QuickControls2
TOUCH_GUI_CXX_COMPAT := $(if $(findstring clang,$(shell $(CXX) --version 2>/dev/null)),-Wno-c++26-extensions,)
TOUCH_GUI_TARGET = $(BUILD_DIR)/synapse-continuity-touch
TOUCH_GUI_TEST = $(BUILD_DIR)/test-touch-surface-adapter
GUI_QML = gui/ContinuityIcon.qml gui/ContinuityButton.qml gui/ContinuityTextField.qml gui/TouchSurface.qml gui/TouchHostWindow.qml gui/ContinuityPopupContent.qml gui/PanelHostWindow.qml gui/ClipboardPickerWindow.qml

GUI_LOCALES := ar as ast az az_AZ be bg bn ca ca@valencia cs_CZ da de el \
	en_US en_GB eo es es_AR es_MX et eu fa fi_FI fr fur gl he hi hr hu \
	ia id is it_IT ja ka ko lt ml mr nb nl oc pl pt_BR pt_PT ro ru si sk \
	sl sq sr sr@latin sv tg th tr_TR uk uz vi zh_CN zh_TW
GUI_COMPLETE_LOCALES := en_US it_IT
GUI_FALLBACK_LOCALES := $(filter-out $(GUI_COMPLETE_LOCALES),$(GUI_LOCALES))
GUI_COMPLETE_QM := $(addprefix $(BUILD_DIR)/i18n/synapse-continuity_,$(addsuffix .qm,$(GUI_COMPLETE_LOCALES)))
GUI_FALLBACK_QM := $(addprefix $(BUILD_DIR)/i18n/synapse-continuity_,$(addsuffix .qm,$(GUI_FALLBACK_LOCALES)))
GUI_QM := $(GUI_COMPLETE_QM) $(GUI_FALLBACK_QM)
GUI_I18N_QRC := $(BUILD_DIR)/continuity_i18n.qrc
GUI_I18N_RCC := $(BUILD_DIR)/qrc_continuity_i18n.cpp

BASE_CPPFLAGS = -D_FORTIFY_SOURCE=3 -DSYNAPSE_CONTINUITY_VERSION='"$(VERSION)"' -Iinclude
COMPILER_TARGET := $(shell $(CC) -dumpmachine 2>/dev/null)
ifneq ($(filter x86_64%,$(COMPILER_TARGET)),)
TARGET_ARCH := x86_64
TARGET_CFLAGS := -march=x86-64 -mtune=generic
TARGET_LDFLAGS :=
TARGET_ASFLAGS := $(shell $(CC) -c -x c -Wa,-mx86-used-note=yes -o /dev/null /dev/null 2>/dev/null && echo -Wa,-mx86-used-note=yes)
else ifneq ($(filter aarch64%,$(COMPILER_TARGET)),)
TARGET_ARCH := aarch64
TARGET_CFLAGS := -march=armv8-a -mtune=generic -mbranch-protection=standard
TARGET_LDFLAGS := -Wl,-z,max-page-size=65536
TARGET_ASFLAGS :=
else
$(error Unsupported compiler target '$(COMPILER_TARGET)'; supported targets are x86-64 and AArch64)
endif
BASE_CFLAGS = -O2 -g -std=c17 -Wall -Wextra -Wpedantic -Werror -fstack-protector-strong -fPIE $(TARGET_CFLAGS) $(BASE_ASFLAGS)
BASE_LDFLAGS = -Wl,-z,relro,-z,now -pie $(TARGET_LDFLAGS)
BASE_ASFLAGS = $(TARGET_ASFLAGS)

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
MDNS_HEADER = $(shell $(MDNS_PKG_CONFIG) --exists '$(MDNS_REQUIREMENT)' && printf '%s/synapse/mdns.h' "$$($(MDNS_PKG_CONFIG) --variable=includedir synapse-mdns)")
else
MDNS_PKG_CONFIG = env PKG_CONFIG_PATH= PKG_CONFIG_SYSROOT_DIR="$(MDNS_ROOT)" PKG_CONFIG_LIBDIR="$(MDNS_ROOT)$(LIBDIR)/pkgconfig" $(PKG_CONFIG)
TEST_LIBRARY_DIRS += $(MDNS_ROOT)$(LIBDIR)
MDNS_HEADER = $(MDNS_ROOT)$(PREFIX)/include/synapse/mdns.h
endif
MDNS_CFLAGS = $(shell $(MDNS_PKG_CONFIG) --cflags '$(MDNS_REQUIREMENT)')
MDNS_LIBS = $(shell $(MDNS_PKG_CONFIG) --libs '$(MDNS_REQUIREMENT)')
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
INPUT_RUNTIME_PKGS = libei-1.0
INPUT_RUNTIME_CFLAGS = $(shell $(PKG_CONFIG) --cflags $(INPUT_RUNTIME_PKGS))
INPUT_RUNTIME_LIBS = $(shell $(PKG_CONFIG) --libs $(INPUT_RUNTIME_PKGS))
INPUT_EI_TEST_PKGS = libei-1.0 libeis-1.0
INPUT_EI_TEST_CFLAGS = $(shell $(PKG_CONFIG) --cflags $(INPUT_EI_TEST_PKGS))
INPUT_EI_TEST_LIBS = $(shell $(PKG_CONFIG) --libs $(INPUT_EI_TEST_PKGS))
INPUT_EVENT_COMPAT_CFLAGS := $(shell printf '%s\n' '#include <libei.h>' 'int main(void) { enum ei_event_type e = EI_EVENT_PONG; e = EI_EVENT_SYNC; return (int)e; }' | $(CC) $(INPUT_RUNTIME_CFLAGS) -std=c17 -fsyntax-only -x c - >/dev/null 2>&1 && printf '%s' '-DSYNAPSE_HAVE_LIBEI_PONG_SYNC=1')
INPUT_PORTAL_TEST_PKGS = libsystemd
INPUT_PORTAL_TEST_CFLAGS = $(shell $(PKG_CONFIG) --cflags $(INPUT_PORTAL_TEST_PKGS))
INPUT_PORTAL_TEST_LIBS = $(shell $(PKG_CONFIG) --libs $(INPUT_PORTAL_TEST_PKGS))
WAYLAND_SCANNER ?= wayland-scanner

PROTOCOLS = protocols/ext-data-control-v1.xml protocols/wlr-data-control-unstable-v1.xml
GENERATED_HEADERS = $(patsubst protocols/%.xml,$(BUILD_DIR)/gen/%-protocol.h,$(PROTOCOLS))
GENERATED_CODE = $(patsubst protocols/%.xml,$(BUILD_DIR)/gen/%-protocol.c,$(PROTOCOLS))
GEN_OBJECTS = $(patsubst $(BUILD_DIR)/gen/%.c,$(BUILD_DIR)/gen/%.o,$(GENERATED_CODE))
.SECONDARY: $(GENERATED_HEADERS) $(GENERATED_CODE)
SOURCES = src/main.c src/capability_registry.c src/pairing_grants.c src/activity_handoff_v2.c src/file_stream_v2.c src/clipboard_sync_v2.c src/input_topology_v2.c src/agent_automation_v1.c src/inventory.c src/output.c src/state.c src/identity.c src/ipc.c src/input_portal.c src/input_lease.c src/input_ei.c src/input_capture_portal.c src/input_capture_ei.c src/input_session.c src/input_wire.c src/loopback.c src/route.c src/clipboard.c src/discovery.c src/ndiscovery.c src/nadvertise.c src/ntransport.c src/client.c src/device.c src/notify.c src/media.c src/trust.c src/crypto_channel.c src/peer_suite.c src/touch_display.c src/touch_adapter.c src/touch_dashboard.c
DAEMON_SOURCES = src/daemon.c src/capability_registry.c src/pairing_grants.c src/activity_handoff_v2.c src/file_stream_v2.c src/clipboard_sync_v2.c src/input_topology_v2.c src/agent_automation_v1.c src/inventory.c src/output.c src/state.c src/identity.c src/ipc.c src/input_lease.c src/input_ei.c src/input_session.c src/input_wire.c src/loopback.c src/route.c src/clipboard.c src/discovery.c src/ndiscovery.c src/nadvertise.c src/ntransport.c src/device.c src/trust.c src/crypto_channel.c src/peer_suite.c src/touch_display.c src/touch_adapter.c src/touch_dashboard.c
OBJECTS = $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(SOURCES))
DAEMON_OBJECTS = $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(DAEMON_SOURCES))
TARGET = $(BUILD_DIR)/synapse-continuity
DAEMON_TARGET = $(BUILD_DIR)/synapse-continuityd

.PHONY: all gui-all clean test pairing-grants-test activity-handoff-v2-test file-stream-v2-test clipboard-sync-v2-test input-topology-v2-test agent-automation-v1-test mdns-test media-test trust-test suite-test display-test input-lease-test input-ei-test input-ei-capture-test input-wire-test input-native-handshake-test input-receiver-owner-test input-portal-test input-capture-portal-test clipboard-io-test gui-test test-plugin-manifest test-i18n build-directory-test check-mdns check-input-runtime check-input-ei check-input-portal install isa-check gate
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

check-input-runtime:
	@$(PKG_CONFIG) --exists $(INPUT_RUNTIME_PKGS) || { echo 'libei-1.0 development metadata is required for the input receiver daemon' >&2; exit 1; }

$(BUILD_DIR)/input_ei.o: src/input_ei.c src/input_ei.h src/input_lease.h src/continuity_internal.h $(MDNS_HEADER) $(GENERATED_HEADERS) | $(BUILD_DIR) check-mdns check-input-runtime
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(CORE_CFLAGS) $(MDNS_CFLAGS) $(PKG_CFLAGS) $(INPUT_RUNTIME_CFLAGS) -I"$(BUILD_DIR)/gen" -c -o "$@" "$<"

$(BUILD_DIR)/input_capture_ei.o: src/input_capture_ei.c src/input_capture_ei.h src/input_ei.h src/input_lease.h src/continuity_internal.h $(MDNS_HEADER) $(GENERATED_HEADERS) | $(BUILD_DIR) check-mdns check-input-runtime
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(CORE_CFLAGS) $(MDNS_CFLAGS) $(PKG_CFLAGS) $(INPUT_RUNTIME_CFLAGS) $(INPUT_EVENT_COMPAT_CFLAGS) -I"$(BUILD_DIR)/gen" -c -o "$@" "$<"

$(BUILD_DIR)/input_capture_portal.o: src/input_capture_portal.c src/input_capture_portal.h src/continuity_internal.h $(MDNS_HEADER) $(GENERATED_HEADERS) | $(BUILD_DIR) check-mdns
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(CORE_CFLAGS) $(MDNS_CFLAGS) $(PKG_CFLAGS) -I"$(BUILD_DIR)/gen" -c -o "$@" "$<"

$(BUILD_DIR)/%.o: src/%.c src/continuity_internal.h src/trust.h src/crypto_channel.h src/peer_suite.h src/touch_display.h src/touch_adapter.h src/touch_dashboard.h src/capability_registry.h src/pairing_grants.h include/synapse/continuity_handoff_sdk.h src/file_stream_v2.h src/clipboard_sync_v2.h src/input_topology_v2.h src/agent_automation_v1.h $(MDNS_HEADER) $(GENERATED_HEADERS) | $(BUILD_DIR) check-mdns
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(CORE_CFLAGS) $(MDNS_CFLAGS) $(PKG_CFLAGS) -I"$(BUILD_DIR)/gen" -c -o "$@" "$<"

$(TARGET): $(OBJECTS) $(GEN_OBJECTS)
	$(CC) -o "$@" $(OBJECTS) $(GEN_OBJECTS) $(BASE_LDFLAGS) $(LDFLAGS) $(CORE_LIBS) $(MDNS_LIBS) $(PKG_LIBS) $(INPUT_RUNTIME_LIBS) $(LDLIBS)

$(DAEMON_TARGET): $(DAEMON_OBJECTS) $(GEN_OBJECTS)
	$(CC) -o "$@" $(DAEMON_OBJECTS) $(GEN_OBJECTS) $(BASE_LDFLAGS) $(LDFLAGS) $(CORE_LIBS) $(MDNS_LIBS) $(PKG_LIBS) $(INPUT_RUNTIME_LIBS) $(LDLIBS)

# Mechanical fixtures belong to the independent library. Continuity retains
# only its own policy projection over test-supplied neutral API observations.
$(BUILD_DIR)/mdns-policy: tests/mdns-policy.c src/continuity_internal.h $(MDNS_HEADER) $(BUILD_DIR)/ndiscovery.o $(BUILD_DIR)/nadvertise.o $(BUILD_DIR)/identity.o
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(CORE_CFLAGS) $(MDNS_CFLAGS) -Isrc -o "$@" tests/mdns-policy.c $(BUILD_DIR)/ndiscovery.o $(BUILD_DIR)/nadvertise.o $(BUILD_DIR)/identity.o $(BASE_LDFLAGS) $(LDFLAGS) $(CORE_LIBS) $(shell $(PKG_CONFIG) --libs libsystemd)

mdns-test: $(BUILD_DIR)/mdns-policy
	$(TEST_ENV) "$(BUILD_DIR)/mdns-policy"

$(BUILD_DIR)/mpris-fixture: tests/mpris-fixture.c | $(BUILD_DIR)
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(shell $(PKG_CONFIG) --cflags libsystemd) -o "$@" "$<" $(BASE_LDFLAGS) $(LDFLAGS) $(shell $(PKG_CONFIG) --libs libsystemd)

media-test: $(TARGET) $(BUILD_DIR)/mpris-fixture | check-mdns
	$(TEST_ENV) bash tests/media-inventory.sh "$(abspath $(TARGET))" "$(abspath $(BUILD_DIR)/mpris-fixture)"

trust-test: $(TARGET) $(DAEMON_TARGET)
	$(TEST_ENV) python3 -B tests/trust-crypto-run.py --bin "$(abspath $(TARGET))" --daemon "$(abspath $(DAEMON_TARGET))" -v

suite-test: $(TARGET) $(DAEMON_TARGET)
	$(TEST_ENV) python3 -B tests/desktop-suite-run.py --bin "$(abspath $(TARGET))" --daemon "$(abspath $(DAEMON_TARGET))" -v

display-test: $(TARGET)
	$(TEST_ENV) python3 -B tests/touch-display-run.py --bin "$(abspath $(TARGET))" -v

$(BUILD_DIR)/input-lease-test: tests/input-lease.c src/input_lease.c src/input_lease.h | $(BUILD_DIR)
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) -Isrc -o "$@" tests/input-lease.c src/input_lease.c $(BASE_LDFLAGS) $(LDFLAGS) $(LDLIBS)

input-lease-test: $(BUILD_DIR)/input-lease-test
	"$(BUILD_DIR)/input-lease-test"

check-input-ei:
	@$(PKG_CONFIG) --exists $(INPUT_EI_TEST_PKGS) || { echo 'libei-1.0 and libeis-1.0 development metadata are required for input backend tests' >&2; exit 1; }

$(BUILD_DIR)/input-ei-test: tests/input-ei.c src/input_ei.c src/input_ei.h src/input_lease.c src/input_lease.h src/input_session.c src/input_session.h src/input_wire.c src/input_wire.h src/ipc.c src/continuity_internal.h $(MDNS_HEADER) | $(BUILD_DIR) check-input-ei check-mdns
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(INPUT_EI_TEST_CFLAGS) $(MDNS_CFLAGS) -Isrc -o "$@" tests/input-ei.c src/input_ei.c src/input_lease.c src/input_session.c src/input_wire.c src/ipc.c $(BASE_LDFLAGS) $(LDFLAGS) $(INPUT_EI_TEST_LIBS) $(LDLIBS)

input-ei-test: $(BUILD_DIR)/input-ei-test
	"$(BUILD_DIR)/input-ei-test"

$(BUILD_DIR)/input-ei-capture-test: tests/input-ei-capture.c src/input_capture_ei.c src/input_capture_ei.h src/input_ei.h src/input_lease.c src/input_lease.h src/input_wire.c src/input_wire.h src/ipc.c src/continuity_internal.h $(MDNS_HEADER) | $(BUILD_DIR) check-input-ei check-mdns
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(INPUT_EI_TEST_CFLAGS) $(INPUT_EVENT_COMPAT_CFLAGS) $(MDNS_CFLAGS) -Isrc -o "$@" tests/input-ei-capture.c src/input_capture_ei.c src/input_lease.c src/input_wire.c src/ipc.c $(BASE_LDFLAGS) $(LDFLAGS) $(INPUT_EI_TEST_LIBS) $(LDLIBS)

input-ei-capture-test: $(BUILD_DIR)/input-ei-capture-test
	"$(BUILD_DIR)/input-ei-capture-test"

$(BUILD_DIR)/input-wire-test: tests/input-wire.c src/input_wire.c src/input_wire.h src/input_ei.h src/ipc.c src/continuity_internal.h $(MDNS_HEADER) | $(BUILD_DIR) check-mdns
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(MDNS_CFLAGS) -Isrc -o "$@" tests/input-wire.c src/input_wire.c src/ipc.c $(BASE_LDFLAGS) $(LDFLAGS) $(LDLIBS)

input-wire-test: $(BUILD_DIR)/input-wire-test
	"$(BUILD_DIR)/input-wire-test"

$(BUILD_DIR)/input-native-handshake-test: tests/input-native-handshake.c $(OBJECTS) $(GEN_OBJECTS) | $(BUILD_DIR) check-input-runtime
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(CORE_CFLAGS) $(PKG_CFLAGS) $(MDNS_CFLAGS) $(INPUT_RUNTIME_CFLAGS) -Isrc -pthread -o "$@" tests/input-native-handshake.c $(filter-out $(BUILD_DIR)/main.o,$(OBJECTS)) $(GEN_OBJECTS) $(BASE_LDFLAGS) $(LDFLAGS) $(CORE_LIBS) $(PKG_LIBS) $(MDNS_LIBS) $(INPUT_RUNTIME_LIBS) -pthread $(LDLIBS)

input-native-handshake-test: $(BUILD_DIR)/input-native-handshake-test
	$(TEST_ENV) "$(BUILD_DIR)/input-native-handshake-test"

$(BUILD_DIR)/input-receiver-owner-test: tests/input-receiver-owner.c $(OBJECTS) $(GEN_OBJECTS) | $(BUILD_DIR) check-input-runtime
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(CORE_CFLAGS) $(MDNS_CFLAGS) $(PKG_CFLAGS) $(INPUT_RUNTIME_CFLAGS) -Isrc -pthread -o "$@" tests/input-receiver-owner.c $(filter-out $(BUILD_DIR)/main.o,$(OBJECTS)) $(GEN_OBJECTS) $(BASE_LDFLAGS) $(LDFLAGS) $(CORE_LIBS) $(PKG_LIBS) $(MDNS_LIBS) $(INPUT_RUNTIME_LIBS) -pthread $(LDLIBS)

input-receiver-owner-test: $(BUILD_DIR)/input-receiver-owner-test

check-input-portal:
	@$(PKG_CONFIG) --exists $(INPUT_PORTAL_TEST_PKGS) || { echo 'libsystemd development metadata is required for portal tests' >&2; exit 1; }
	@command -v dbus-run-session >/dev/null || { echo 'dbus-run-session is required for portal tests' >&2; exit 1; }

$(BUILD_DIR)/input-portal-test: tests/input-portal.c src/input_portal.c src/input_portal.h | $(BUILD_DIR)
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(INPUT_PORTAL_TEST_CFLAGS) -Isrc -pthread -o "$@" tests/input-portal.c src/input_portal.c $(BASE_LDFLAGS) $(LDFLAGS) $(INPUT_PORTAL_TEST_LIBS) -pthread $(LDLIBS)

input-portal-test: $(BUILD_DIR)/input-portal-test
	dbus-run-session -- "$(BUILD_DIR)/input-portal-test"

$(BUILD_DIR)/input-capture-portal-test: tests/input-capture-portal.c src/input_capture_portal.c src/input_capture_portal.h | $(BUILD_DIR)
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(INPUT_PORTAL_TEST_CFLAGS) -Isrc -pthread -o "$@" tests/input-capture-portal.c src/input_capture_portal.c $(BASE_LDFLAGS) $(LDFLAGS) $(INPUT_PORTAL_TEST_LIBS) -pthread $(LDLIBS)

input-capture-portal-test: $(BUILD_DIR)/input-capture-portal-test
	dbus-run-session -- "$(BUILD_DIR)/input-capture-portal-test"

# Link only the retained clipboard I/O helpers; discarded sections keep the
# unit test independent of the core and mDNS runtime APIs.
$(BUILD_DIR)/clipboard-io-test: tests/clipboard-io.c src/clipboard.c src/continuity_internal.h $(MDNS_HEADER) $(GENERATED_HEADERS) $(GEN_OBJECTS) | $(BUILD_DIR) check-mdns
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) -ffunction-sections -fdata-sections $(MDNS_CFLAGS) $(PKG_CFLAGS) -Isrc -I"$(BUILD_DIR)/gen" -o "$@" tests/clipboard-io.c src/clipboard.c $(GEN_OBJECTS) $(BASE_LDFLAGS) $(LDFLAGS) -Wl,--gc-sections -Wl,--wrap=read -Wl,--wrap=write -Wl,--wrap=__read_chk -Wl,--wrap=__write_chk $(PKG_LIBS) $(LDLIBS)

clipboard-io-test: $(BUILD_DIR)/clipboard-io-test
	$(TEST_ENV) "$(BUILD_DIR)/clipboard-io-test"

$(GUI_COMPLETE_QM): $(BUILD_DIR)/i18n/%.qm: gui/i18n/%.ts | $(BUILD_DIR)
	install -d -m 0755 "$(BUILD_DIR)/i18n"
	"$(LRELEASE6)" -silent -fail-on-unfinished -fail-on-invalid "$<" -qm "$@"

$(GUI_FALLBACK_QM): $(BUILD_DIR)/i18n/synapse-continuity_%.qm: gui/i18n/locales.txt gui/i18n/synapse-continuity_en_US.ts tools/generate-fallback-catalog.py | $(BUILD_DIR)
	install -d -m 0755 "$(BUILD_DIR)/i18n/ts"
	"$(PYTHON)" -I -B tools/generate-fallback-catalog.py --locale "$*" \
		--base gui/i18n/synapse-continuity_en_US.ts \
		--output "$(BUILD_DIR)/i18n/ts/synapse-continuity_$*.ts"
	"$(LRELEASE6)" -silent -fail-on-invalid "$(BUILD_DIR)/i18n/ts/synapse-continuity_$*.ts" -qm "$@"

$(GUI_I18N_QRC): gui/i18n/locales.txt $(GUI_QM) | $(BUILD_DIR)
	install -d -m 0755 "$(BUILD_DIR)/i18n"
	cp gui/i18n/locales.txt "$(BUILD_DIR)/i18n/locales.txt"
	{ printf '%s\n' '<!DOCTYPE RCC><RCC version="1.0"><qresource prefix="/i18n">'; \
	  printf '%s\n' '<file alias="locales.txt">i18n/locales.txt</file>'; \
	  for locale in $(GUI_LOCALES); do \
	    printf '%s\n' "<file alias=\"synapse-continuity_$${locale}.qm\">i18n/synapse-continuity_$${locale}.qm</file>"; \
	  done; \
	  printf '%s\n' '</qresource></RCC>'; } >"$@"

$(GUI_I18N_RCC): $(GUI_I18N_QRC) | $(BUILD_DIR)
	"$(RCC6)" -name continuity_i18n "$<" -o "$@"

$(BUILD_DIR)/moc_localization.cpp: gui/localization.h | $(BUILD_DIR)
	"$(MOC6)" gui/localization.h -o "$@"

$(BUILD_DIR)/moc_theme.cpp: gui/theme.h | $(BUILD_DIR)
	"$(MOC6)" gui/theme.h -o "$@"

$(BUILD_DIR)/moc_touch_surface_adapter.cpp: gui/touch_surface_adapter.h | $(BUILD_DIR)
	"$(MOC6)" gui/touch_surface_adapter.h -o "$@"

$(BUILD_DIR)/qrc_touch_surface.cpp: gui/touch_surface.qrc $(GUI_QML) gui/plugin.json | $(BUILD_DIR)
	"$(RCC6)" -name touch_surface gui/touch_surface.qrc -o "$@"

$(TOUCH_GUI_TARGET): gui/main.cpp gui/localization.cpp gui/localization.h gui/theme.cpp gui/theme.h gui/touch_surface_adapter.cpp gui/touch_surface_adapter.h $(BUILD_DIR)/moc_localization.cpp $(BUILD_DIR)/moc_theme.cpp $(BUILD_DIR)/moc_touch_surface_adapter.cpp $(BUILD_DIR)/qrc_touch_surface.cpp $(GUI_I18N_RCC) | $(BUILD_DIR)
	$(CXX) -D_FORTIFY_SOURCE=3 -O2 -g -std=c++20 -Wall -Wextra -Wpedantic -Werror $(TOUCH_GUI_CXX_COMPAT) $(CXXFLAGS) -fstack-protector-strong -fPIC $(TARGET_CFLAGS) -Igui $$($(PKG_CONFIG) --cflags $(TOUCH_GUI_PKGS)) \
		-o "$@" gui/main.cpp gui/localization.cpp gui/theme.cpp gui/touch_surface_adapter.cpp "$(BUILD_DIR)/moc_localization.cpp" "$(BUILD_DIR)/moc_theme.cpp" "$(BUILD_DIR)/moc_touch_surface_adapter.cpp" "$(BUILD_DIR)/qrc_touch_surface.cpp" "$(GUI_I18N_RCC)" \
		$(BASE_LDFLAGS) $(LDFLAGS) $$($(PKG_CONFIG) --libs $(TOUCH_GUI_PKGS)) $(LDLIBS)

gui-all: $(TOUCH_GUI_TARGET)

$(BUILD_DIR)/test_touch_surface_adapter.moc: tests/test_touch_surface_adapter.cpp | $(BUILD_DIR)
	"$(MOC6)" tests/test_touch_surface_adapter.cpp -o "$@"

$(TOUCH_GUI_TEST): tests/test_touch_surface_adapter.cpp gui/localization.cpp gui/localization.h gui/theme.cpp gui/theme.h gui/touch_surface_adapter.cpp gui/touch_surface_adapter.h $(BUILD_DIR)/moc_localization.cpp $(BUILD_DIR)/moc_theme.cpp $(BUILD_DIR)/moc_touch_surface_adapter.cpp $(GUI_I18N_RCC) $(BUILD_DIR)/test_touch_surface_adapter.moc | $(BUILD_DIR)
	$(CXX) -D_FORTIFY_SOURCE=3 -O2 -g -std=c++20 -Wall -Wextra -Werror $(TOUCH_GUI_CXX_COMPAT) $(CXXFLAGS) -fstack-protector-strong -fPIC $(TARGET_CFLAGS) -Igui -I"$(BUILD_DIR)" $$($(PKG_CONFIG) --cflags Qt6Core Qt6Gui Qt6Test) \
		-o "$@" gui/localization.cpp gui/theme.cpp gui/touch_surface_adapter.cpp "$(BUILD_DIR)/moc_localization.cpp" "$(BUILD_DIR)/moc_theme.cpp" "$(BUILD_DIR)/moc_touch_surface_adapter.cpp" "$(GUI_I18N_RCC)" tests/test_touch_surface_adapter.cpp \
		$(BASE_LDFLAGS) $(LDFLAGS) $$($(PKG_CONFIG) --libs Qt6Core Qt6Gui Qt6Test) $(LDLIBS)

test-plugin-manifest:
	"$(PYTHON)" -I -B tests/test-plugin-manifest.py

test-i18n:
	"$(PYTHON)" -I -B tools/check-i18n.py

# M04 pairing/QR/grants regression test. When the system libqrencode is present it is
# used ONLY as an independent test oracle for the QR encoder; it is never linked into
# shipped binaries.
QR_ORACLE_LIBS := $(shell $(PKG_CONFIG) --exists libqrencode 2>/dev/null && $(PKG_CONFIG) --libs libqrencode)
QR_ORACLE_CFLAGS := $(if $(strip $(QR_ORACLE_LIBS)),-DSC_QR_ORACLE $(shell $(PKG_CONFIG) --cflags libqrencode),)
$(BUILD_DIR)/pairing-grants-test: tests/pairing-grants.c src/pairing_grants.c src/pairing_grants.h | $(BUILD_DIR)
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(QR_ORACLE_CFLAGS) -Isrc -o "$@" tests/pairing-grants.c src/pairing_grants.c $(BASE_LDFLAGS) $(LDFLAGS) $(QR_ORACLE_LIBS) $(LDLIBS)

pairing-grants-test: $(BUILD_DIR)/pairing-grants-test
	"$(BUILD_DIR)/pairing-grants-test"

$(BUILD_DIR)/activity-handoff-v2-test: tests/activity-handoff-v2.c src/activity_handoff_v2.c include/synapse/continuity_handoff_sdk.h | $(BUILD_DIR)
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) -Isrc -o "$@" tests/activity-handoff-v2.c src/activity_handoff_v2.c $(BASE_LDFLAGS) $(LDFLAGS) $(LDLIBS)

activity-handoff-v2-test: $(BUILD_DIR)/activity-handoff-v2-test
	"$(BUILD_DIR)/activity-handoff-v2-test"

$(BUILD_DIR)/file-stream-v2-test: tests/file-stream-v2.c src/file_stream_v2.c src/activity_handoff_v2.c src/file_stream_v2.h include/synapse/continuity_handoff_sdk.h | $(BUILD_DIR)
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) -Isrc -o "$@" tests/file-stream-v2.c src/file_stream_v2.c src/activity_handoff_v2.c $(BASE_LDFLAGS) $(LDFLAGS) $(LDLIBS)

$(BUILD_DIR)/clipboard-sync-v2-test: tests/clipboard-sync-v2.c src/clipboard_sync_v2.c src/activity_handoff_v2.c src/clipboard_sync_v2.h include/synapse/continuity_handoff_sdk.h | $(BUILD_DIR)
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) -Isrc -o "$@" tests/clipboard-sync-v2.c src/clipboard_sync_v2.c src/activity_handoff_v2.c $(BASE_LDFLAGS) $(LDFLAGS) $(LDLIBS)

clipboard-sync-v2-test: $(BUILD_DIR)/clipboard-sync-v2-test
	"$(BUILD_DIR)/clipboard-sync-v2-test"

file-stream-v2-test: $(BUILD_DIR)/file-stream-v2-test
	"$(BUILD_DIR)/file-stream-v2-test"

$(BUILD_DIR)/input-topology-v2-test: tests/input-topology-v2.c src/input_topology_v2.c src/input_topology_v2.h | $(BUILD_DIR)
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) -Isrc -o "$@" tests/input-topology-v2.c src/input_topology_v2.c $(BASE_LDFLAGS) $(LDFLAGS) -lm $(LDLIBS)

input-topology-v2-test: $(BUILD_DIR)/input-topology-v2-test
	"$(BUILD_DIR)/input-topology-v2-test"

$(BUILD_DIR)/agent-automation-v1-test: tests/agent-automation-v1.c src/agent_automation_v1.c src/agent_automation_v1.h src/pairing_grants.c src/pairing_grants.h | $(BUILD_DIR)
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) -Isrc -o "$@" tests/agent-automation-v1.c src/agent_automation_v1.c src/pairing_grants.c $(BASE_LDFLAGS) $(LDFLAGS) $(LDLIBS)

agent-automation-v1-test: $(BUILD_DIR)/agent-automation-v1-test
	"$(BUILD_DIR)/agent-automation-v1-test"

OFFSCREEN_GUI_ENV = DISPLAY= WAYLAND_DISPLAY= QT_QPA_PLATFORM=offscreen QT_QPA_OFFSCREEN_NO_GLX=1 QT_QUICK_BACKEND=software

gui-test: test-plugin-manifest test-i18n $(TARGET) $(DAEMON_TARGET) $(TOUCH_GUI_TARGET) $(TOUCH_GUI_TEST)
	"$(QMLLINT)" --max-warnings 0 $(GUI_QML) tests/qml/tst_continuity_plugin_lifecycle.qml
	$(TEST_ENV) $(OFFSCREEN_GUI_ENV) SYNAPSE_TEST_CLI_BIN="$(abspath $(TARGET))" SYNAPSE_TEST_DAEMON_BIN="$(abspath $(DAEMON_TARGET))" SYNAPSE_TEST_EXAMPLE_PROFILE="$(abspath examples/dashboards/mmorpg-companion.json)" "$(TOUCH_GUI_TEST)"
	$(OFFSCREEN_GUI_ENV) "$(QMLTESTRUNNER)" -translation "$(BUILD_DIR)/i18n/synapse-continuity_en_US.qm" -input tests/qml/tst_continuity_plugin_lifecycle.qml
	$(TEST_ENV) $(OFFSCREEN_GUI_ENV) "$(TOUCH_GUI_TARGET)" --backend "$(abspath $(TARGET))" --surface touch --locale en_US --smoke-exit
	$(TEST_ENV) $(OFFSCREEN_GUI_ENV) "$(TOUCH_GUI_TARGET)" --backend "$(abspath $(TARGET))" --surface panel --locale it_IT --smoke-exit
	$(TEST_ENV) $(OFFSCREEN_GUI_ENV) "$(TOUCH_GUI_TARGET)" --backend "$(abspath $(TARGET))" --surface panel --locale ar --smoke-exit
	$(TEST_ENV) $(OFFSCREEN_GUI_ENV) "$(TOUCH_GUI_TARGET)" --backend "$(abspath $(TARGET))" --surface clipboard --locale it_IT --smoke-exit

# Copy only source inputs into an owned temporary directory, never lib sources.
build-directory-test: | check-mdns
	CORE_ROOT="$(CORE_ROOT)" MDNS_ROOT="$(MDNS_ROOT)" CC="$(CC)" BASE_CFLAGS="$(BASE_CFLAGS)" BASE_ASFLAGS="$(BASE_ASFLAGS)" BASE_LDFLAGS="$(BASE_LDFLAGS)" CFLAGS="$(CFLAGS)" CPPFLAGS="$(CPPFLAGS)" LDFLAGS="$(LDFLAGS)" $(TEST_ENV) python3 -I -B tests/build-directory.py

test: $(TARGET) $(DAEMON_TARGET) $(BUILD_DIR)/mdns-policy $(BUILD_DIR)/clipboard-io-test build-directory-test pairing-grants-test activity-handoff-v2-test file-stream-v2-test clipboard-sync-v2-test input-topology-v2-test agent-automation-v1-test input-lease-test input-ei-test input-ei-capture-test input-wire-test input-native-handshake-test input-receiver-owner-test input-portal-test input-capture-portal-test media-test trust-test display-test suite-test | check-mdns
	$(TEST_ENV) "$(BUILD_DIR)/mdns-policy"
	$(TEST_ENV) "$(BUILD_DIR)/clipboard-io-test"
	$(TEST_ENV) ./tests/run.sh "$(abspath $(TARGET))" "$(abspath $(DAEMON_TARGET))" "$(abspath $(BUILD_DIR)/input-receiver-owner-test)"

install: $(TARGET) $(DAEMON_TARGET) $(if $(filter 1,$(BUILD_GUI)),$(TOUCH_GUI_TARGET) $(GUI_QM))
	install -D -m 0755 "$(TARGET)" "$(DESTDIR)$(BINDIR)/synapse-continuity"
	install -D -m 0755 "$(DAEMON_TARGET)" "$(DESTDIR)$(BINDIR)/synapse-continuityd"
	install -D -m 0644 include/synapse/continuity_handoff_sdk.h "$(DESTDIR)$(INCLUDEDIR)/synapse/continuity_handoff_sdk.h"
	install -D -m 0644 data/synapse-continuity-share.desktop "$(DESTDIR)$(DATADIR)/applications/synapse-continuity-share.desktop"
ifeq ($(BUILD_GUI),1)
	install -D -m 0755 "$(TOUCH_GUI_TARGET)" "$(DESTDIR)$(BINDIR)/synapse-continuity-touch"
	install -D -m 0644 gui/plugin.json "$(DESTDIR)$(DATADIR)/synapse/plugins/synapse-continuity/plugin.json"
	for catalog in $(GUI_QM); do \
		install -D -m 0644 "$$catalog" "$(DESTDIR)$(DATADIR)/synapse-continuity/i18n/$${catalog##*/}"; \
	done
endif
	install -D -m 0644 README.md "$(DESTDIR)$(DATADIR)/doc/synapse-continuity/README.md"
	install -D -m 0644 CHANGELOG.md "$(DESTDIR)$(DATADIR)/doc/synapse-continuity/CHANGELOG.md"
	install -D -m 0644 docs/architecture.md "$(DESTDIR)$(DATADIR)/doc/synapse-continuity/architecture.md"
	install -D -m 0644 docs/json-contracts.md "$(DESTDIR)$(DATADIR)/doc/synapse-continuity/json-contracts.md"
	install -D -m 0644 docs/input-sharing-protocol.md "$(DESTDIR)$(DATADIR)/doc/synapse-continuity/input-sharing-protocol.md"
	install -D -m 0644 LICENSE "$(DESTDIR)$(DATADIR)/licenses/synapse-continuity/LICENSE"

clean:
	rm -rf "$(BUILD_DIR)"

gate: isa-check

isa-check: all
	@set -eu; for target in "$(TARGET)" "$(DAEMON_TARGET)"; do \
	  if [ "$(TARGET_ARCH)" = x86_64 ]; then \
	    note=$$(readelf -n "$$target" 2>/dev/null | sed -n 's/.*x86 ISA needed: //p' | head -1); \
	    if [ "$$note" != x86-64-baseline ]; then \
	      echo "ISA gate failed for $$target: x86 ISA needed=$$note" >&2; \
	      echo 'build this artifact on the target image or in a neutral container' >&2; \
	      exit 1; \
	    fi; \
	    echo "ISA gate: $$target is x86-64-baseline"; \
	  else \
	    header=$$(LC_ALL=C readelf -hW "$$target"); \
	    printf '%s\n' "$$header" | grep -Eq 'Class:[[:space:]]+ELF64' || { echo "target gate failed: $$target is not ELF64" >&2; exit 1; }; \
	    printf '%s\n' "$$header" | grep -Fq 'little endian' || { echo "target gate failed: $$target is not little-endian" >&2; exit 1; }; \
	    printf '%s\n' "$$header" | grep -Eq 'Machine:[[:space:]]+AArch64' || { echo "target gate failed: $$target is not AArch64" >&2; exit 1; }; \
	    case ' $(BASE_CFLAGS) ' in *' -march=armv8-a '*) ;; *) echo "target gate failed: $$target lacks armv8-a compiler flags" >&2; exit 1;; esac; \
	    case ' $(BASE_CFLAGS) ' in *' -mtune=generic '*) ;; *) echo "target gate failed: $$target lacks generic tune flags" >&2; exit 1;; esac; \
	    echo "target gate: $$target is ELF64 little-endian AArch64; requested armv8-a/generic flags (not exhaustive ISA proof)"; \
	  fi; \
	done

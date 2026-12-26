// SPDX-License-Identifier: MIT
workspace "Synapse Continuity" "C4 architecture model for Synapse Continuity (0.1.0-alpha.1, baseline develop@7b04dba)." {

    model {
        operator = person "Operator / User" "Invokes synapse-continuity CLI, grants explicit consent for transfers/messages, and uses the Wayland desktop seat."

        waylandCompositor = softwareSystem "Wayland Compositor" "Desktop Wayland seat exposing ext-data-control-v1 (primary) and wlr-data-control-unstable-v1 (compatibility)." "External"
        sessionServices = softwareSystem "Desktop Session Services" "User D-Bus services: org.freedesktop.Notifications, org.kde.kdeconnect (read-only), and systemd --user (Deskflow unit status)." "External"
        avahiDaemon = softwareSystem "Avahi mDNS Daemon" "System mDNS/DNS-SD responder for _synapse-continuity._tcp discovery and publication, accessed solely via libsynapse-mdns." "External"
        remotePeer = softwareSystem "Remote Synapse Peer" "Another Synapse host running synapse-continuityd over opt-in plaintext TCP (trust: unattested, originProven: false pending Phase 4 crypto)." "Unattested"

        libsynapseCore = softwareSystem "libsynapse-core" "First-party C17 core library providing JSON string escaping and bounded file helpers." "SynapseLib"
        libsynapseMdns = softwareSystem "libsynapse-mdns (API v1)" "First-party C17 mDNS library (SONAME libsynapse-mdns.so.1) owning Avahi browse/publish/retry mechanics." "SynapseLib"

        continuity = softwareSystem "Synapse Continuity" "First-party C17 capability broker and CLI session helper owning Continuity contracts, safety policy, and state." {
            cli = container "synapse-continuity (CLI & Session Helper)" "Thin C17 CLI, interactive consent prompt, local session notification presenter, and direct/broker client." "C17 Executable" {
                cliMain = component "CLI Router & Consent" "Parses subcommands, enforces --format text|json, validates tokens/MIME, collects [y/N] consent." "src/main.c"
                cliClient = component "Broker IPC Client" "Connects to AF_UNIX socket, sends SC1\\0 versioned messages and sealed memfd descriptors via SCM_RIGHTS." "src/client.c"
                cliNotify = component "Session Notification Helper" "Calls org.freedesktop.Notifications over user D-Bus; compiled into CLI only." "src/notify.c"
                cliOutput = component "Contract Emitters" "Emits deterministic en_US text and synapse.continuity.*/v1 JSON." "src/output.c"
            }

            broker = container "synapse-continuityd (Policy Broker)" "Long-lived C17 daemon owning canonical state, 0600 payload spool, AF_UNIX dispatch, opt-in TCP listener, and persistent mDNS publication." "C17 Daemon" {
                daemonLoop = component "Event Loop & Dispatcher" "poll() loop over AF_UNIX + opt-in TCP sockets; verifies SO_PEERCRED uid; dispatches versioned commands." "src/daemon.c"
                ipcCore = component "Framed IPC & memfd Validator" "SC1\\0 framing, SCM_RIGHTS FD passing, F_SEAL_WRITE|F_SEAL_SHRINK memfd validation, JSON envelope scanner." "src/ipc.c"
                stateStore = component "Canonical State Manager" "Atomic revisioned mode-0600 state.json persistence (peers, leases, plans, transfers, messages, peer_status)." "src/state.c"
                clipboardBackend = component "Wayland Clipboard Backend" "ext-data-control-v1 primary + wlr-data-control-unstable-v1 adapter; verifies compositor retention." "src/clipboard.c"
                nativeTransport = component "Native TCP Peer Transport" "Bounded handshake, self-loop suppression, 64 KiB framed chunks (<= 8 MiB), 5 s IO / 10 s accept timeouts." "src/ntransport.c"
                discoveryFacade = component "Discovery & Advertise Policy" "KDE Connect read-only D-Bus + libsynapse-mdns policy projection, IPv4 preference, self-filtering." "src/discovery.c, src/ndiscovery.c, src/nadvertise.c"
                routeEngine = component "Lease & Route Engine" "Exclusive leases per peer/capability/direction; revisioned plan/apply/rollback with 300 s TTL." "src/route.c"
                identityDevice = component "Identity & Device Probe" "Machine-ID peer-<16-hex> derivation and read-only host telemetry (/proc, /sys, os-release)." "src/identity.c, src/device.c"
            }

            stateFiles = container "Canonical State & Spool" "Per-user runtime directory holding state.json (0600), pending transfer spools (0600), and continuity.sock (0700)." "POSIX Filesystem (XDG_RUNTIME_DIR)"
        }

        // System Context relationships
        operator -> continuity "Queries inventory, exchanges clipboard/files/messages, confirms consent"
        continuity -> waylandCompositor "Reads/writes clipboard via ext-data-control-v1 (wlr compat) and sealed memfd"
        continuity -> sessionServices "Probes KDE Connect/Deskflow read-only; presents inbox notifications (CLI only)"
        continuity -> libsynapseCore "Escapes untrusted JSON strings and reads bounded files"
        continuity -> libsynapseMdns "Browses and advertises _synapse-continuity._tcp (API major 1)"
        libsynapseMdns -> avahiDaemon "Performs Avahi client/entry-group mDNS operations"
        continuity -> remotePeer "Exchanges framed payloads, messages, and device status over opt-in plaintext TCP (unattested)"
        remotePeer -> continuity "Delivers inbound TCP payloads to opt-in --tcp-port listener (unattested)"

        // Container relationships
        operator -> cli "Invokes CLI commands and confirms [y/N] prompts"
        cli -> broker "Sends SC1\\0 requests + sealed memfd (AF_UNIX, SO_PEERCRED, SCM_RIGHTS)"
        cli -> sessionServices "Presents desktop notifications via org.freedesktop.Notifications"
        cli -> waylandCompositor "Performs direct clipboard probe/read/write when broker is absent"
        cli -> remotePeer "Sends files, messages, or device status (ntransport send)"
        cli -> stateFiles "Reads state for display; direct fallback writes only when broker is absent"
        broker -> stateFiles "Atomically writes canonical state.json (0600) and spools inbound payloads (0600)"
        broker -> waylandCompositor "Applies consented transfers and --via-broker clipboard writes; verifies retention"
        broker -> libsynapseMdns "Maintains persistent _synapse-continuity._tcp publication and browses peers"
        broker -> libsynapseCore "Uses synapse_json_string and bounded file helpers"
        cli -> libsynapseCore "Uses synapse_json_string and bounded file helpers"
        cli -> libsynapseMdns "Checks API major at startup; browses/advertises peers"
        broker -> sessionServices "Reads KDE Connect paired devices and Deskflow systemd unit state (never notifies)"
        remotePeer -> broker "Connects to opt-in --tcp-port (plaintext TCP, unattested)"

        // Component relationships
        cliMain -> cliClient "Delegates transfer.accept/save, message.dismiss/notify, clipboard.write"
        cliMain -> cliNotify "Presents named inbox message on desktop session bus"
        cliMain -> cliOutput "Formats text and versioned JSON"
        cliClient -> daemonLoop "AF_UNIX SC1\\0 frame + optional SCM_RIGHTS sealed memfd"
        daemonLoop -> ipcCore "Decodes frames, validates sealed memfd, scans envelope"
        daemonLoop -> stateStore "Loads/updates/saves canonical state.json"
        daemonLoop -> clipboardBackend "Offers sealed memfd and checks compositor retention"
        daemonLoop -> nativeTransport "Receives inbound peer streams and spools to 0600 files"
        daemonLoop -> discoveryFacade "Runs persistent mDNS publication loop and peer discovery"
        daemonLoop -> routeEngine "Evaluates leases and revisioned plans"
        daemonLoop -> identityDevice "Resolves local peer ID and device telemetry"

        // Deployment model
        deploymentEnvironment "DualHostLAN" {
            deploymentNode "Synapse Workstation" "Linux x86_64 (x86-64-baseline)" "Wayland Session + systemd --user" {
                containerInstance cli
                containerInstance broker
                containerInstance stateFiles
            }
            deploymentNode "Peer Host (Workstation or NVIDIA DGX Spark)" "Linux x86_64 (x86-64-baseline) or aarch64 (armv8-a)" "Opt-in --tcp-port + Avahi mDNS" {
                softwareSystemInstance remotePeer
            }
        }
    }

    views {
        systemContext continuity "SystemContext" "System context of Synapse Continuity and external/unattested boundaries." {
            include *
            autoLayout
        }

        container continuity "Containers" "Process separation between synapse-continuity CLI, synapse-continuityd broker, and 0600 state." {
            include *
            autoLayout
        }

        dynamic continuity "InboundTransferAndAccept" "Inbound plaintext peer transfer spooled to 0600 and applied via broker-owned consent + retention gate." {
            remotePeer -> broker "1. Connects over opt-in plaintext TCP, completes peer-<id> handshake (self-loop rejected)"
            remotePeer -> broker "2. Streams MIME + byte-count metadata and 64 KiB chunks (<= 8 MiB) into sealed memfd"
            broker -> stateFiles "3. Spools payload (0600) and records pending transfer (trust: unattested, originProven: false)"
            operator -> cli "4. Inspects transfer pending and confirms [y/N] consent"
            cli -> broker "5. Sends transfer.accept (AF_UNIX + SO_PEERCRED, consent: confirmed)"
            broker -> waylandCompositor "6. Offers sealed memfd via ext-data-control-v1 and waits for compositor pull"
            broker -> stateFiles "7. Removes record and unlinks spool ONLY if retained: true (else preserves both)"
        }

        deployment continuity "DualHostLAN" "Deployment" "Dual-host LAN deployment across x86-64-baseline and aarch64 armv8-a targets." {
            include *
            autoLayout
        }

        styles {
            element "Person" {
                shape Person
                background "#08427b"
                color "#ffffff"
            }
            element "Software System" {
                background "#1168bd"
                color "#ffffff"
            }
            element "Container" {
                background "#2563eb"
                color "#ffffff"
            }
            element "Component" {
                background "#438dd5"
                color "#ffffff"
            }
            element "SynapseLib" {
                background "#0f766e"
                color "#ffffff"
            }
            element "External" {
                background "#64748b"
                color "#ffffff"
            }
            element "Unattested" {
                background "#b45309"
                color "#ffffff"
            }
        }
    }
}

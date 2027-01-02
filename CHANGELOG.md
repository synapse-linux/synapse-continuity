<!-- SPDX-License-Identifier: MIT -->
# Changelog

## 0.1.0-alpha.2 — unreleased

- **M00–M03 (`capabilities/v2`, reactive `snapshot`/`watch` IPC, P0 fixes):**
  - Reconciled all baseline P0 defects (`P0-01`–`P0-08`), unified daemon CLI
    startup flags (`--crypto required|legacy|off`, `--bind`, `--mdns`), enabled
    authenticated `SYC4` input sharing under `--crypto required`, and fixed
    timeout/diagnostics handling in cross-platform wire tests.
  - Added shared C17 dynamic capability registry (`capabilities/v2`, 24 entries)
    and reactive `snapshot`/`watch` NDJSON IPC reducing GUI refresh cost from
    15 subprocesses to 1 and idle polling to 0 forks/minute.
- **M04 (`synapse://pair/v1` QR pairing & granular capability grants):**
  - Added pure-C17 ISO/IEC 18004 QR encoder (`pairing_grants.{h,c}`), tamper-
    checked pairing URIs, and 8 per-peer capability grants (`files`,
    `clipboard`, `clipboard-sync`, `handoff`, `input`, `media`, `ring`,
    `ai-agent`) with fail-closed defaults for high-risk scopes.
- **M05–M06 (`file-stream/v2` & `clipboard-sync/v2` + multimedia quick picker):**
  - Implemented 64 KiB constant-memory streaming file & recursive directory
    transfers (`file_stream_v2.{h,c}`) with `.part` resume, free-space guard,
    Qt6 `DropArea`, and `--share-file` integration.
  - Implemented opt-in multi-MIME clipboard sync (`clipboard_sync_v2.{h,c}`)
    with sensitive-content exclusion, SHA-256 anti-loop ring, persistent
    multimedia history, and split-pane Qt6 quick picker (`--surface clipboard`,
    `ClipboardPickerWindow.qml`, 192 typed i18n IDs across 64 pinned locales).
- **M07–M08 (`activity-handoff/v2` SDK & `input-topology/v2`):**
  - Added zero-dependency C17 Handoff SDK (`include/synapse/continuity_handoff_sdk.h`),
    versioned document/code/media anchors, and explicit revision conflict guard.
  - Added 2D relative screen topology (`input_topology_v2.{h,c}`), DPI-aware
    edge crossing resolution, and configurable emergency local return chord
    (`Ctrl+Alt+Shift+Escape`).
- **M09 (Native Windows 10/11 zero-DLL shell integration, media parity & real Windows KVM qualification):**
  - Added Fluent Design Win32 GUI (`continuity_gui_win32.c`), System Tray with
    incoming transfer/handoff notifications, user-scope (zero-UAC) Explorer
    context menu & `synapse://` URL handler (registered by Setup and removed by
    Uninstaller), direct `ms-settings:` deep links, and zero-DLL Windows media
    session probe & `SendInput` (`VK_MEDIA_*`) transport controls.
  - Added recursive directory traversal (`file stream-send` / `file stream-send-dir`)
    in the portable C17 CLI (`sc_cli_main.c`) and fixed in-place Windows Setup
    upgrades (`continuity_setup_win32.c`) to stop running Continuity processes
    only after Phase 1 SHA-256 verification succeeds.
  - Passed 10/10 real Linux ↔ Windows 10 Enterprise LTSC (`NT 10.0.19044.0`)
    QEMU/KVM qualification scenarios (`KVM-01`..`KVM-10`, recorded in
    `docs/verification/windows-kvm-qualification-2027-01-01.json`).
- **M11–M14 (Architecture ADRs, consent-gated AI API & documentation sync):**
  - Added ADR-0015 (wireless extended display `CONT-05` vs attached touch deck
    `SYN-04`), ADR-0016 (two-tier `CONT-06` media control vs PipeWire A/V
    stream), and ADR-0017 + `agent_automation_v1.{h,c}` (`SYN-05` optional
    ecosystem discovery & fail-closed M04 `ai-agent` staging API).
  - Reconciled `arc42`, ADR index (`0001`–`0017`), `docs/json-contracts.md`,
    `docs/usermanual/index.adoc`, `README.md`, and `data/continuity-capability-matrix.json`.

## 0.1.0-alpha.1 — unreleased

- Integrate first-party Synapse graphical plugin surface and 64-locale GUI
  localization (`feature/continuity-graphical-plugin`, ADR-0008):
  - Upgrade `gui/plugin.json` to strict `synapse.graphical-plugin-manifest/v1`
    (`org.synapse.continuity`, `synapse.shell.graphical-plugin` v1, surfaces
    `shell-panel` -> `ContinuityPopupContent` and `window` -> `TouchHostWindow`)
    with offline positive and negative rejection tests (`tests/test-plugin-manifest.py`).
  - Add presentation-only `ContinuityPopupContent.qml` and `PanelHostWindow.qml`
    (`--surface panel` alongside `--surface touch`) covering Quick Share
    (clipboard & SHA-256 file send, pending transfers, inbox messages), Media
    Control (local MPRIS2 players & remote peer snapshots), Registered Activity
    Handoff, and Peer Attention Ring with an adapter-owned two-step operator
    consent latch that blocks hide/unload while pending.
  - Add `ContinuityTheme` (`gui/theme.{h,cpp}`) consuming `synapse-theme current --format json`
    (`synapse.theme.current/v3`) with live session theme reload and owned themed
    controls (`ContinuityButton.qml`, `ContinuityTextField.qml`), plus
    `ContinuityLocalization` (`gui/localization.{h,cpp}`), typed `continuity.*`
    translation IDs (`tools/check-i18n.py`), complete `en_US` and `it_IT`
    catalogs, 62 generated `en_US` fallback `.qm` catalogs across all 64 pinned
    Synapse release locales, RTL layout mirroring, and QML lifecycle tests
    (`tests/qml/tst_continuity_plugin_lifecycle.qml`).
- Complete self-contained desktop and multi-node capability suite
  (`feature/continuity-desktop-suite`):
  - Add MPRIS2 media inventory (`media players`), capability-verified local
    playback and seek control (`media command` including `play-pause`), and
    cross-node media snapshots (`media send`, `peers media`).
  - Integrate native `libei` + XDG `InputCapture`/`RemoteDesktop` portal
    keyboard and pointer sharing (`input share`, `input receive`, `SC1`
    `input/v1` wire protocol, 500 ms heartbeat, 2 s neutralization, and 8 C
    unit/portal test suites).
  - Add direct sealed-`memfd` cross-node clipboard push (`clipboard send` with
    zero temporary files), consented inbox-to-clipboard copy (`message copy`),
    and sanitized `fileName` + end-to-end `SHA-256` transfer verification
    (`file send`, `transfer pending`, `transfer save`).
  - Implement TTL-bounded Registered Activity Handoff (`handoff send | list | accept | dismiss`)
    and opt-in, rate-limited Peer Attention Ring (`ring arm | disarm | status | send | list | alert`)
    across both native TCP and Phase 4B `--crypto required` channels.
  - Advance all 8 `capabilities/v1` entries to `"partial"` pending physical
    multi-host sign-off, and fix staged `MDNS_ROOT` header resolution in
    `Makefile`.
- Retry interrupted and short clipboard payload file/descriptor I/O. A failed
  copy to a compositor-provided descriptor reports `send-failed` rather than
  false success.
- Reconcile Continuity architecture and Phase 1 documentation with the implemented
  native peer transport and broker descriptor intake; explicitly retain the
  unauthenticated trust boundary and mark the older Phase 1 text as historical.
- Establish independent MIT C17 project.
- Add read-only Phase 0 provider inventory for KDE Connect, Deskflow, the local
  Wayland session socket and the planned macOS built-in adapter.
- Add text and `synapse.continuity.*/v1` JSON output for status, providers,
  capabilities, peers and routes.
- Declare the full first-party capability suite while keeping every transfer,
  peer-discovery and mutation path disabled.
- Add deterministic hostile-environment CLI tests.
- Add native Synapse peer transport: TCP server/client with bounded handshake
  (opaque peer ids), sealed-memfd payload receive, bounded timeouts (5s IO,
  10s accept) and fail-closed semantics. `ntransport serve`/`send` exercise the
  real cross-host path on the LAN.
- Add daemon native TCP peer listener + mDNS port advertisement + pending
  transfer storage (mode 0600) with consent-gated `transfer accept` (never
  auto-applies).
- Make the daemon mDNS advertisement persistent (avahi handle kept alive) so the
  peer service stays discoverable beyond the startup window.

### Baseline build qualification (`feature/ops-loop-4`, unreleased)

- Correct the generated Wayland object's header prerequisite: the previous
  duplicated `-protocol` suffix selected GNU Make's implicit compile recipe,
  dropping strict/hardening/baseline flags. A clean `make -rR` now exercises the
  owned recipe for both bindings. No transport, state, capability or ABI change.
- Resolve clipboard protocol headers from the selected `BUILD_DIR/gen`, not a
  hard-coded ignored `build/gen`. Fresh-source and poisoned-default-header
  regressions prevent stale developer output from hiding a clean build failure.
- Qualify isolated neutral-SDK consumer artifacts and bounded baseline-CPU
  execution separately from physical target, packaging and live deployment.

### Independent libsynapse-mdns consumer (`feature/ops-loop-4`, unreleased)

- Extract the policy-free implementation and mechanical fixtures to the
  owner-authorized MIT C17 libsynapse-mdns repository, preserving source hashes
  and the original copyright notice. No authoritative copy remains here.
- Consume pkg-config `synapse-mdns >= 0.1.0-alpha.1`, header
  `<synapse/mdns.h>`, API/ABI major 1 and SONAME `libsynapse-mdns.so.1`.
  No sibling source build/copy or direct Avahi dependency remains in Continuity.
- Reject absent/old SDK, unsupported header and unsupported runtime major;
  runtime refusal precedes canonical state/socket creation and readiness.
  Add explicit negative dependency tests with a library-owned faulty producer.
- Retain Continuity policy/facades, KDE aggregation and feature contracts.
  This is source/isolated SDK work only, not packaging, deployment or AI source.

### Internal mDNS separation (`feature/ops-loop-4`, unreleased)

- Move Avahi browse/publish/retry ownership into `mdns.h/.c`, independent of
  Continuity and libsynapse-core. Arbitrary service type, instance and opaque
  TXT are caller data; no identity, trust, session presentation or application
  state moves into the substrate. No shared product, package or daemon added.
- Keep native identity/fallback/self filtering, IPv4 projection, peer cap,
  KDE Connect session D-Bus aggregation and existing CLI/daemon facades.
- Retain complete protocol-bounded TXT observations on the heap, not just the
  first N keys; preserve binary values, flags, emptiness and first-match keys.
  Cancel pending resolutions explicitly and report generic bounds/failures.
- Rebuild collided groups and dead clients through one opaque owner, outside
  callback dispatch. Space recovery attempts at least three seconds apart.
- Add network-free generic and Continuity-policy fixtures, plus an opt-in
  independently linked, launcher-shaped rig consumer (not an AI integration).
- Fix requested-port reporting on failed `advertise/v1` publication, and reject
  embedded-NUL TXT identities rather than accepting their prefix. Other native
  schemas and valid identity projection remain unchanged.
- Correct README's pre-existing bind description: an explicit `--tcp-port`
  listener binds the LAN unless `--bind 127.0.0.1` is supplied. Binding code is
  unchanged by this refactor.

### Advertisement recovery and attributable send refusals (2026-09-29, `feature/ops-loop-4`)

- Re-establish a withdrawn mDNS publication. A committed entry group used to
  stay reported as published forever: when the server withdrew it (a name
  conflict, or an avahi-daemon event) the broker kept announcing `advertised:true`
  while nothing answered on the network. The handle now follows the client and
  group states, releases the group on a collision or re-registration as avahi
  requires, rebuilds it, and rebuilds the client itself when avahi reports a
  failure. Retries are bounded to one per three seconds so a conflict is not a
  busy loop.
- A failed publication at startup no longer tears the client down. The common
  cause is a local name collision whose owner disappears on its own, so the
  group alone is invalidated and the daemon loop retries. The startup report
  still says `advertised:false` with the reason, because it is not published
  yet.
- Report advertisement state changes once per change, not once per poll pass:
  `advertisement state changed committed=<bool> reason=<stage> attempts=<n>`.
  The baseline is the startup state, so the banner is not duplicated.
- Fix `wait_fd` rejecting `POLLERR`. A non-blocking connect that fails reports
  `POLLOUT|POLLERR` and the real error is carried by `SO_ERROR`. Rejecting
  `POLLERR` turned every refused peer connection into a reported `timeout` and
  discarded the error that named the refusal; the peer send path now reports
  `connection-refused` with the errno that belongs to it.
- Add `wait_fd_writable` for the connect completion, which tolerates `POLLERR`
  and reads `SO_ERROR`, and name the stages `connect-error`, `connect-timeout`,
  `connect-sockopt` and `connect-failed` instead of leaving a bare `-1`.
  `errno` is no longer left at `EINPROGRESS` after a poll timeout.
- Name the local input failures too: `input-unreadable`, `input-not-regular`,
  `input-size-invalid`, `socket-failed`, `invalid-address`, `invalid-port`.
  A peer send that never reached the network used to report `reason=none`.
- Reset the peer reason at the start of a send. It is a global because a remote
  peer drives these stages, and a stale `connection-refused` from an earlier
  operation was being reported against a failure that never reached the socket.
- Capture the source address of an inbound peer connection. `accept()` was
  called with `NULL, NULL`, so the only independent observation of where the
  bytes arrived from was discarded. The broker now logs it beside the declared
  identity at arrival. It claims no correlation and persists nothing: the
  persisted peer record carries no address by design (see the Slice 3a decision
  that reachability data is not stored), so a match would require either
  persisting that data or making the broker run discovery on a timer, and
  neither is a decision this slice takes silently.
- Fix the daemon loop reading `errno` after the advertisement block. The block
  calls into libc, and libc may set `errno` on success as well as failure, so
  the `EINTR` test could report somebody else's error. The poll `errno` is
  captured immediately after `poll()`.
- Proven on hardware, not in the suite: an mDNS fixture would publish on the
  test host's real network as a side effect of running tests, so the
  advertisement recovery is recorded as rig evidence instead. A broker started
  against a name held by another broker reports `advertiseReason:
  avahi-err-8-Local name collision`, and after the holder exits the same broker
  re-establishes itself (`reason=republishing` then `reason=advertised`) without
  being restarted.

### Operational peer loop (2026-09-23, `feature/ops-loop-1`)

- Fix retention honesty: `clipboard write` reports `retained: false` with
  `reason: "not-retained"` and exits non-zero when no puller consumed the
  payload; `transfer accept` requires retention and preserves the payload file,
  its `0600` record and the state entry on any failure, so an accepted transfer
  can no longer destroy bytes the compositor never pulled.
- Fix framing: a transfer is now a handshake exchange, one metadata envelope
  declaring MIME and the exact byte count, then chunked payload frames with a
  final flag up to 64 KiB per frame and 8 MiB per transfer. Payloads larger than
  the old 256-byte inline cap cross a real socket; a truncated or oversized
  stream fails closed with no output file.
- Fix peer identity: `src/identity.c` derives the identifier from the machine
  ID (`SYNAPSE_CONTINUITY_PEER_ID` for rigs), the mDNS TXT record carries `id=`,
  discovery keys on it and the handshake answers with it. A hostname is display
  only, so mDNS renaming no longer creates phantom peers and same-hostname
  machines no longer collide.
- Fix escaping: peer identifiers, declared MIME, display names and payload
  paths go through the pinned core's JSON escaping helper with bounded
  unescaping on input, so a hostile peer cannot corrupt the canonical state
  file or a CLI contract. Peer identifiers and declared MIME types are
  validated fail-closed before being echoed, stored or offered.
- Fix the broker: `--socket` is required and its directory is created; unknown
  flags are rejected; the native peer listener exists only with `--tcp-port`
  (`--bind 127.0.0.1` for loopback); readiness is always announced on stdout
  with `tcpPort: null` when nothing listens; a second broker refuses to displace
  a live socket; peer failures print the failing stage (`reason=...`).
- Fix CLI contracts: `--format` applies to every subcommand and unknown values
  fail closed; `advertise` exits non-zero unless the advertisement committed and
  refuses port 0; `transfer accept` validates its token before using it as a
  path component.
- Fix canonical state: peers merge instead of being wiped by an empty discovery
  pass; `revision` advances on every accepted change (and the top-level revision
  parse, previously off by one, is corrected); writes are bounded and escaping.
- Fix Wayland resource lifecycle: the client registry and seat objects are
  destroyed explicitly (libwayland does not free client-created proxies), which
  also removes a LeakSanitizer finding and a segfault on the compositor-success
  path where the connection had been dropped too early.
- Fix daemon advertisement: the persistent advertisement owns a heap callback
  context (previously a dangling stack pointer) and is actually started, so the
  broker keeps publishing beyond the startup window; the banner reports
  `advertiseReason` on failure.
- Add `make isa-check`: asserts the final binaries declare `x86-64-baseline`.
  The requirement comes from the linked C runtime, so it is verified per
  artifact rather than assumed from `-march`.
- Add tests: hostile escaping, `--format` fail-closed, token validation,
  retention failure, state-dir isolation, pinned peer identity, no-listener
  by default, second-broker refusal, a foreign-language peer carrying 4 KiB, a
  truncating peer, and four hostile-peer rejection fixtures.
- Record multi-host physical acceptance on the lab rig: on-target builds on
  Synapse Linux declare `x86-64-baseline` and pass the full suite; the CachyOS
  dev host fails the same gate and says why; 64 KiB transfers cross hosts with
  machine-derived peer identity; seat-level retention is byte-exact on a KWin
  seat for `text/plain;charset=utf-8` and honestly refused for binary MIME;
  a compositor without a clipboard manager refuses retention and the payload
  survives.

### Notification presentation of inbox messages (2026-09-26, `feature/ops-loop-3`)

- Add `message notify <token>` and `message-notify/v1`: an inbox item is shown
  through `org.freedesktop.Notifications` on the user session bus. The
  presentation is done by the session helper, never by the broker, and
  `src/notify.c` is compiled into the CLI only so the boundary is enforced by
  the build rather than by a comment.
- Presentation is never automatic and never consumes the record: an arriving
  message is not shown until the operator names it, and a notification that
  expired unread is not a message that was read.
- `messages/v1` gains `notifiedAt` and `notifyId`, and the document reports
  `notifiedBy` (always `session`) separately from `recordedBy` (`broker` or
  `direct`), because who presented and who stored the fact are different
  subjects.
- Refusals are attributable: `no-session-bus`, `notify-daemon-absent`,
  `notify-timeout`, `notify-denied`, `notify-refused`, `notify-no-id`. A reply
  without an identifier is not a delivery. When the notification is already on
  screen and only the recording failed, the message says so instead of claiming
  the presentation failed.
- Add `message.notify` to the broker: it records the fact and the identifier the
  daemon returned, and does not open a session bus.
- Add `daemon <command> [<params-json>]` so a versioned request with parameters
  is reachable from the CLI. Parameters are machine fields, never payload
  content, so no payload byte reaches argv.
- Fix the recording check: the CLI compared `notifiedBy` against `broker`, but
  that field describes the presenter and is always `session`, so a successful
  recording by the broker was reported as a refusal.

### Device status as read-only inventory (2026-09-26, `feature/ops-loop-3`)

- Add `device` and `device/v1`: read-only inventory of the local machine
  (hostname, distribution, kernel and architecture, uptime, memory, battery
  where a battery exists). No mutation, no provider call, no session bus.
- Add `peers status` and `peer-status/v1`, plus `ntransport send --peer <id>
  --device`, which sends the local report under the declared MIME
  `application/x-synapse-device+v1`. A report describes the machine as it is
  now, so one record per peer is kept and a newer report replaces it.
- A value the probe could not observe is `null` in JSON and omitted in text,
  never a placeholder: `batteryPercent` is null when there is no battery and
  `acOnline` is null when the power source class is absent. The power supply
  class is enumerated instead of a device name guessed, because a laptop, a
  desktop and a virtual machine do not agree on one.
- A peer report is keyed by the identity the transport declared, never by the
  identifier inside the document, so a report cannot choose which peer it is
  stored under. A report older than the stored one is refused with
  `status-stale`: without that guard a replayed or timestamp-less document
  could empty a current record. Other refusals are `status-document`,
  `status-too-large` and `status-read`.
- Fix the number scanner: a report emits unquoted numeric literals, and the
  envelope only understood quoted strings, so every numeric field was dropped
  silently and a received report came back with `batteryPercent: null`,
  `uptimeSeconds: 0` and `reportedAt: 0`. `continuity_scan_number` now reads
  numeric and boolean literals and rejects anything that is neither.
- Fix a crash: the state builder wrote `"acOnline":%s` with an `unsigned`
  argument, an integer where a pointer belongs, which segfaulted the broker
  inside `vsnprintf` on the first received report. The field is a JSON token
  now (`null`, `true`, `false`) and the loader parses that token.
  `json_builder_append` is declared `format(printf, 2, 3)` so the compiler
  stops this class of bug at build time instead of at runtime.
- Add tests: the local report's observed values, its identity shape, the
  runtime-path leak check, a peer report travelling and landing keyed by the
  transport declaration with its numeric fields intact, replacement by a newer
  report, a separate record per peer, and hostile documents refused without
  changing the store.

- Document the mDNS lifetime honestly: `reachable` means the discovery pass saw
  the advertisement, not that a dial would succeed. An mDNS record can outlive
  its publisher, so `peers` can report `reachable: true` while a later
  `send --peer` on the same identifier reports `peer-unknown`. Only a successful
  send claims a round trip.

### Messages as an inbox capability (2026-09-26, `feature/ops-loop-3`)

- Add the message capability. A message arrives under the declared MIME
  `application/x-synapse-message+v1` carrying `{"kind","title","body"}` with
  `kind` `text` or `url` and a body bounded at 4096 bytes; longer content is a
  file transfer. The declared MIME is what selects the path, so a peer cannot
  turn a binary capture into an inbox item without saying so.
- Add `messages/v1`, `message-receive/v1` and `message-dismiss/v1`, plus the CLI
  forms `messages`, `message dismiss <token>` and
  `ntransport send --peer <id> --message --in <file>|--stdin [--url] [--title <label>]`.
- Nothing is applied when a message arrives: no clipboard write, no file, no
  command. A message survives until an explicit consented dismissal, because
  reading a message does not remove it. The spool is deleted at receipt because
  no apply path could ever consume it, and `bytes` reports the content length
  rather than the size of the JSON document that carried it.
- A message body is never taken from argv. A command-line argument is visible
  in `/proc/<pid>/cmdline` to any local process and lands in persistent shell
  history, which is the leak class the payload rule exists for; the body comes
  from a file or standard input. `--title` is a presentation label, not the
  payload.
- Refusals are explicit: `message-kind` for a kind other than `text` or `url`,
  `message-body` for an empty, oversized or control-character body,
  `message-url` for a URL body without an authority separator, and
  `message-too-large`. A hostile `kind` records nothing.
- Fix the envelope scanner for empty values: the previous loop copied the first
  byte unconditionally, so `"title":""` read its own closing quote as content
  and continued into the next key, and an absent title came back as `",`. A
  quote now terminates a value unless it was escaped, raw control characters
  inside a string are rejected, and `/` is accepted as the legal JSON escape it
  is.
- Fix transport honesty: a reset or truncated chunk stream reported
  `reason=none`, because the failure fallback only replaced an *empty* reason
  and the buffer is initialised to `none`. The chunk loop now names its stage
  (`chunk-frame`, `chunk-type`, `payload-write`) and the fallback treats
  `none` as unset.
- Fix the message spool: the payload descriptor is closed by the spool copy
  before the classification runs, so reading it back reported `message-read`;
  the document is now read from the spool file itself.
- Add tests: an inbox record with clean title and body, no pending transfer
  created, no orphan spool, consented dismissal through the live broker, a
  declined dismissal changing nothing, oversized/control-character/non-URL/
  missing-source bodies failing closed, the `transfer-` namespace refused by
  `message dismiss`, and a hostile `kind` refused without being recorded.

### Peer addressing by identifier (2026-09-26, `feature/ops-loop-3`)

- Add the dial target to discovery: the mDNS resolver already received the
  resolved address and the advertised port and threw both away (`(void)a;`,
  `(void)port;`), so `peers/v1` could call a peer reachable without ever saying
  where it was. `continuity_peer_record` now carries `address` and `port`, and
  `peers/v1` emits them. They are reachability data, never identity, and are not
  persisted: an address follows DHCP, the peer identifier does not.
- Add `ntransport send --peer <id> --file <path> [--mime <mime>]`: a discovery
  pass resolves the advertised target and dials it, so an operator names a peer
  instead of a host and a port. The result echoes the target that was dialled.
  Refusals are `peer-unknown`, `peer-unaddressable`, `invalid-peer-id` and
  `discovery-unavailable`; a transport failure carries the socket stage. The
  positional `send <host> <port> <file>` form is unchanged.
- Prefer IPv4 as the dial target when a peer resolves on both families, and
  never let an IPv6 result overwrite an IPv4 one, because the transport dials
  IPv4 sockets and a link-local IPv6 answer is not a usable target. The client
  now accepts an IPv6 literal in either send form.
- Fix `display`: it carried the advertised service instance name, which is our
  own fixed product string (`synapse-continuity`) and identifies nothing about
  the machine. It is now the host's first DNS label, while `transport` keeps the
  resolved host name.
- Fix resolution-stage honesty: a refusal such as `peer-unknown` no longer
  inherits whatever `errno` the avahi client left behind (`EAGAIN` was being
  printed as the cause of a peer that was simply unknown).
- Fix `instance_label`: it returned without writing when the name was absent,
  leaving uninitialised stack bytes to be read as a value by the caller's
  branch. `gcc -fanalyzer` and `scan-build` both flagged it; the buffer is now
  always terminated.
- Add tests: `--peer` fails closed for an unknown peer, a malformed identifier
  and a missing `--file`, reports `errno=0` on a resolution refusal, and the
  positional form still fails closed against a closed port.
- Record physical acceptance on the lab LAN: `.157` binds its peer listener on
  the already-permitted port 8000 (no firewall rule added, changed or removed),
  `.155` resolves `peer-c2a4d3cde45a45fe` to `192.168.5.157:8000` and dials it
  with `--peer`; a 29-byte text and a 65536-byte binary payload arrive with
  byte-identical SHA-256 on both ends, `transfer accept` is honestly refused on
  a Hyprland seat without a clipboard manager (`not-retained`) and the record
  survives, and `transfer save` writes both payloads byte-exact.

### Broker-owned dispatch and payload descriptors (2026-09-24, `feature/ops-loop-2`)

- Add the versioned broker request envelope `synapse.continuity.message/v1`:
  a command plus a `params` object instead of a positional command string, with
  `seq` echoed on the response. A request without the schema keeps working for
  the read-only commands and is refused for every other command, so an
  unversioned client cannot reach an apply path. Field scanning tolerates
  insignificant whitespace, including a pretty-printed document.
- Add payload descriptor intake over the broker socket: `SCM_RIGHTS` carries one
  descriptor declared by frame flag `0x0001`, and the broker accepts only a
  write-sealed and shrink-sealed `memfd` between 1 byte and 8 MiB. A regular
  file, an unsealed `memfd`, an empty or an oversized payload is refused with
  `payload-invalid`; a flag without a descriptor, or a descriptor without the
  flag, is closed without a response. This replaces the documented "not
  implemented" limitation in `docs/architecture.md`.
- Make capability dispatch broker-owned: `transfer.accept` and `transfer.save`
  execute inside the broker, which owns the state document and the payload
  spool. Results report `appliedBy`/`savedBy` (`broker` or `direct`), and when a
  broker is live a refusal is final — the client no longer re-reads a file it
  does not own or bypasses the retention gate. `clipboard write --via-broker`
  hands the payload in as a sealed descriptor.
- Add the files destination `transfer save <token> --out <file>`: consent-gated
  copy of a captured payload with `O_CREAT | O_EXCL` and mode `0600`, refusing
  an existing destination (`destination-exists`), removing a partially written
  destination, and not consuming the pending record. A text seat does not retain
  `application/octet-stream`, so this is the honest destination for a binary
  payload; the seat-level rig confirmed 65536 bytes byte-exact.
- Add loop suppression: a peer handshake that declares this machine's own
  identity is refused with `reason=self-loop` before any payload is accepted,
  spooled or recorded, and discovery drops a service whose advertised `id=`
  equals this machine's identity. The client reports `reason=peer-refused`. The
  declared identifier is an explicit argument (`NULL` meaning this machine), so
  an in-process fixture or a single-host rig names a stand-in instead of
  pretending the two ends are different installs.
- Fix client-side transport honesty: a successful bounded connect no longer
  leaves `errno` at `EINPROGRESS` for a later stage to blame, and the handshake
  failure paths set the stage reason (`handshake-build`, `handshake-send`,
  `peer-refused`, `handshake-timeout`, `handshake-type`).
- Fix broker response documents: a command that produced an explicit error
  document is no longer discarded and replaced by `unknown-command`, and the
  broker `transfers/v1` document quoted every value twice, which made the
  document unparseable.
- Add tests: broker envelope routing and version rejection, descriptor intake
  (sealed/regular/unsealed/oversized/empty/flag-mismatch), consent gate as a
  machine field, token pattern rejection, `transfer.save` byte-exact copy with
  destination and consent refusals, self-addressed handshake suppression with
  no pending record.

- Add Phase 1 broker skeleton: canonical state model (`synapse.continuity.state/v1`,
  revisioned, atomic, mode 0600), framed local IPC primitives (AF_UNIX
  `SC1\0` framing, sealed `memfd`), loopback adapter with loop suppression and
  secret/oversized denial, and a `--self-test` gate.
- Add the `synapse-continuityd` broker daemon: AF_UNIX listener (mode 0700),
  SO_PEERCRED uid authentication, framed request/response dispatch over the
  socket, and a `daemon <command>` client subcommand. Unknown commands fail
  closed with an error frame.
- Add the lease/route model: exclusive leases per peer/capability/direction,
  plan-apply-rollback with revision checking, conflict and stale-revision
  denial, and a deterministic `route scenario` fixture. Interactive route
  commands stay in-memory until peer discovery and canonical-state persistence.
- Add the Wayland clipboard backend scaffold: bindings generated at build time
  from vendored `protocols/ext-data-control-v1.xml` (primary) and
  `protocols/wlr-data-control-unstable-v1.xml` (compatibility adapter); the
  `clipboard` command reports backend readiness with a bounded, non-blocking
  dispatch (no compositor fails closed without hanging). Live payload read/write
  remains deferred pending physical acceptance.
- Add Phase 3 KDE Connect peer discovery: the `peers` command probes the session
  D-Bus `org.kde.kdeconnect` daemon (`devices` paired list + `deviceNames` map),
  derives stable opaque Synapse peer IDs from transport device IDs, and reports
  `synapse.continuity.peers/v1` with `discoveryEnabled` + `reason`. No session
  bus or KDE Connect unavailable fails closed to `disabled`. Discovery is
  read-only; pairing, mutation and live payload transfer remain deferred.
- Persist leases, routes and plans in the canonical state file
  (`synapse.continuity.state/v1`): `route plan/apply/rollback` now load-or-init
  the state, mutate, and save atomically (mode 0600), so leases and plans
  survive across separate CLI processes. Plans carry an expiry (`expiresAt`, TTL
  300s); apply rejects expired, stale-revision and conflicting plans. The
  deterministic `route scenario` fixture still uses the in-memory cores and
  never touches the state file. State schema now carries `peers`, `leases`,
  `plans` and `routes` arrays.
- Sync KDE Connect peer discovery into the canonical state: the `peers` command
  (CLI and daemon) discovers paired devices read-only, then merges the opaque
  peer records into the state file (`peers` array) and saves it (mode 0600).
  Peer records carry the opaque Synapse id and display name only; no verified
  fingerprint is claimed. A missing session bus leaves the state peers empty.
- Implement clipboard payload read/write over `ext-data-control-v1`: `clipboard
  write --in <file> --mime <mime>` loads the payload into a sealed memfd
  (`memfd`, F_SEAL_WRITE|F_SEAL_SHRINK), creates a data source, offers the MIME
  and sets the selection; `clipboard read --out <file>` receives the selection
  into a sealed memfd and writes it to the user file. Payloads never appear in
  argv, env, logs or JSON output (only the destination file and metadata). A
  missing compositor fails closed (`no-compositor`) without hanging.
  `clipboard loopback` deterministically exercises the sealed-memfd payload
  path (seal, copy round-trip, content check) without a compositor.
- Physical acceptance on a real compositor (KWin + ext-data-control-v1): the
  registry scan now flushes the registry bind (`wl_display_flush`) so globals
  arrive without a blocking roundtrip, and the write serves the source for a
  bounded 5s window (it must stay alive to answer `send` requests). The read
  dispatches continuously and receives on the current selection, so it survives
  the desktop clipboard manager re-grabbing the selection. Verified round-trip:
  write `SYNAPSE-CLIP-TEST-42` -> read returns the same 20 bytes (MATCH).
- Record the clipboard backend protocol split: `ext-data-control-v1` primary,
  `wlr-data-control-unstable-v1` as compatibility adapter.

No physical interoperability testing or deployment is included in this version.

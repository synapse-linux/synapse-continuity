<!-- SPDX-License-Identifier: MIT -->
# Architecture

## Ownership

Synapse Continuity implements product capabilities independently of transports.
A feature is complete only when its local backend, CLI, JSON contract,
validation, consent, routing, failure semantics and loopback tests pass without a
third-party daemon.

Transport adapters map those semantics onto existing ecosystems:

- KDE Connect through its session D-Bus interfaces;
- Deskflow for portal/libei desktop input and optional native clipboard routes;
- restricted built-in macOS SSH `pbcopy`/`pbpaste` or explicit HTTPS/Safari;
- future native Synapse and specialized adapters.

For Synapse-to-Synapse and Linux ↔ Windows 10/11 peers, the authoritative
cross-device path is the **authenticated `SYC4` peer transport** (`Ed25519`
identity + `0600` trust/revocation store + ephemeral `X25519` + `HKDF-SHA256` +
`ChaCha20-Poly1305` AEAD, enabled via `--crypto required`, ADR-0006), paired
with per-peer granular capability grants (ADR-0010). KDE Connect and Deskflow
remain optional interop adapters. Legacy `--crypto off` mode preserves the
explicit ADR-0005 `unattested` boundary. Shared C17 modules (`M02`–`M13`) power
both the Linux broker/CLI and the zero-DLL portable/Windows 10/11 client
(`synapse-continuity-gui.exe`), while Linux desktop presentation uses the
64-locale Qt6 graphical plugin (`synapse-continuity-touch`) including the
split-pane multimedia clipboard quick picker (`--surface clipboard`).

## Capability suite

The minimum useful suite is:

1. clipboard (manual sealed-`memfd` + opt-in multi-MIME `clipboard-sync/v2`);
2. streaming file and recursive directory transfer (`file-stream/v2`, SHA-256 + `.part` resume);
3. registered Application Activity Handoff (`activity-handoff/v2` + public C17 SDK);
4. peer inventory, reachability, battery, QR pairing, and per-peer grants;
5. notifications and bounded inbox messages;
6. media control (`media-control/v1` via MPRIS2 on Linux and Win32 system media on Windows);
7. opt-in rate-limited device locator ring;
8. exclusive keyboard and pointer sharing with 2D screen topology (`input-topology/v2`).

Mobile camera, telephony/SMS relay, hotspot, wireless extended display
(`CONT-05`, ADR-0015), and real-time PipeWire A/V streaming (`CONT-06` Tier 2,
ADR-0016) are tracked as distinct future adapters. Proprietary third-party
ecosystems are not claimed without verified open-contract interoperability.

## Process boundary

The `synapse-continuityd` broker uses authenticated framed Unix IPC with
`SO_PEERCRED`. Requests are versioned `synapse.continuity.message/v1` documents
(see `docs/json-contracts.md`), so a command and its parameters are machine
data rather than a positional string. Payload bytes never appear in argv,
environment variables, logs, status JSON or persistent history.

Capability dispatch is broker-owned. The broker owns the canonical state
document and the payload spool, so `transfer.accept` and `transfer.save` are
executed by the broker: the client confirms consent and the broker opens the
payload, applies it into the seat, and only removes the record once the
compositor retained the bytes. A client that talked around a live broker would
be re-reading a file it does not own and would bypass the retention gate, so a
refusal by a live broker is final.

A payload may be handed *into* the broker over the same socket as a descriptor
attached with `SCM_RIGHTS`, declared by frame flag `0x0001`. The broker accepts
only a write-sealed and shrink-sealed `memfd` of bounded size, so a client can
never make the broker read a path of its own choosing with the broker's
authority. A descriptor without the flag, or a flag without a descriptor, is
closed without a response.

Every peer identity is opaque and transport fingerprints are linked only by
explicit confirmation. One adapter may automatically own a capability for one
peer and direction. Missing origin metadata disables automatic fan-out instead
of guessing.

## Messages

A message is a separate capability from a file transfer and from the
clipboard, and it is deliberately the weakest one: it can only put a bounded
text or URL item into an inbox. Nothing is applied on arrival. The reason for
the separate MIME is that the receiver must be able to tell an inbox item from
a clipboard write or a binary capture without inspecting content, and the
reason the body never comes from argv is that argv is world-readable through
`/proc/<pid>/cmdline` and lands in shell history. The spool is deleted at
receipt because no apply path could ever consume it, and dismissal is consented
because it destroys something the user may still want to read.

## Peer addressing

Discovery resolves the advertised service and keeps the address and port the
resolver already handed us. Before this, both were discarded (`(void)a;`,
`(void)port;`), so `peers/v1` could report a peer as reachable without ever
saying where it was: every send needed a hand-typed host and port, and a
filtered host could not be reached at all. `ntransport send --peer <id>` now
dials the advertised target, and a peer without one is reported as
`peer-unaddressable` instead of dialed at a guess. The dial target is
reachability data: it is never identity, it is never persisted, and IPv4 wins
when a peer resolves on both families.

## mDNS mechanics and application policy

The independent [libsynapse-mdns boundary](mdns-internal.md), API/ABI major 1,
owns Avahi browsing, publication, bounded diagnostics and resource/retry lifetime.
Continuity links its installed/staged SDK instead of a private source copy.
Service type, instance and TXT are caller data: the library has no Continuity
identity, self filter, peer policy, state or GUI authority. `ndiscovery.c` and
`nadvertise.c` retain those decisions and existing facades; KDE Connect's session
D-Bus provider and aggregate contracts are unchanged. SDK/runtime incompatibility
is an explicit refusal before mutation, not an alternative-provider fallback.
This authorized source extraction is not packaging, deployment, a new registry,
new daemon or an implemented AI consumer.

## Advertisement lifecycle

A published mDNS service is not a permanent fact. The server can withdraw it - a
name conflict, or an avahi-daemon event - and a client that reported success once
would otherwise keep reporting it. The broker therefore follows the client and
entry-group states instead of caching the first answer: a collision or a
re-registration releases the group (which is what avahi requires in those
states), a group collision/failure marks the publication gone, and a client
failure rebuilds the client itself. Replacement happens outside callback
dispatch, and the opaque handle owns all current resources. Re-establishment is
bounded to one attempt
per three seconds, so a conflict costs a retry occasionally rather than becoming
a busy loop, and each state change is logged once:

```text
synapse-continuityd: advertisement state changed committed=false reason=republishing attempts=2
synapse-continuityd: advertisement state changed committed=true reason=advertised attempts=2
```

A publication that fails at startup does not end the advertisement. The usual
cause is a local name collision whose owner disappears on its own, so only the
group is invalidated and the loop retries while the startup report keeps saying
`advertised:false` with the reason. Name-owner collision recovery is captured
on hardware. Deterministic fixtures additionally substitute Avahi client/poll
calls, so normal tests do not publish on the host's network. A committed group
is Avahi acknowledgement, not proof of every interface or remote reachability.

## Arrival diagnostics

An inbound peer connection carries the declared identity and the source address,
and they are not the same kind of fact. The identity is display data that the
sender chose, and the source address is the only independent observation of where
the bytes arrived from, so the broker records both at arrival:

```text
synapse-continuityd: payload arrived id=transfer-1790713273-38e3 declared-peer=peer-0808af4aefae4fa8 observed-source=192.168.5.155
```

The broker claims no correlation between them and persists neither. The persisted
peer record carries no address by design, so a match would require either
storing reachability data - which the peer-addressing decision above explicitly
refuses - or making the broker run discovery on a timer. Either is an
open decision for the operator, not something this implementation settles by
silence.

## Device status

`device` is read-only inventory of the local machine and `peers status` shows
what peers have chosen to share. The report never mutates, never contacts a
peer and never opens a session bus, and a value the probe could not observe
stays absent instead of becoming a placeholder: a fabricated battery reading
would be a false capability claim. A peer report is keyed by the identity the
transport declared rather than the identifier the document carries, and a report
older than the stored one is refused, so a replay cannot empty a current record.
The report is not authenticated yet, which is stated in the contract rather than
dressed up as verification.

## Notifications

An inbox message is presented by the session helper through
`org.freedesktop.Notifications`, never by the broker: the broker owns state and
policy and must not open a session bus, and `src/notify.c` is compiled into the
CLI only, so the boundary is enforced by the build rather than by a comment.
Presentation is never automatic — an arriving message is not shown until the
operator names it — and it does not consume the record, because a notification
that expired unread is not a message that was read. The broker records the fact
and the identifier the daemon returned; if the notification is on screen and only
the recording fails, that is reported as a recording failure rather than as a
failed presentation.

## Clipboard backend protocol

The local Wayland clipboard backend is a first-party capability, not a third-party
transport. Its protocol choice is split between core and adapter:

- `ext-data-control-v1` is the **primary Synapse-owned backend**. The feature
  semantics (contracts, policy, loop control, MIME/size limits, secret denial)
  and the ext path must pass without any other protocol present.
- `wlr-data-control-unstable-v1` is a **compatibility adapter**. GTK and most
  toolkits (e.g. LocalSend's pasteboard plugin) still read/write clipboard through
  `wlr-data-control` via GDK, so wlr must remain available for real interop but
  never becomes a core path.

Both protocols are exposed by the Synapse Hyprland fork (`ProtocolManager.cpp`:
`PROTO::dataWlr` v2 and `PROTO::extDataDevice` v1). Only one adapter may
automatically own the clipboard capability for a peer and direction; ext and wlr
must not both auto-write the same clipboard. wlr engages only as a compatibility
fallback, never in parallel automatic routing.

## Inventory baseline and the current operational loop

The read-only inventory baseline (still the shape of `status`, `providers` and
`capabilities`) covers:

- executable presence for KDE Connect and Deskflow;
- ownership of the KDE Connect session D-Bus name;
- active state of known Deskflow user units through systemd D-Bus;
- presence of the current user's bounded Wayland socket;
- declaration that the macOS built-in adapter is not configured or implemented.

Inventory itself never invokes a provider executable or starts a unit. Beyond
that baseline the current tree implements an operational loop with explicit
surfaces:

- the clipboard adapter connects to the session socket and reads or writes
  payload bytes through a sealed `memfd`; a write is reported successful only
  when the compositor actually pulled the payload;
- native peer discovery and advertisement over mDNS/Avahi, keyed on the machine
  identifier carried in the TXT record, and now carrying the resolved dial
  target (`address`, `port`) so a peer can be addressed by identifier;
- an opt-in broker peer listener (`--tcp-port`, loopback by default) that
  captures a declared MIME and exact byte count into a `0600` payload file and
  requires explicit consent before applying it;
- broker-owned apply (`transfer.accept`) and save (`transfer.save`) paths, so a
  binary payload that has no clipboard surface on a text seat still has an
  honest destination;
- loop suppression: a handshake that declares this machine's own identity is
  refused before anything is spooled, and discovery drops a service advertised
  by this machine;
- canonical state persistence (`0600`, revisioned, escaping, bounded parse).

Still absent by design: pairing, authenticated crypto, peer trust and
revocation. A declared identifier is still unverified display data, so the
stand-in identifier a test rig uses is not an interop claim. Remote-origin payloads are reported `trust: "unattested"`
and `originProven: false`, so no live interoperability claim is made. No KDE
Connect, Deskflow, Bluetooth, networking or macOS state is mutated.

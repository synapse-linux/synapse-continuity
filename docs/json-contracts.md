<!-- SPDX-License-Identifier: MIT -->
# JSON contracts

Every command supports `--format text|json`. An unrecognised `--format` value is
a usage error (exit code 2), never a silent fallback to JSON. Payload bytes never
appear in argv, environment variables, logs or any of these documents: the
documents carry identifiers, counts, booleans and short diagnostic strings.

Untrusted values (a remote peer's declared identifier, a declared MIME type, a
display hostname) are emitted through the pinned core's escaping helper, so a
hostile peer cannot terminate a string early or inject a new field. The same
rule applies to the canonical state file.

## `synapse.continuity.status/v1`, `providers/v1`, `capabilities/v1`

Inventory and readiness. `providers[].ready` is capability readiness, not
executable presence. `clipboard-wayland` reports `ready: true` only when the
session socket is present and the data-control manager can be reached.

## `synapse.continuity.peers/v1`

```json
{"schema":"synapse.continuity.peers/v1","discoveryEnabled":true,
 "reason":"kdeconnect+native",
 "peers":[{"id":"peer-c2a4d3cde45a45fe","transport":"cachyos-x8664-4.local",
           "display":"cachyos-x8664-4","adapter":"native-synapse",
           "address":"192.168.5.157","port":8000,"reachable":true}]}
```

- `id` is the stable Synapse peer identity: `peer-` plus the machine identifier
  of the peer, advertised in the mDNS TXT record as `id=`. It is not derived
  from a hostname, so mDNS name-conflict renaming (`foo-2.local`, `foo-4.local`)
  does not create a new peer and two machines with the same base hostname do not
  collide. A peer that advertises no `id=` is keyed by a hash and is reported
  with `adapter` `unknown-*` / `legacy-hostname-hash`; it is never presented as
  a verified Synapse peer.
- `display` is the machine's first DNS label (`cachyos-x8664-4`), `transport`
  is the resolved host name (`cachyos-x8664-4.local`). Neither is identity, and
  neither is the advertised service instance name: that name is a fixed product
  string (`synapse-continuity`) and identifies nothing about the machine.
- `reachable` means the discovery pass saw the advertisement, not that a dial
  would succeed. An mDNS record can outlive its publisher: the browser cache
  and the record TTL keep a peer visible after its broker is gone, so `peers`
  can report `reachable: true` while a later `send --peer` on the same
  identifier reports `peer-unknown`. Nothing in this contract claims a live
  round trip; only a successful send does.
- `address` and `port` are the advertised dial target handed back by the mDNS
  resolver: they are reachability data, never identity, and they are not
  persisted, because an address follows DHCP while the peer identifier does
  not. `port` is `0` and `address` empty when a peer was seen but never
  resolved. - Every string field of an envelope is scanned with one rule: a `"` terminates
  the value unless it was escaped, and an empty value is an empty string. An
  earlier condition copied the first byte unconditionally, which made `"x":""`
  read its own closing quote as content and continue into the following keys.
  Raw control characters inside a string are rejected, because they must arrive
  escaped; otherwise a newline could make one record look like two.
- IPv4 is preferred when a peer resolves on both families: a
  link-local IPv6 target is kept only when nothing better was resolved, and an
  IPv6 never overwrites an IPv4.
- `reason` is `native-synapse` when the discovery pass used the Synapse mDNS
  service type, `kdeconnect` when only the KDE Connect service was visible,
  `kdeconnect+native` when both were, and `disabled` when discovery is off.

## `synapse.continuity.messages/v1`

```json
{"schema":"synapse.continuity.messages/v1","count":1,"messages":
 [{"id":"message-1790543023-ca3e","peer":"peer-pc","kind":"url","title":"CI build",
   "body":"https://example.com/build/42","bytes":28,"originProven":false,
   "trust":"unattested"}]}
```

- A message is an inbox item addressed to the user, not a file and not a
  clipboard write. It arrives under the declared MIME
  `application/x-synapse-message+v1` carrying `{"kind","title","body"}`, where
  `kind` is `text` or `url` and the body is bounded at 4096 bytes: longer
  content is a file transfer, which is the capability that already handles
  large payloads.
- `bytes` is the length of the message content, not the size of the JSON
  document that carried it.
- Nothing is applied when a message arrives: no clipboard write, no file, no
  command. It survives until an explicit consented `message dismiss`, because
  reading a message does not remove it. The spool is removed at receipt, since
  no later apply path could consume it.
- `trust` and `originProven` come from the transport, never from the payload: a
  peer cannot mark itself attested by writing fields into its own document.

## `synapse.continuity.device/v1`

```json
{"schema":"synapse.continuity.device/v1","peer":"peer-0808af4aefae4fa8",
 "hostname":"cachyos-x8664","os":"Arch Linux","kernel":"7.1.8-1-cachyos",
 "arch":"x86_64","batteryPercent":100,"batteryStatus":"Full","acOnline":true,
 "uptimeSeconds":3993556,"memTotalKb":131005376,"memAvailableKb":111801432,
 "reportedAt":1790551826,"version":"0.1.0-alpha.1","read_only":true,
 "originProven":false,"trust":"unattested"}
```

- This is read-only inventory of the local machine: no mutation, no provider
  call, no session bus. `version` and `read_only` are added by the local
  report; a document that travels to a peer carries the base fields only.
- A field the probe could not observe is `null` in JSON and omitted in text,
  never a placeholder. `batteryPercent` is `null` when there is no battery and
  `acOnline` is `null` when the power source class is absent: an invented
  battery percentage would be a false capability claim.
- The power supply class is enumerated rather than a device name guessed,
  because a laptop, a desktop and a virtual machine do not agree on one.
- Unquoted numeric literals are scanned by `continuity_scan_number`, not by the
  string scanner: a document mixes types deliberately, and a string-only parser
  silently drops every number in the report without raising an error.

## `synapse.continuity.peer-status/v1`

```json
{"schema":"synapse.continuity.peer-status/v1","count":1,"reports":
 [{"schema":"synapse.continuity.device/v1","peer":"peer-pc",
   "hostname":"cachyos-x8664","uptimeSeconds":3993478,"originProven":false,
   "trust":"unattested"}]}
```

- `reports` are documents peers chose to share. They are self-declared and
  unverified: `originProven` is false and `trust` is `unattested` for every
  record, whatever the document itself claims.
- A record is keyed by the identity the **transport** declared, never by the
  identifier inside the document, so a report cannot choose which peer it is
  stored under. One record per peer: a newer report replaces the older one,
  because a report describes the machine as it is now.
- A report older than the stored one is refused with `status-stale`. Without
  that guard a replayed or timestamp-less document could empty a current record.
  Other refusals are `status-document` (wrong schema or an unreadable
  document), `status-too-large` and `status-read`.
- Because the transport is still unauthenticated, any peer that declares an
  identifier can replace the report stored under it. This is the trust gap
  pairing removes; it is not hidden by presenting an unverified report as a
  verified one.

## Broker command parameters

`daemon <command> [<params-json>]` sends a versioned request with an optional
parameter body. Parameters are machine fields — identifiers, consent, paths,
ports, counts — never payload content, so passing them does not place payload
bytes in argv. A command that requires a parameter and does not receive one is
refused with `id-required`, `consent-required`, `path-required` and friends
rather than defaulting.

## `synapse.continuity.message-receive/v1`

```json
{"schema":"synapse.continuity.message-receive/v1","id":"message-1790543023-ca4d",
 "peer":"peer-pc","kind":"text","bytes":22,"trust":"unattested","originProven":false}
```

A refusal is explicit and recorded on the daemon side: `message-kind` (a kind
other than `text` or `url`), `message-body` (empty, oversized or containing
control characters other than tab and newline), `message-url` (a `url` body
without an authority separator) and `message-too-large`. A hostile `kind` is
refused without recording anything.

## `synapse.continuity.message-notify/v1`

```json
{"schema":"synapse.continuity.message-notify/v1","id":"message-1790553492-a800",
 "notified":true,"notifyId":1465,"notifiedBy":"session","recordedBy":"broker"}
```

- `notifiedBy` is always `session`: the presentation goes to
  `org.freedesktop.Notifications` on the user session bus, which the broker must
  not open. The CLI is the session helper. This is a desktop-session mutation,
  so it happens only when the operator names the message: an arriving message is
  never presented automatically, and presenting does not consume the record.
- `recordedBy` is `broker` or `direct`, the same distinction as `appliedBy` and
  `savedBy`: the broker stores the fact when it owns the state document.
- `notifyId` is the identifier the notification daemon assigned. A reply
  without one is reported as `notify-no-id`, because a presentation that cannot
  be correlated is not a delivery.
- Refusals are attributable: `no-session-bus`, `notify-daemon-absent`,
  `notify-timeout`, `notify-denied`, `notify-refused`, `notify-no-id`. When the
  notification is already on screen and only the recording fails, the message
  says so instead of claiming the presentation failed.
- `messages/v1` carries `notifiedAt` and `notifyId` for the same reason as
  `transfers/v1` carries `appliedBy`: an operator needs to see what the session
  has already shown.

## `synapse.continuity.message-dismiss/v1`

```json
{"schema":"synapse.continuity.message-dismiss/v1","id":"message-1790543023-ca4d",
 "dismissed":true,"dismissedBy":"broker"}
```

`dismissedBy` is `broker` or `direct` for the same reason as `appliedBy` and
`savedBy`: when a broker owns the state document it applies the dismissal, and
a refusal by a live broker is final.

## `synapse.continuity.peer-send/v1` (dial-by-peer)

`ntransport send --peer <id> --file <path> [--mime <mime>]` resolves the peer
through a discovery pass and dials its advertised target, so an operator names
a peer instead of a host and a port. The document echoes what was dialled:

```json
{"schema":"synapse.continuity.peer-send/v1","sent":true,
 "peer":"peer-c2a4d3cde45a45fe","address":"192.168.5.157","port":8000,
 "mime":"application/octet-stream"}
```

A refusal is attributable and never a guess. `reason` is `peer-unknown` when the
identifier is not in the discovery pass, `peer-unaddressable` when it was seen
without a dial target, `invalid-peer-id` before an identifier is used at all, and
`discovery-unavailable` when the pass itself failed; a transport failure carries
the socket stage reason (`peer-refused`, `connection-refused`, `handshake-timeout`,
…). `ntransport send --peer <id> --message --in <file>` (or `--stdin`) sends a
message: the body is read from a file or standard input and **never from
argv**, because a command-line argument is visible in `/proc/<pid>/cmdline` to
any local process and lands in the user's persistent shell history. `--title`
is a short presentation label, not the payload. The message form dials either
by peer identifier or by the positional host and port form.

A resolution-stage refusal sets `errno` to 0: it is not a syscall failure,
and the CLI prints `errno`, so inheriting whatever the avahi client left behind
would blame the socket for a peer that was simply unknown. The positional form
`ntransport send <host> <port> <file>` is unchanged and still accepts an IPv4 or
IPv6 literal.

## `synapse.continuity.state/v1`

The canonical per-user state document, mode `0600`, written with the escaping
helper and read back with bounded parsing. `revision` advances on every accepted
change (transfer add/remove, peer sync, lease/plan write). A document that does
not parse is refused fail-closed; the CLI reports `invalid canonical state`
rather than silently replacing it.

## `synapse.continuity.clipboard/v1`

```json
{"schema":"synapse.continuity.clipboard/v1","ready":true,"retained":true,
 "protocol":"ext-data-control-v1","reason":"written"}
```

- `ready` — the capability could be reached at all.
- `retained` — the compositor actually pulled the offered payload. This is the
  acceptance criterion for a write. `ready: true` with `retained: false` is a
  failed write.
- `reason` — `written` (pulled), `send-failed` (the compositor requested the
  offer but copying the payload to its descriptor failed), `not-retained`
  (offered, nobody pulled within the bounded window), `set` (the compositor
  accepted the offer but did not pull — treated as a failure), `cancelled` (the
  puller aborted), plus the probe reasons `no-compositor`,
  `no-data-control-manager`, `connect-failed`,
  `manager-bound`, `wlr-adapter-available`.
- `clipboard write` exits non-zero unless `retained` is true. `transfer accept`
  refuses to consume a payload the compositor did not retain: the pending
  payload file, its mode `0600` record and its state entry all survive so the
  operator can retry or inspect.

Physical acceptance results (see `.work/` evidence): a KWin seat with a
clipboard manager retains `text/plain;charset=utf-8` payloads byte-exactly
(75000 bytes written, 75000 read back, identical SHA-256). The same seat does
not retain an `application/octet-stream` offer (`retained: false`), and a
seat-side text manager that re-encodes invalid UTF-8 will normalise a binary
payload declared as text (replacement characters, larger read-back). Declare
binary payloads with a binary MIME type; if the seat does not retain them, the
clipboard is not the right capability surface for that payload.

## `synapse.continuity.clipboard.read/v1`

```json
{"schema":"synapse.continuity.clipboard.read/v1","ready":true,
 "mime":"text/plain;charset=utf-8","bytes":75000}
```

Written only after the payload was copied to `--out`; the MIME is the one the
offer actually carried, which may differ from the requested one.

## `synapse.continuity.transfers/v1`, `transfer-accept/v1`

`transfer pending` lists captured payloads with the declared MIME and exact
byte count, plus the absolute payload path. `transfer accept <token>` validates
the token against `transfer-[a-z0-9.-]+` before it is used as a path component,
requires the compositor to retain the payload, and only then removes the record
and unlinks the payload file. `appliedBy` names the process that performed the
apply: `broker` when the running broker owned the state and payload, `direct`
when no broker was reachable. A live broker that refuses is final — the client
does not fall back to its own apply path, because that would bypass the
broker's retention gate.

```json
{"schema":"synapse.continuity.transfer-accept/v1","id":"transfer-…-…",
 "applied":true,"retained":true,"appliedBy":"broker"}
```

## `synapse.continuity.transfer-save/v1`

A text seat has no clipboard surface for a binary payload, so a captured
payload can be saved to an operator-chosen destination instead of being applied.
`transfer save <token> --out <file>` asks for consent, then has the broker copy
the payload with `O_CREAT | O_EXCL` and mode `0600`. Saving does not consume the
pending record: the transfer stays listed so it can still be applied or
discarded, and a partially written destination is removed rather than left
behind. A destination that already exists — file or directory — is refused.

```json
{"schema":"synapse.continuity.transfer-save/v1","id":"transfer-…-…","saved":true,
 "bytes":65536,"path":"/home/user/incoming.bin","savedBy":"broker"}
```

## `synapse.continuity.daemon/v1`

```json
{"schema":"synapse.continuity.daemon/v1","tcpPort":45951,"advertised":true,
 "mdns":"on","advertiseReason":"none"}
```

`tcpPort` is `null` when the broker was started without `--tcp-port`: the broker
does not open a remote peer surface unless it is requested, and it never reports
a port it does not listen on. `advertiseReason` carries the last advertisement
stage failure (`no-client`, `no-group`, `avahi-<errno>`, `group-failed`, …) with
`none` when nothing failed.

## `synapse.continuity.advertise/v1`

```json
{"schema":"synapse.continuity.advertise/v1","committed":true,"port":45919,
 "reason":"advertised"}
```

`port` is the requested port, including on a failed publication; an early
failure no longer changes it to zero. Zero means no port was supplied.
`committed` is Avahi group acknowledgement, not per-interface reachability or
application readiness.

`committed: false` is a failed command (exit code 1). `reason` is `no-port`
when no port was given, `no-identity` when the machine identity cannot be
resolved, `disabled` when mDNS is off, `commit-failed` when the entry group
could not be committed, and `timeout` when the commit did not establish within
the bounded window.

## `synapse.continuity.peer-serve/v1`, `peer-send/v1`, `peer-receive/v1`

Native peer transport documents. `peer-serve/v1` reports the listening port and,
after the exchange, the peer's declared identifier, the declared MIME and the
exact byte count. A stream that stops early or overshoots the declared count
fails closed with no output file, so a partial payload is never reported as a
completed transfer. Failure messages carry `reason=` from the transport stage
that failed (`handshake-charset`, `meta-charset`, `short-stream`, `sealing`,
`chunk-timeout`, …).

## `synapse.continuity.loopback/v1`, `native-tcp-loopback/v1`, `peer-loopback/v1`,
`selftest/v1`

Self-contained fixtures. They prove framing, sealed-`memfd` handoff and content
equality inside one machine. They are not interop evidence; no peer trust is
claimed by any loopback result.

## `synapse.continuity.plan/v1`, `leases/v1`, `routes/v1`, `rollback/v1`

Route planning and lease state. `routes/v1` reports `automaticRouting: false`
and `revision: 0` while no plan has been applied. `route apply` detects a stale
`--revision` because the document revision now advances on every accepted
change.

## `synapse.continuity.error/v1`

Emitted by the daemon IPC for a failed command. `error` is a fixed identifier
from the stage that refused: `unknown-command`, `consent-required`, `id-required`,
`path-required`, `mime-required`, `payload-required`, `invalid-token`,
`invalid-mime`, `unknown-transfer`, `state-path`, `state-load`, `state-remove`,
`state-save`, `payload-unavailable`, `payload-size-mismatch`, `payload-invalid`,
`apply-failed`, `destination-exists`, `destination-open`, `destination-write`,
`destination-truncated`, `destination-fsync`, `destination-close`. A request that
violates the framing contract (a declared descriptor flag with no descriptor, or
a descriptor without the flag) is closed without any response. Human-facing CLI
errors go to stderr in `en_US` and never contain peer payload bytes.

## `synapse.continuity.message/v1`

The broker IPC request envelope. `command` selects the operation, `params` is an
optional object whose fields depend on the command, and `seq` is echoed in the
response frame. Payload bytes are never part of this document: they ride on one
descriptor attached to the request frame with `SCM_RIGHTS`, and the frame flag
`0x0001` declares that attachment.

```json
{"schema":"synapse.continuity.message/v1","seq":1,"command":"clipboard.write",
 "params":{"mime":"text/plain;charset=utf-8"}}
```

| command | params | payload descriptor |
| --- | --- | --- |
| `status`, `providers`, `capabilities`, `peers`, `routes`, `state`, `loopback` | — | none |
| `transfer.list` | — | none |
| `transfer.accept` | `id`, `consent: "confirmed"` | none (payload is broker-owned) |
| `transfer.save` | `id`, `path`, `consent: "confirmed"` | none (payload is broker-owned) |
| `clipboard.write` | `mime` | required |

A request without the `schema` field keeps working for the read-only commands
listed above and is refused for every other command, so an unversioned client
cannot reach an apply path. Field scanning tolerates insignificant whitespace,
including a pretty-printed document from a foreign peer.

The accepted payload descriptor must be a sealed `memfd`: `F_GET_SEALS` has to
report `F_SEAL_WRITE` and `F_SEAL_SHRINK`, the object must be a regular file,
and its size must be between 1 byte and `8 MiB` (`CONTINUITY_NATIVE_MAX_TRANSFER`).
A regular file path, an unsealed `memfd`, an empty payload and an oversized
payload are refused with `payload-invalid`. This is what keeps a client from
making the broker read a file chosen by someone else with the broker's own
authority.

## Loop suppression

A peer transport handshake that declares this machine's own identity is refused
with `reason=self-loop` before any payload is accepted, spooled or recorded, and
the client reports `reason=peer-refused`. Discovery drops a service whose
advertised `id=` equals this machine's identity, so a broker never lists itself
as a peer. A caller may declare a stand-in identifier (`peer-…`) so an
in-process fixture or a single-host rig can represent a second machine; that is
a test stand-in, not an interop or trust claim, and a declared identifier stays
unverified display data with `trust: "unattested"`.

## `synapse.continuity.media-players/v1`, `media-command/v1`, `peer-media/v1`

- `media players` probes `org.mpris.MediaPlayer2.*` on the user session D-Bus
  (CLI only, bounded 150 ms per-call and 5 s total deadline, max 16 players) and
  derives owner-scoped handles `player-<16-hex>` so a restarted service cannot
  inherit a stale handle.
- `media command <player-id> <play|pause|play-pause|stop|next|previous|seek-relative|seek-to>`
  verifies `CanControl` and the action's required capability (`CanPlay`,
  `CanPause`, `CanGoNext`, `CanGoPrevious`, `CanSeek`) and re-checks the D-Bus
  unique owner immediately before invoking the method (`synapse.continuity.media-command/v1`).
- `media send` shares a bounded snapshot (`application/x-synapse-media+v1`) with
  a peer; `peers media` emits `synapse.continuity.peer-media/v1` (`trust: "verified"`
  on `--crypto required`, `"unattested"` on legacy plaintext).

## `synapse.continuity.clipboard-send/v1`, `message-copy/v1`, `file-send/v1`

- `clipboard send` reads the local Wayland selection directly into a write-sealed
  `memfd` and streams it over the peer channel (`--crypto` or native TCP) with
  `SHA-256` integrity metadata and zero temporary files on disk.
- `message copy <token>` copies a `text` or `url` inbox item into the local
  retention-verified Wayland clipboard after `[y/N]` consent without removing
  the inbox record (`copiedBy: "broker" | "direct"`).
- `file send` attaches a sanitized basename (`fileName`, no path separators or
  control bytes) and hex `sha256` digest to the transfer metadata envelope;
  both receipt and `transfer save` reject mismatched digests fail-closed
  (`sha256-mismatch` / `payload-sha256-mismatch`).

## `synapse.continuity.handoffs/v1`, `handoff-send/v1`, `handoff-accept/v1`, `handoff-dismiss/v1`

- `handoff send` transmits a TTL-bounded (`30..3600` s) activity offer under
  `application/x-synapse-handoff+v1` allowing only `https://`, `http://`, and
  `synapse://` URIs and reverse-DNS `appId` tokens (`[A-Za-z0-9._-]+`).
- `handoff list` reports active and expired offers (`synapse.continuity.handoffs/v1`);
  `handoff accept <token> [--open]` enforces `[y/N]` consent and non-expired TTL,
  never evaluates shell strings, and optionally opens `http(s)://` URIs via
  direct `execv("/usr/bin/xdg-open", ...)`.

## `synapse.continuity.ring-status/v1`, `ring-send/v1`, `rings/v1`, `ring-alert/v1`

- `ring` is disarmed by default (`ring-disarmed`). `ring arm [--duration 60..86400] [--require-verified]`
  enables bounded reception with a 10-second per-peer rate limit (`ring-rate-limited`).
- `ring alert <token>` runs in the CLI session helper to deliver a critical-urgency
  `org.freedesktop.Notifications` alert (and optional system bell) and records
  `notifyId` + `alertedAt` via the broker (`ring.alert`).

## `synapse.continuity.input-receiver/v1`, `input-share/v1`

- `input receive --peer <id>` requests a local `org.freedesktop.portal.RemoteDesktop`
  EIS descriptor and arms `synapse-continuityd` (`input.receive.arm`) with
  `SO_PEERCRED` PID ownership (`owned: true`) and a bounded lease (`1000..300000` ms).
- `input share --peer <id> --edge <left|right|top|bottom>` negotiates a local
  `org.freedesktop.portal.InputCapture` EIS stream and streams keyboard/pointer
  frames over `SC1` `input/v1` with a 500 ms heartbeat and 2 s fail-closed
  key/button neutralization.

## `synapse.continuity.capabilities/v2`, `snapshot/v1`, `watch-heartbeat/v1`

- `capabilities registry [--peer <id>] --format json` returns the shared C17 registry
  (ADR-0009): `platform`, `summary{total,implemented,locallyAvailable,readyAndAuthorized,sessionActive}`
  and `capabilities[]` with `id`, `slug`, `contract`, `implemented`, `compiled`,
  `locallyAvailable`, `remoteSupported`, `userAuthorized`, `sessionActive`,
  `testQualified`, `releaseQualified`, `temporarilyUnavailable`, `unavailableReason`.
  Bare `capabilities` keeps `synapse.continuity.capabilities/v1`.
- `snapshot --format json [--peer <id>] [--process <name>] [--title <text>]` aggregates
  `display`, `dashboards`, `dashboardResolve`, `identity`, `device`, `providers`, `trust`,
  `peersStatus`, `transfers`, `messages`, `handoffs`, `peerMedia`, `ringStatus`, `rings`,
  `localMedia` and `capabilityRegistry` (a section is `null` when its handler fails).
- `watch [--interval-ms 100..10000]` streams NDJSON snapshots on change plus
  `{"schema":"synapse.continuity.watch-heartbeat/v1","seq":N,"generatedAtMs":T}`.

## `synapse.continuity.pair-invite/v1`

`trust invite [--host H] [--port P] [--label L] [--qr svg|utf8|none] --format json`:

```json
{"schema":"synapse.continuity.pair-invite/v1","peerId":"peer-…","fingerprint":"sha256:…",
 "uri":"synapse://pair/v1?p=peer-…&k=<43 base64url>&f=<8 hex>&h=…&t=52419&l=…",
 "qrModules":37,"qrSvg":"<svg …>"}
```

`trust accept-uri --uri <link> [--label L] --format json` returns
`trust-mutation/v1` with `action:"accept-uri"`, `status:"trusted"`, `peerId`,
`fingerprint`, `sas`, `host`, `port`; rejection reasons include `invalid-scheme`,
`unknown-parameter`, `invalid-pubkey`, `fingerprint-mismatch`, `invalid-host`,
`invalid-port`, `self-pair-rejected`.

## `synapse.continuity.capability-grants/v1`, `peer-receive-denied/v1`

- `grants list [--peer <id>]`, `grants set --peer <id> --scope <files|clipboard|clipboard-sync|handoff|input|media|ring|ai-agent> --allow|--deny [--ttl <s>]`,
  `grants revoke --peer <id>`:

```json
{"schema":"synapse.continuity.capability-grants/v1","peers":[{"peerId":"peer-…","grants":{
 "files":{"allowed":true,"effective":true,"explicit":false,"expiresAt":0,"updatedAt":1798700000}, …}}]}
```

- Receivers enforce grants before storing a payload. The Linux daemon prints
  `{"schema":"synapse.continuity.peer-receive-denied/v1","peer":"…","scope":"files","reason":"capability-denied-by-user"}`;
  the portable receiver answers the sender with `{"ok":false,"error":"<reason>","scope":"<scope>"}`
  and the sending CLI reports that reason. Reasons: `capability-denied-by-user`,
  `capability-grant-expired`, `explicit-grant-required`, `grant-store-corrupt`.

## `synapse.continuity.activity-handoff/v2`, `activities/v2`, `activity-handler/v1`, `activity-resume/v2`

- Wire MIME: `application/x-synapse-activity-handoff+v2` (mapped to M04 grant scope
  `handoff`). Public C17 SDK header: `include/synapse/continuity_handoff_sdk.h`
  (ADR-0011).
- `handoff publish`: sends a TTL-bounded (`30..3600` s) activity carrying
  `resourceId`, `appId`, `family` (`code-ide|document|media|synapse-workspace|web`),
  `uri` (allowlisted `https://|http://|synapse://|workspace://` or empty),
  `relativePath` (no leading slash, no `..`, no `:`), `documentRevision`
  (`sha256:<64hex>` computed automatically when `--local-file` is passed),
  `openMode` (`view|edit|resume-playback`), `page`, `cursorLine`, `cursorColumn`,
  selection span, `playbackPositionMs`, and flat `logicalState`.
- `handoff activities [--format text|json]` returns `synapse.continuity.activities/v2`
  (also included in `snapshot.activitiesV2`).
- `handoff handler register|list|remove` manages declarative local handlers
  (`synapse.continuity.activity-handler/v1`). Remote payloads never supply
  executables or shell strings.
- `handoff resume <id> [--local-file <path>] [--on-conflict abort|open-local-at-anchor|open-side-by-side|transfer-latest-first] [--dry-run] [--launch] [--yes]`
  returns `synapse.continuity.activity-resume/v2` with `conflictStatus`
  (`not-applicable|matched|revision-mismatch|local-missing`), `requiresResolution`,
  `canLaunch`, `keepPending`, `consumed`, `launched`, `localRevision`,
  `remoteRevision`, `resolvedFile`, `sidecarPath`, and expanded `argv[]`.

## `synapse.continuity.file-stream/v2` (`file-streams/v2`, `file-stream-send/v2`, `file-stream-save/v2`)

- Wire MIME: `application/x-synapse-file-stream+v2`, mode `file-stream-v2`
  (mapped to M04 grant scope `files`; ADR-0012).
- `file stream-send [--peer <id>|<host> <port>] --path <file|dir> [--transfer-id <id>] [--on-duplicate rename|skip|overwrite]`
  streams 64 KiB `SYC4` AEAD records directly from disk with pre-flight free-space
  check, byte-offset resume, and streaming SHA-256 verification.
- `file streams [--format text|json]` returns `synapse.continuity.file-streams/v2`
  (also included in `snapshot.fileStreamsV2`) with `transferId`, `batchId`,
  `peer`, `relativePath`, `fileName`, `sha256`, `totalBytes`, `receivedBytes`,
  `progressPercent`, `speedBps`, `etaSeconds`, `state`, and `duplicatePolicy`.
- `file stream-save <id> --out <path> [--on-duplicate rename|skip|overwrite]`
  verifies SHA-256 and returns `synapse.continuity.file-stream-save/v2`.
- `file stream-pause <id>` preserves `.part` for resume; `file stream-cancel <id>`
  deletes `.part`.

## `0.1.0-alpha.2` Cross-Platform & Extension Schemas (`M02`–`M13`)

| Schema Identifier | Producer | Purpose |
| :--- | :--- | :--- |
| `synapse.continuity.capabilities/v2` | `capability_registry.c` | Dynamic 24-capability runtime evaluation (`implemented`, `compiled`, `locallyAvailable`, `remoteSupported`, `userAuthorized`, `sessionActive`, `testQualified`, `releaseQualified`, `temporarilyUnavailable`, `unavailableReason`). |
| `synapse.continuity.snapshot/v1` | `main.c` / `sc_cli_main.c` | Aggregated single-call GUI state snapshot (`identity`, `trust`, `transfers`, `handoffs`, `ring`, `capabilities`) used by reactive `watch` NDJSON streaming (`M03`). |
| `synapse.continuity.pair-invite/v1` | `pairing_grants.c` | Compact tamper-checked `synapse://pair/v1?...` invite URI and ISO/IEC 18004 QR code payload (`M04`). |
| `synapse.continuity.capability-grants/v1` | `pairing_grants.c` | Per-peer granular grants (`files`, `clipboard`, `clipboard-sync`, `handoff`, `input`, `media`, `ring`, `ai-agent`) with optional TTL and immediate revocation (`M04`). |
| `synapse.continuity.file-stream/v2` | `file_stream_v2.c` | 64 KiB chunked streaming file & directory transfer with `.part` resume, SHA-256 verification, and free-space guard (`M05`). |
| `synapse.continuity.clipboard-sync/v2` | `clipboard_sync_v2.c` | Opt-in multi-MIME clipboard sync (`text/plain`, `text/uri-list`, `text/html`, `image/png`) with sensitive-content exclusion, SHA-256 anti-loop ring, and redacted status (`M06`). |
| `synapse.continuity.clipboard-history/v1` | `clipboard_sync_v2.c` | Persistent multimedia clipboard history (`text`, `image`, `color`, `url`, `code`, `files`) with pin/delete/clear and split-pane quick picker (`M06-UI`). |
| `synapse.continuity.activity-handoff/v2` | `activity_handoff_v2.c` | Versioned cross-app activity resume (URI, revision, page, line/column, selection, playback position, conflict policy) backed by `include/synapse/continuity_handoff_sdk.h` (`M07`). |
| `synapse.continuity.input-topology/v2` | `input_topology_v2.c` | 2D relative screen arrangement, DPI-aware edge crossing resolution, and configurable emergency local return chord (`M08`). |
| `synapse.continuity.agent-integrations/v1` | `agent_automation_v1.c` | Read-only discovery of optional Synapse companion applications (`suiteRequired: false`) (`M13`). |
| `synapse.continuity.agent-staged/v1` | `agent_automation_v1.c` | Fail-closed M04 `ai-agent` staged handoff proposals (`awaiting-human-consent`, `clipboardReadable: false`) requiring explicit human approval (`M13`). |

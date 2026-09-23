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
 "reason":"native-synapse",
 "peers":[{"id":"peer-0808af4aefae4fa8","transport":"cachyos-x8664-2.local",
           "display":"cachyos-x8664-2.local","adapter":"native-synapse",
           "reachable":true}]}
```

- `id` is the stable Synapse peer identity: `peer-` plus the machine identifier
  of the peer, advertised in the mDNS TXT record as `id=`. It is not derived
  from a hostname, so mDNS name-conflict renaming (`foo-2.local`, `foo-4.local`)
  does not create a new peer and two machines with the same base hostname do not
  collide. A peer that advertises no `id=` is keyed by a hash and is reported
  with `adapter` `unknown-*` / `legacy-hostname-hash`; it is never presented as
  a verified Synapse peer.
- `display` and `transport` are display-only. They are never identity.
- `reason` is `native-synapse` when the discovery pass used the Synapse mDNS
  service type, `kdeconnect` when only the KDE Connect service was visible, and
  `disabled` when discovery is off.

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
- `reason` — `written` (pulled), `not-retained` (offered, nobody pulled within
  the bounded window), `set` (the compositor accepted the offer but did not
  pull — treated as a failure), `cancelled` (the puller aborted), plus the
  probe reasons `no-compositor`, `no-data-control-manager`, `connect-failed`,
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
and unlinks the payload file.

```json
{"schema":"synapse.continuity.transfer-accept/v1","id":"transfer-…-…",
 "applied":true,"retained":true}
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

Emitted by the daemon IPC for a failed command, with a fixed `code` and a short
reason. Human-facing CLI errors go to stderr in `en_US` and never contain peer
payload bytes.

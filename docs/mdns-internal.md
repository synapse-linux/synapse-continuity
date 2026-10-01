<!-- SPDX-License-Identifier: MIT -->
# Internal mDNS substrate

`src/mdns.h` and `src/mdns.c` are a policy-free, private C17 substrate over
Avahi. They are compiled into both Continuity executables, not installed as a
library or introduced as a daemon. The only direct dependencies of a standalone
consumer are libc, avahi-client and avahi-common. They do not include Continuity
or libsynapse-core headers, use application state, open a session bus, present
notifications or choose a peer identity. Avahi's existing system service remains
the provider; no new registry or authoritative backend is introduced.

This is preparation for reuse, not a versioned shared ABI, a named shared
product, packaging approval or integration with a second application. Repository,
installation, ownership and cross-project compatibility decisions remain open.
Network acquisition does not move into the libc-only libsynapse-core.

## Discovery

`synapse_mdns_browse(type, domain, window_ms, observer, userdata, report)` accepts
an arbitrary valid DNS-SD service type and optional domain. Its window is
1..60000 ms, measured monotonically after browser creation. Client creation uses
Avahi's API and is outside that poll window. Each successful resolution invokes
a caller-owned callback with a borrowed record:

- instance, type, domain and resolved host (256-byte buffers);
- address (48-byte buffer), port, interface index and concrete address family;
- opaque TXT bytes and entry count, without application-specific interpretation.

There is no observation-count cap, caching, stable identity, self suppression,
deduplication, preferred family, inferred trust or readiness. An observer returning
false ends the pass; pending resolvers are explicitly cancelled before its stack
context expires. At most 64 concurrent resolvers are admitted. Overflow is
reported by `report.limited`, not disguised as a complete inventory. Individual
resolution failures are counted. Browser/poll failures and an unavailable backend
return an explicit failure and stage reason, distinct from successful emptiness.

The complete protocol-bounded TXT RDATA is retained in one reused, heap-backed
record (maximum 65535 bytes; maximum 255 bytes per entry). There is deliberately
no first-N-keys cap: an identity or compatibility field must not disappear merely
because other keys precede it. Invalid/oversized provider data sets
`txt_truncated` and `report.limited`. Records and their byte spans are valid only
inside the callback. `synapse_mdns_txt_next` iterates raw length-prefixed entries;
`synapse_mdns_txt_value` supplies optional ASCII-case-insensitive DNS-SD key
lookup. Missing keys, key-only flags, empty values and binary values including
NUL remain distinct. Duplicate keys retain first-match semantics and unknown
keys are preserved.

Avahi may select IPv6 without also returning IPv4 for a particular observation.
The substrate reports what resolved, including its interface; it does not
manufacture an IPv4 target or promise dialability of a scoped link-local address.

## Publication and lifetime

The caller supplies instance, service type, optional domain, nonzero port and
up to 16 opaque TXT entries of at most 255 bytes each. Startup validates them and
copies all metadata into an opaque owned handle. A caller can immediately reuse
its input buffers. No pointer to application stack metadata survives startup.
A failed startup allocation/client creation returns no handle and an explicit
reason. With recovery enabled, a failed entry group retains the client/poll for
later retries. Without recovery it remains a one-attempt probe.

The handle alone owns the poll, client and current entry group. Construction
callbacks may be synchronous. Resource replacement/freeing is deferred outside
callback dispatch, so shutdown never relies on stale resource mirrors. Stop is
idempotent and clears the caller's handle. The API is sequential/single-owner;
it is not a concurrent cross-process registry.

Establishment is reported only after Avahi acknowledges it. Client collision,
re-registration or failure and group collision/failure invalidate the live
state. A failed group is rebuilt, a dead client is replaced, and retry attempts
are separated by at least three monotonic seconds, including after the initial
attempt. `retries` counts recovery attempts, not poll passes. The nonblocking
poll pass does not restart the host's Avahi service or change its configuration;
client reconnection still uses Avahi's client API. A committed group is not
proof of per-interface reachability, a remote connection, authenticated origin
or functional application readiness.

## Continuity-owned projection

`ndiscovery.c` chooses `_synapse-continuity._tcp`, validates TXT `id`, derives the
historical fallback hash for missing/invalid IDs, suppresses declared self,
projects display/FQDN data, merges by peer identifier and upgrades IPv6 to IPv4
when both are observed. Native records still append after KDE Connect's **session
D-Bus** provider into the existing 16-peer aggregate; KDE is not an mDNS browser.
The historical seconds-rounded native browse window remains about 2..3 seconds.
Addresses/ports are transient reachability and never persisted as identity.

`nadvertise.c` owns `synapse-continuity`, the native service type and the three
TXT entries `synapse=1`, `id=...`, `version=1`. It keeps the existing facade and
CLI/daemon JSON schemas and reason vocabulary. Persistent recovery now resides
in the neutral handle, including replacement and safe teardown.

Two intentional corrections are not hidden as a behavior-preserving refactor:

- `advertise/v1.port` retains the requested port even if publication fails;
  previously early returns reported zero.
- A TXT identity containing embedded NUL is invalid in its entirety, rather than
  accepting a valid-looking prefix. It follows the existing invalid-ID fallback;
  no trust is conferred.

## Validation

`make test` includes two network-free fixtures in addition to the existing
suite. `mdns-fixture.c` substitutes Avahi client/poll calls (it never links
avahi-client), exercising arbitrary non-Continuity service/TXT data, both
families, bounds, cancellation, failures, metadata ownership, collision after
establishment, re-registration, reconnection and retry spacing. `mdns-policy.c`
tests the production Continuity facades against fake observations: ID/fallback,
self filtering, IPv4 upgrade/no downgrade, late TXT identity, peer cap, native
TXT composition and the failed requested-port report. These tests do not prove
physical network availability.

`tests/mdns-pilot.c` is a separate **opt-in rig consumer**, never installed or
run by `make test`. It can be built independently:

```sh
cc -std=c17 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc \
  tests/mdns-pilot.c src/mdns.c $(pkg-config --cflags --libs avahi-client) \
  -o /tmp/synapse-mdns-pilot
```

Its `publish` mode accepts service metadata only, has a finite lifetime and
handles termination; `browse` emits observations. Do not pass credentials or
payloads as TXT. Explicit rigs compare retained BEFORE/AFTER contracts, exercise
same-process native collision recovery and a launcher-shaped, non-Continuity
service on two hosts, alongside native peer dialing and byte-exact receipt.
That consumer is a test, not an implemented AI launcher. Rig evidence stays
under `.work/`; target ISA qualification remains a separate artifact gate.

<!-- SPDX-License-Identifier: MIT -->
# mDNS library boundary

The policy-free substrate first prepared in this repository at `8780774` has
been extracted to the owner-authorized independent **libsynapse-mdns** source
repository. This retained document path records the transition; `src/mdns.h/.c`
and generic fixtures are no longer authoritative copies in Continuity. Their
qualified historical source/evidence remain intact. Provenance and the inherited
Continuity MIT notice are retained by the library; no upstream code is relicensed.

## Versioned dependency

Continuity consumes `<synapse/mdns.h>` through pkg-config `synapse-mdns >=
0.1.0-alpha.1`, with supported API/ABI major **1** and dynamic SONAME
`libsynapse-mdns.so.1`. The ELF symbols are versioned `SYNAPSE_MDNS_1.0`.
`MDNS_ROOT` selects an isolated installed SDK via its pkg-config sysroot, not a
sibling source checkout. No build rule compiles/copies the library implementation.
The normal installed SDK can be selected without `MDNS_ROOT`.

Both main functions check the side-effect-free runtime API major before command
work, state creation or broker socket binding. An unsupported header fails
compilation; missing/old SDK fails build explicitly; missing runtime library or
unsupported runtime major refuses startup. These are not permission to invoke
another provider, parse human output or embed a private implementation. The
library is an alpha candidate: staging and source development do not establish
an accepted release, package deployment, target ISA or image inclusion.

## Consumer-owned behavior

`ndiscovery.c` chooses `_synapse-continuity._tcp`, validates `id`, derives the
existing fallback hash, suppresses declared self, projects display/FQDN, merges
by peer ID and upgrades IPv6 to IPv4 when observed. Native observations append
after KDE Connect's **session D-Bus** provider into the existing 16-peer aggregate.
The historical seconds-rounded native window stays about 2..3 s. Addresses and
ports are transient reachability, never persisted identity or verified origin.
A choice among multiple IPv4 interfaces is not standardized by this extraction.

`nadvertise.c` owns instance `synapse-continuity` and TXT `synapse=1`, `id=...`,
`version=1`; existing facade, CLI/daemon schemas and reason vocabulary remain.
Publisher resources, complete protocol-bounded TXT data and bounded recovery
belong to the library. A committed group is Avahi acknowledgement, not readiness,
remote receipt, per-interface reachability or trust. The requested-port and
embedded-NUL-ID corrections already qualified in the internal extraction remain.
No crypto, pairing, additional provider, application authority or Avahi service
restart/configuration change was introduced.

## Independent authority

The library has only libc/Avahi direct dependencies. It is not libsynapse-core,
a Continuity-hosted registry or a new daemon. Caller-supplied service/TXT values
stay data. Identity, self filtering, deduplication, engine policy, authoritative
state, confirmations, feature JSON and presentation remain consumers' concerns.
Synapse AI Manager remains planning-only; authorizing the shared dependency does
not authorize that suite's source, naming, packaging or automatic LAN exposure.
The separate multiprotocol-registry proposal is not implemented by this library.

## Validation

The library owns mechanical mock Avahi tests, shared/static/C++ public consumers,
SDK/SONAME/export checks and its opt-in finite `mdns-pilot` rig consumer. Those
normal tests do not announce on the real network. Continuity owns
`tests/mdns-policy.c`, its existing feature suite and `tests/mdns-dependency.py`.
The latter accepts a staged SDK and a library-owned faulty producer artifact to
check absent/old SDK, incompatible header, absent runtime and unsupported major:
no state/socket/readiness or direct fallback is allowed.

Physical rigs must consume the shared library, rather than compile a removed
module, and keep name-collision recovery, native peer dialing/byte-exact receipt
and arbitrary non-Continuity observations separate from release/ISA qualification.
Source, SDK staging, packaging and live deployment remain independent transitions.

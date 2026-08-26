# JSON contracts

All current commands are read-only. Unknown schema majors must be rejected by
consumers. Field names and enum values are ASCII protocol identifiers; payloads,
device labels, addresses and filesystem paths are absent.

## `synapse.continuity.status/v1`

Contains `version`, fixed `mode: "inventory-only"`,
`mutationEnabled: false`, a numeric summary and the provider records below.

## `synapse.continuity.providers/v1`

Each provider contains:

- `id`: fixed adapter identifier;
- `inventorySupported`: whether Phase 0 can safely inspect it;
- `installed`: local executable/service/socket evidence exists;
- `ready`: the local service or session endpoint is presently available;
- `state`: `available`, `installed`, `unavailable`, or `not-configured`;
- `reason`: a fixed metadata-only reason code.

`ready` is not evidence that a remote peer exists or that interoperability has
passed.

## `synapse.continuity.capabilities/v1`

Declares the bounded first-party capability IDs and their maturity. Phase 0 marks
only `device-status/v1` as `inventory-only`; all transfer/control capabilities
remain `planned`.

## `synapse.continuity.peers/v1`

Phase 0 always returns `discoveryEnabled: false`, reason
`phase-0-read-only`, and an empty `peers` array.

## `synapse.continuity.routes/v1`

Phase 0 always returns `automaticRouting: false`, revision zero and an empty
`routes` array. No plan/apply schema exists until a mutation implementation and
rollback contract are reviewed.

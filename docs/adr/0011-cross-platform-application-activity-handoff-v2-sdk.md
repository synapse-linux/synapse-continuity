<!-- SPDX-License-Identifier: MIT -->
# ADR-0011: Cross-Platform Application Activity Handoff v2 & Public C17 SDK

- **Status:** Accepted
- **Date:** 2027-01-01

## Context

Activity Handoff v1 (`synapse.continuity.handoffs/v1`) transferred only a bare
URI, `appId`, and title. It could not resume a source file at a specific line,
column, and selection, reopen a document at an exact page, continue media
playback at a millisecond timestamp, detect divergent local edits before opening
a stale anchor, or allow third-party applications to integrate without linking
OpenSSL, `json-c`, or POSIX-only APIs.

## Decision

1. **Zero-dependency public C17 SDK (`include/synapse/continuity_handoff_sdk.h`,
   `src/activity_handoff_v2.c`):** Shared identically across Native Linux
   (`Makefile`), CMake portable builds (GCC/Clang), Windows 10/11 (MinGW-w64),
   and macOS. Implements its own streaming O(1)-RAM FIPS 180-4 SHA-256 file
   digest (`sha256:<64hex>`), bounded JSON serialization/parsing, and atomic
   private (`0600`) persistence.
2. **Structured activity envelope (`synapse.continuity.activity-handoff/v2`,
   MIME `application/x-synapse-activity-handoff+v2`):** Carries `resourceId`,
   `appId`, `family` (`code-ide`, `document`, `media`, `synapse-workspace`,
   `web`), `uri`, `relativePath`, `documentRevision`, `title`, `openMode`
   (`view`, `edit`, `resume-playback`), `page`, `cursorLine`, `cursorColumn`,
   selection span (`selStartLine/Col`, `selEndLine/Col`), `playbackPositionMs`,
   flat `logicalState`, TTL (`30..3600` s), and transport-authoritative
   provenance (`peer`, `trust`, `originProven`).
3. **Declarative local handlers — zero remote code execution:** Target machines
   register local handlers (`activity-handlers.json`) mapping an exact `appId`
   (or `"*"` + `family`) to an absolute executable path, optional
   `workspaceRoot`, and fixed argument templates with typed placeholders
   (`{file}`, `{uri}`, `{line}`, `{column}`, `{page}`, `{position_ms}`,
   `{revision}`, `{open_mode}`, `{title}`, `{sidecar}`, selection bounds).
   Remote payloads never supply executables or shell commands; launching uses
   direct `fork()`+`execv()` on POSIX and quoted `CreateProcessA()` on Windows.
4. **Explicit revision-conflict resolution:** When a `sha256:` revision is
   present and a local file is resolved, `synapse_activity_plan_resume()`
   hashes the local file and compares digests before launching:
   - `matched`: eligible to launch immediately at the exact anchor.
   - `local-missing`: aborts and preserves the offer.
   - `revision-mismatch`:
     - `abort` (default): refuses launch, preserves the pending offer.
     - `transfer-latest-first`: refuses launch, preserves the pending offer.
     - `open-local-at-anchor`: launches against the local file without modifying it.
     - `open-side-by-side`: writes a non-destructive `0600` conflict sidecar JSON
       under `<state_dir>/conflicts/<id>.json` and launches with `{sidecar}`.
5. **M04 grant enforcement:** Both receivers map
   `application/x-synapse-activity-handoff+v2` to `CONTINUITY_SCOPE_HANDOFF`,
   refusing denied peers before storing any activity record.

## Consequences

- **Positive:** One C17 core enables IDE, document, media, and Synapse workspace
  continuity across Linux and Windows 10/11 (verified end-to-end under Wine)
  with deterministic conflict guards and zero arbitrary execution risk.
- **Pending:** Physical two-machine LAN qualification (`PHYSICAL TEST PENDING`)
  and richer QML conflict-dialog UI polish (tracked in `M14`).

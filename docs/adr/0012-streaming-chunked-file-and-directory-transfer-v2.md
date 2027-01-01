<!-- SPDX-License-Identifier: MIT -->
# ADR-0012: Constant-Memory Chunked Streaming File & Directory Transfer v2

- **Status:** Accepted
- **Date:** 2027-01-01

## Context

The initial `SYC4` file transfer path buffered the entire payload into memory
on the portable daemon (`malloc(declared)`) and capped single-shot transfers
(8 MiB on legacy paths, 64 MiB on portable). It lacked progress/speed/ETA
reporting, byte-offset resume after TCP interruption, pre-flight free-space
checks, recursive directory preservation, and duplicate collision policies.

## Decision

1. **Pure-C17 streaming engine (`src/file_stream_v2.{h,c}`):** Shared identically
   across Native Linux (`Makefile`), CMake GCC/Clang, Windows 10/11
   (MinGW-w64), and macOS. Uses 64-bit file offsets (`fseeko`/`_fseeki64`),
   reuses the streaming FIPS 180-4 SHA-256 helper from M07, and allocates only a
   fixed **64 KiB** chunk buffer regardless of file size.
2. **Protocol (`application/x-synapse-file-stream+v2`, mode `file-stream-v2`):**
   - Offer carries `transferId`, `batchId`, `relativePath`, `fileName`,
     `totalBytes`, `sha256`, `fileIndex`, `fileCount`, and `duplicatePolicy`.
   - Receiver enforces mutual `SYC4` authentication and the M04 `files` grant
     before touching disk.
   - Pre-flight free-space check (`statvfs` / `GetDiskFreeSpaceExA`) rejects
     oversized transfers with `insufficient-disk-space`.
   - Matching `.part` files under `<state_dir>/spool-v2/` negotiate
     `resumeOffset`; mid-stream disconnects flush and transition the record to
     `paused` so re-sending the same `transferId` resumes from the exact byte.
   - Finalize verifies streaming SHA-256; mismatches delete `.part` and fail
     closed (`sha256-mismatch`).
3. **Save & duplicate policy:** `file stream-save <id> --out <path>
   [--on-duplicate rename|skip|overwrite]` recreates safe subdirectories
   (rejecting `..`, leading `/`/`\`, and `:`), streams from `.part` in 64 KiB
   chunks, and handles collisions deterministically (`stem (1).ext`, skip, or
   overwrite).
4. **Desktop & CLI integration:** Adds `file stream-send|streams|stream-save|
   stream-pause|stream-cancel`, `snapshot.fileStreamsV2`, `--share-file` in the
   Qt6 host, a `DropArea` on the Quick Share field, and
   `data/synapse-continuity-share.desktop`.

## Consequences

- **Measured on Z13 (`tests/test-m05-file-stream.py`):** 24 MiB bidirectional
  streaming completed with peak RSS delta **1,208 KiB** (portable daemon) and
  **1,180 KiB** (Linux daemon), confirming O(1) memory footprint.
- **Pending:** Physical two-machine LAN throughput & Wi-Fi drop qualification
  (`PHYSICAL TEST PENDING`).

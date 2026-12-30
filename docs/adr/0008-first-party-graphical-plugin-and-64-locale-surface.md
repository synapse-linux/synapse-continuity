<!-- SPDX-License-Identifier: MIT -->
# ADR-0008: First-Party Graphical Plugin Contract v1, Two-Step Consent Latch, and Pinned 64-Locale GUI Catalogs

- **Status:** Accepted
- **Date:** 2026-12-30

## Context

Synapse Continuity exposes both an auxiliary touch display host (`synapse-continuity-touch --surface touch`, ADR-0007) and desktop/shell Continuity workflows (`Quick Share`, `Media`, `Handoff`, `Locator Ring`, `--surface panel`). Under workspace policy, first-party graphical frontends must conform to the strict `synapse.graphical-plugin-manifest/v1` contract (`synapse.shell.graphical-plugin` v1), keep operational state and confirmations in an owned typed Qt6 bridge separate from unloadable QML surfaces, and ship all 64 pinned Synapse release locale catalogs with deterministic `en_US` fallback and typed translation IDs.

## Decision

1. **Strict `synapse.graphical-plugin-manifest/v1` Manifest (`gui/plugin.json`):** Declare `org.synapse.continuity` targeting `synapse.shell.graphical-plugin` v1 (`minimumVersion: 1`, `maximumVersion: 1`) with typed dependency `synapse.continuity/v1`, explicit `shell-panel` (`ContinuityPopupContent`) and `window` (`TouchHostWindow`) entry points, `non-activating` accessibility focus policy, and `defer-while-interaction-owner` reload state policy. Validate offline with positive and negative structural rejection tests (`tests/test-plugin-manifest.py`).
2. **Live Synapse Theme Integration & Owned Controls (`gui/theme.{h,cpp}`, `gui/ContinuityButton.qml`, `gui/ContinuityTextField.qml`):** Bind all surfaces to `synapse-theme current --format json` (`synapse.theme.current/v3`) with debounced session file-watcher reload and monospace typography so every card, button, input, and badge matches the active Synapse/Omarchy theme dynamically without unstyled Qt Basic controls.
3. **Adapter-Owned Operational State & Two-Step Consent Latch (`gui/touch_surface_adapter.{h,cpp}`):** Keep peer selection, encryption requirement (`cryptoRequired`, default `true`), user drafts, themed directory browsing, and a two-step operator consent latch (`stageTransferAccept`, `stageTransferSave`, `stageMessageCopy`, `stageMessageDismiss`, `stageHandoffAccept` -> `confirmStagedAction` / `cancelStagedAction`) inside the C++20 Qt6 bridge. While `confirmationPending` or an active gesture owner is held, `requestHide()` and `requestUnload()` return `false` so hiding, tab navigation, or theme/template updates never consume or discard an unapproved consent boundary.
4. **Pinned 64-Locale Typed Translation Inventory (`gui/localization.{h,cpp}`, `gui/i18n/`, `tools/check-i18n.py`):** Replace raw QML prose strings with stable `continuity.*` translation IDs (`qsTrId` / `qtTrId`), ship complete `en_US` and `it_IT` `.ts` catalogs alongside 62 generated unfinished `en_US`-fallback `.ts`/`.qm` catalogs matching the 64 pinned Synapse release locales, normalize malformed/unknown locales deterministically to `en_US`, and propagate RTL layout mirroring (`ar`, `fa`, `he`).

## Consequences

- **Positive:** Preserves standalone C17 core/daemon autonomy and existing `TD0–TD2` behavior while bringing all Continuity graphical surfaces into full compliance with `synapse.graphical-plugin-manifest/v1` and `synapse.i18n.policy/v1`.
- **Negative / Trade-offs:** Offscreen Qt/QML tests verify manifest rejection, lifecycle, state/consent preservation, RTL mirroring, and 64-catalog loading, while native Wayland pixel rendering, assistive screen-reader traversal, and physical multi-node LAN verification remain separate physical acceptance gates.

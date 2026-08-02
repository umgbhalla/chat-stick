# BLE Keyboard Recovery Release

## Objective

Research the actual ESP32-S3 NimBLE and macOS HID failure, implement the smallest correct firmware repair, prove it on the connected Waveshare device, and publish a new OTA release only after the on-device Type Test produces real keyboard input on this Mac.

## Original Request

"research and finalise a new update goal mode"

## Intake Summary

- Input shape: `recovery`
- Audience: the owner of the connected Waveshare Chat Stick and paired Mac
- Authority: `approved`
- Proof type: `demo`
- Completion proof: macOS reports the device paired and connected, `hidutil` registers it as a keyboard, the on-device Type Test generates an observed key event/text in a focused local input, the firmware update is published through OTA, and the OTA endpoint reports the new version.
- Likely misfire: publishing another speculative OTA because the BLE link callback says connected while macOS never subscribed to the HID input report.
- Blind spots considered: NimBLE versus Bluedroid behavior, security/bonding state, stale macOS bonds, HID report framing, GATT subscription readiness, Wi-Fi/BLE coexistence, unrelated dirty worktree changes, and accidental AI calls during keyboard-only operation.
- Existing plan facts: v15 is live but Type Test fails; the Waveshare build uses NimBLE; v15 manually manipulates BLE2902 and treats a raw BLE link as keyboard readiness; the Mac currently has no valid Chat Stick bond after a failed diagnostic reconnect.

## Goal Kind

`recovery`

## Current Tranche

Validate the failure against the exact installed framework and official sources, select one bounded fix, implement and build it, flash it locally for host-side proof, publish only after proof, then audit the complete release outcome.

## Non-Negotiable Constraints

- Do not publish a candidate that has not produced a real macOS HID key event through Type Test.
- Type Test and transcript keyboard mode must not invoke the AI agent loop.
- Preserve unrelated changes in the shared dirty worktree.
- Do not treat a BLE transport connection as HID readiness; require encryption/bonding and an actual input-report subscription.
- Use the eight-byte HOGP keyboard payload unless exact specification evidence disproves it.
- Record live host and OTA evidence without printing credentials.

## Stop Rule

Stop only when a final audit proves the full original owner outcome is complete.

Do not stop after planning, discovery, or Judge selection while a safe Worker task can proceed. If physical access blocks live proof, finish every safe local task, record the exact blocker, and resume the live gate as soon as the device is available.

## Canonical Board

Machine truth lives at:

`docs/goals/ble-keyboard-recovery/state.yaml`

## Run Command

```text
/goal Follow docs/goals/ble-keyboard-recovery/goal.md.
```

## PM Loop

Read the charter and board, work only the active task, record a receipt, activate the next safe task, and continue until the final audit records `full_outcome_complete: true`.

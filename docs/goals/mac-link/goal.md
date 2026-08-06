# Chat Stick Mac Link

## Objective

Build and ship a Mac Link mode for the Waveshare Chat Stick and a Koe-based macOS menu-bar app. The stick must send its live 16 kHz microphone audio directly to the Mac over authenticated local Wi-Fi when available, fall back to BLE when it is not, let Koe transcribe and paste the result into the focused app, and never register the stick as a macOS microphone.

## Original Request

Build on `missuo/koe`: receive Chat Stick text directly for fast paste, stream the stick's live raw audio to macOS, prefer Wi-Fi with BLE fallback, expose controls in the macOS app and a dedicated information page in the ESP device menu, then build, test on the real device, and publish OTA.

## Intake Summary

- Input shape: `existing_plan`
- Audience: the owner of this Mac and Waveshare ESP32-S3 Touch AMOLED 1.8 V1
- Authority: `approved`
- Proof type: `demo`
- Completion proof: the installed macOS app reconnects to the real stick, a device-button recording reaches Koe over Wi-Fi and BLE fallback, final text is pasted into a focused Mac input without a virtual audio input appearing, existing chat and BLE-HID modes still work, and the installed firmware is available through a verified OTA release.
- Likely misfire: building a macOS microphone device, routing Mac Link audio through Cloudflare, proving only a simulator, or publishing OTA before the physical end-to-end paste succeeds.
- Blind spots considered: BLE throughput, local-network isolation, authentication, packet gaps, ASR backpressure, macOS Accessibility identity, upstream Koe licensing, stale BLE bonds, Wi-Fi/BLE coexistence, and unrelated dirty worktree changes.
- Existing plan facts: Koe is MIT-licensed and already accepts external 16 kHz mono PCM through `SPRustBridge`; the firmware already captures matching PCM in 100 ms chunks; the approved transport is BLE control with authenticated Wi-Fi preferred and BLE audio fallback.

## Goal Kind

`existing_plan`

## Current Tranche

Write and review the approved design, turn it into an executable plan, implement the macOS app and firmware in successive verified slices, install and test both on the actual Mac/device, publish OTA only after physical proof, then audit the complete owner outcome.

## Non-Negotiable Constraints

- Do not expose the Chat Stick through CoreAudio, AVFoundation device publication, AudioServerPlugIn, or any virtual microphone mechanism.
- Mac Link push-to-talk must bypass Cloudflare, OpenRouter, and the existing live-agent loop.
- Prefer an authenticated local Wi-Fi byte stream and automatically use BLE notifications when the direct LAN path is unavailable.
- Keep chat mode and the existing BLE HID keyboard mode usable and distinct from Mac Link mode.
- Put connection, transport, input-source, and delivery controls inside the Koe-derived menu-bar app.
- Put a dedicated Mac Link status/information page in the existing ESP device menu renderer.
- Preserve unrelated worktree changes, including the pending Grok STT and firmware-version edits.
- Do not publish OTA until the physical device-to-Mac transcription and paste path has passed.

## Stop Rule

Stop only when a final audit proves the full original outcome is complete.

Do not stop after planning, discovery, or one implementation slice while safe required work remains.

## Canonical Board

Machine truth lives at:

`docs/goals/mac-link/state.yaml`

## Run Command

```text
/goal Follow docs/goals/mac-link/goal.md.
```

## PM Loop

Read this charter and `state.yaml`, work only on the active task, record a receipt, activate the next required task, and finish only after the final audit maps fresh physical and release evidence to every requirement.

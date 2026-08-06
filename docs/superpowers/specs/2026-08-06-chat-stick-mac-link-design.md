# Chat Stick Mac Link Design

## Scope

Mac Link turns the Waveshare Chat Stick into a private push-to-talk source for a Koe-derived macOS menu-bar app. The device streams its existing 16 kHz mono PCM directly to the Mac, Koe performs recognition and its existing optional correction flow, and Koe copies or pastes the final text into the focused application.

Mac Link is a third explicit device mode beside AI chat and BLE HID dictation. It does not call the Cloudflare Worker, OpenRouter, or the live-agent WebSocket. It does not publish a CoreAudio device, claim to be a Bluetooth microphone, or change the Mac's selected meeting microphone.

The implementation imports `missuo/koe` at commit `95523a2eeafd68abd957b267fda06e9d622e5659` under `apps/koe-mac-link/`, retains its MIT attribution, and changes the app identity to a stable Chat Stick-specific bundle identifier so Accessibility and reconnect permissions survive rebuilds.

## User Experience

The macOS app remains a background menu-bar app. Its menu and setup window gain a **Chat Stick** section containing:

- connection state and the remembered peripheral;
- active transport: `Wi-Fi`, `Bluetooth`, or `Disconnected`;
- input source: `Chat Stick` or `Mac microphone`;
- delivery: `Paste automatically` or `Copy only`;
- reconnect, forget-device, and paste-last-result actions;
- the existing Koe dictionary, history, correction, and prompt-template actions.

When `Chat Stick` is the input source, a device-button press starts the Koe session and displays Koe's existing recording/interim/final overlay. The Mac microphone capture manager remains stopped. The final result follows Koe's existing clipboard restoration and Accessibility paste behavior.

The ESP's existing `Device` menu gains a **Mac Link** page rendered through the existing menu system. It shows enabled/disabled, Mac connected/disconnected, remembered host availability, selected transport, sample format, and a short pairing instruction. The page provides `Start/Stop Mac Link`, `Mode: Mac Link/AI chat`, and `Send link test`; it does not overload transcript scrolling or the existing BLE keyboard page.

## Transport Architecture

One custom BLE GATT service is added to the same ESP32 BLE server that owns HID. BLE is always the discovery and control plane while Mac Link is enabled. The service uses these UUIDs:

- service: `7f4a1000-6b8f-4f0a-a2a1-434841545354`;
- Mac-to-device control: `7f4a1001-6b8f-4f0a-a2a1-434841545354`;
- device-to-Mac events: `7f4a1002-6b8f-4f0a-a2a1-434841545354`;
- device-to-Mac audio: `7f4a1003-6b8f-4f0a-a2a1-434841545354`.

The connection uses Just Works pairing: no PIN or confirmation UI, but encrypted bonding persists through normal firmware uploads and reboots. The Wi-Fi bootstrap characteristic is readable only on an encrypted link.

At boot, the device generates a random 128-bit handoff token. After the Mac subscribes, the event characteristic publishes protocol version, device ID, local IPv4 address, TCP port `48189`, and the token. The macOS app tries the authenticated TCP connection for one second. On success it selects Wi-Fi over the BLE control characteristic; on failure it selects BLE audio. Transport selection is stable for a recording and may change only between recordings.

The direct TCP handshake is `MLNK`, protocol version `1`, and the 128-bit token. A token is valid only for the current boot and connected BLE host; disconnecting BLE closes the TCP client and invalidates the handoff. The server accepts one Mac client, which avoids ambiguous transcript delivery.

Wi-Fi is preferred because the uncompressed stream is 32,000 bytes per second. BLE fallback fragments the same audio frames to the negotiated ATT payload size and uses the existing fast connection interval request. A missing fragment or sequence gap cancels that recording instead of feeding damaged PCM to recognition.

## Framing

Every logical frame uses a four-byte big-endian frame length followed by:

```text
u8  version = 1
u8  type
u16 flags
u32 session_id
payload
```

Defined types are:

- `START`: sample rate `16000`, channels `1`, encoding `PCM_S16LE`;
- `AUDIO`: monotonically increasing `u32` sequence plus PCM bytes;
- `STOP`: final sequence count;
- `CANCEL`: reason code;
- `TEXT_UTF8`: completed UTF-8 text for direct paste without recognition;
- `PING` and `PONG`: link health.

TCP carries complete logical frames. BLE carries fragments with frame ID, offset, total length, and payload length, sized from the negotiated MTU. Reassembly is bounded to one 3,232-byte audio frame plus one control frame. The firmware retains at most two 100 ms audio chunks; when neither transport can accept them, it cancels visibly with `Link too slow` rather than blocking capture or growing memory.

## Firmware Flow

The existing BLE service remains the sole owner of `BLEDevice`, `BLEServer`, advertising, security callbacks, and connection callbacks. It gains the custom service rather than creating a second server. HID and Mac Link subscriptions are tracked independently, so either feature can be enabled without pretending the other is ready.

In Mac Link mode, `startRecording()` requires a ready Mac Link transport instead of `_live.isConnected()`. Once the existing 150 ms press threshold commits, firmware sends `START`, flushes the pre-commit PCM, and routes every captured 100 ms chunk to Mac Link. Release sends `STOP` and returns to ready while the Mac performs final recognition. No Cloudflare start, audio, or stop message is emitted.

AI chat mode keeps the current live-session path. BLE HID dictation keeps its existing server transcription and keyboard report queue. Persisted settings remember whether Bluetooth is enabled and which of the three modes is active, while a missing Mac falls back to an explicit `Open Mac Link app` status rather than silently invoking AI.

## macOS Flow

`SPChatStickLinkManager` owns CoreBluetooth scanning, remembered-peripheral reconnect, GATT discovery, bootstrap parsing, TCP connection, BLE fragment reassembly, and ordered delivery. It exposes state and complete protocol frames; it does not know about Koe sessions or pasting.

`SPAppDelegate` maps protocol frames onto Koe's existing bridge:

1. `START` calls `beginSessionWithMode:` and records the focused target application.
2. `AUDIO` calls `pushAudioFrame:length:timestamp:` with the received PCM.
3. `STOP` calls `endSession`.
4. `CANCEL` calls `cancelSession` and shows the link error.
5. `TEXT_UTF8` uses the same final-text delivery path as a Koe result.

This reuses Koe's provider configuration, interim/final overlay, history, dictionary, optional LLM correction, prompt templates, clipboard backup/restore, and private-event-source `Cmd+V`. Chat Stick input never calls `SPAudioCaptureManager`, so it cannot activate or reroute the Mac microphone.

## Errors and Recovery

- The app scans and reconnects automatically to its saved CoreBluetooth peripheral UUID. `Forget device` is the only action that clears it.
- A failed Wi-Fi handshake selects BLE before the next recording. A Wi-Fi failure during recording cancels that recording; it does not splice two transports into one PCM stream.
- BLE fragment gaps, invalid lengths, unknown protocol versions, and oversized frames are rejected before audio reaches Koe.
- Disconnecting during recording cancels the Koe session, leaves the clipboard unchanged, and returns both UIs to disconnected state.
- The ESP page and macOS menu display the same transport state so a failure is diagnosable without serial logs.
- Existing AI chat, OTA, timers, touch scrolling, and BLE HID behavior remain separate and receive regression checks.

## Security and Privacy

Mac Link accepts no unauthenticated LAN client. The boot token is delivered only over the encrypted BLE link, is never logged, rotates on every boot, and becomes invalid when BLE disconnects. Audio is held only in bounded memory by the transport and Koe session; this feature does not add recording persistence. The macOS app keeps Koe's existing history behavior for text.

## Verification and Release Gates

Protocol parsing and BLE reassembly receive deterministic unit checks that cover partial frames, multiple frames, invalid lengths, sequence gaps, and token rejection. The macOS app receives a simulated PCM session without invoking `SPAudioCaptureManager`, and its existing paste tests remain green. Firmware receives a host-side protocol self-check plus a Waveshare release build and partition-size check.

Physical acceptance requires:

1. install the signed app bundle and grant Accessibility once;
2. flash the candidate without erasing NVS;
3. verify automatic BLE reconnect and the ESP Mac Link information page;
4. record over Wi-Fi and observe the expected transcript pasted into a focused local input;
5. disable or make the LAN endpoint unreachable, record over BLE fallback, and observe a second paste;
6. confirm no Chat Stick input appears in macOS audio input devices;
7. exercise AI chat and BLE HID Type Test;
8. reboot both sides and verify reconnect persistence;
9. publish exactly the proven firmware binary, compare local and remote SHA-256, install it by OTA, and read back the running version.

OTA publication before steps 1–8 pass is prohibited.

## Deliberate Limits

Version 1 supports one Mac and one recording at a time. It does not switch transports mid-recording, expose a virtual microphone, persist raw audio, or add an arbitrary shell-action engine. Koe's existing prompt templates, copy/paste modes, and history cover the requested action workflow; a separate automation engine should be added only when a concrete action cannot fit those mechanisms.

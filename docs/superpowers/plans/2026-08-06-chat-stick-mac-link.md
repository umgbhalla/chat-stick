# Chat Stick Mac Link Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Ship a Koe-derived macOS menu-bar app and Waveshare firmware mode that stream the stick's 16 kHz PCM directly to the Mac over authenticated Wi-Fi with BLE fallback, transcribe and paste it, preserve chat/HID, and release the physically proven firmware through OTA.

**Architecture:** The existing ESP BLE owner gains a custom encrypted GATT service and delegates its audio/control plane to a bounded Mac Link transport that also accepts one authenticated TCP client. The Koe fork gains a CoreBluetooth/TCP receiver that translates validated link frames into its existing external-PCM Rust bridge and final-text paste path; it never creates or selects an audio input device in Chat Stick mode.

**Tech Stack:** Arduino-ESP32 3.3.11, ESP32 NimBLE, Arduino `WiFiServer`, C++17, Objective-C/AppKit, CoreBluetooth, Network.framework C API, Koe Objective-C/Rust FFI, XcodeGen, XCTest, PlatformIO.

## Global Constraints

- Pin the Koe import to commit `95523a2eeafd68abd957b267fda06e9d622e5659` and retain its MIT license.
- Use 16 kHz, mono, signed 16-bit little-endian PCM in 100 ms device chunks.
- BLE remains discovery/control; authenticated TCP port `48189` is preferred; BLE audio notifications are fallback.
- Mac Link never calls Cloudflare, OpenRouter, `LiveSessionService::sendStart`, `sendAudio`, or `sendStop`.
- Mac Link never registers a CoreAudio, AVFoundation, Bluetooth audio, or virtual microphone device.
- Keep AI chat and BLE HID keyboard behavior available as separate modes.
- Add controls inside the macOS app and a dedicated Mac Link page in the ESP's existing menu renderer.
- Preserve the existing uncommitted `Config.h` and `openrouter-session.ts` changes.
- Do not publish OTA before physical Wi-Fi, BLE fallback, paste, reconnect, no-virtual-mic, chat, and HID checks pass.

---

### Task 1: Import Koe and implement the shared macOS protocol decoder

**Files:**
- Create: `apps/koe-mac-link/**` from upstream commit `95523a2eeafd68abd957b267fda06e9d622e5659`
- Create: `apps/koe-mac-link/KoeApp/Koe/ChatStick/SPMacLinkProtocol.h`
- Create: `apps/koe-mac-link/KoeApp/Koe/ChatStick/SPMacLinkProtocol.m`
- Create: `apps/koe-mac-link/KoeApp/Koe/ChatStick/SPMacLinkProtocolTests.m`
- Modify: `apps/koe-mac-link/KoeApp/project.yml`

**Interfaces:**
- Produces: `SPMacLinkFrameType`, `SPMacLinkFrame`, `SPMacLinkStreamDecoder`, and `SPMacLinkFragmentAssembler`.
- Frame decoder consumes arbitrary TCP byte chunks and emits complete version-1 logical frames.
- Fragment assembler consumes one BLE notification and emits either no frame or one complete validated frame.

- [ ] **Step 1: Import the exact Koe tree and record provenance**

Copy the pinned tree without `.git` into `apps/koe-mac-link/`, retain `LICENSE`, and add this stanza to its README:

```markdown
## Chat Stick fork

Imported from `missuo/koe` commit `95523a2eeafd68abd957b267fda06e9d622e5659`.
Mac Link additions receive external ESP32 PCM and do not publish an audio input device.
```

- [ ] **Step 2: Write failing stream-decoder tests**

Cover a frame split across appends, two coalesced frames, zero/oversized lengths, an unknown version, and an `AUDIO` sequence gap. The core assertion shape is:

```objc
SPMacLinkStreamDecoder *decoder = [SPMacLinkStreamDecoder new];
NSArray<SPMacLinkFrame *> *first = [decoder appendData:[wire subdataWithRange:NSMakeRange(0, 5)] error:&error];
XCTAssertEqual(first.count, 0);
NSArray<SPMacLinkFrame *> *second = [decoder appendData:[wire subdataWithRange:NSMakeRange(5, wire.length - 5)] error:&error];
XCTAssertEqual(second.count, 1);
XCTAssertEqual(second.firstObject.type, SPMacLinkFrameTypeStart);
```

- [ ] **Step 3: Run the focused tests and observe RED**

Run:

```bash
cd apps/koe-mac-link/KoeApp
xcodegen
xcodebuild -project Koe.xcodeproj -scheme KoeLogicTests -destination 'platform=macOS' -only-testing:KoeLogicTests/SPMacLinkProtocolTests test CODE_SIGNING_ALLOWED=NO
```

Expected: compile failure because the protocol types do not exist.

- [ ] **Step 4: Implement the minimum bounded decoders**

Use a four-byte big-endian length, reject logical frames outside `8...4096` bytes, enforce version `1`, parse `type/flags/sessionID`, and keep no more than `4100` buffered TCP bytes. BLE fragment metadata is `frameID:u16`, `offset:u16`, `total:u16`, and payload; require contiguous offsets and `total <= 4096`.

- [ ] **Step 5: Run the focused tests and observe GREEN**

Run the Step 3 command. Expected: all `SPMacLinkProtocolTests` pass.

- [ ] **Step 6: Commit**

```bash
git add apps/koe-mac-link
git commit -m "feat(mac): import Koe and add Mac Link protocol"
```

### Task 2: Implement the macOS BLE/TCP link manager

**Files:**
- Create: `apps/koe-mac-link/KoeApp/Koe/ChatStick/SPChatStickLinkManager.h`
- Create: `apps/koe-mac-link/KoeApp/Koe/ChatStick/SPChatStickLinkManager.m`
- Create: `apps/koe-mac-link/KoeApp/Koe/ChatStick/SPChatStickLinkManagerTests.m`
- Modify: `apps/koe-mac-link/KoeApp/project.yml`
- Modify: `apps/koe-mac-link/KoeApp/Koe/Info.plist`

**Interfaces:**
- Produces `SPChatStickLinkManagerDelegate` callbacks for connection state, transport, and complete `SPMacLinkFrame` values.
- Public methods: `start`, `stop`, `reconnect`, `forgetDevice`, and readonly `state`, `transport`, `deviceName`.
- Depends on the Task 1 decoder and assembler.

- [ ] **Step 1: Write failing manager-state tests**

Extract the deterministic selection rule as:

```objc
XCTAssertEqual(SPMacLinkPreferredTransport(YES, YES), SPMacLinkTransportWiFi);
XCTAssertEqual(SPMacLinkPreferredTransport(NO, YES), SPMacLinkTransportBluetooth);
XCTAssertEqual(SPMacLinkPreferredTransport(NO, NO), SPMacLinkTransportNone);
```

Also assert that a disconnect clears the active transport and cancels an open session exactly once.

- [ ] **Step 2: Run the focused tests and observe RED**

Use the Task 1 Xcode command with `-only-testing:KoeLogicTests/SPChatStickLinkManagerTests`. Expected: missing symbols.

- [ ] **Step 3: Implement CoreBluetooth discovery and durable reconnect**

Scan only service `7f4a1000-6b8f-4f0a-a2a1-434841545354`, store the successful `CBPeripheral.identifier.UUIDString` in `NSUserDefaults`, retrieve that peripheral on launch, discover `1001/1002/1003`, subscribe to events/audio, and expose a visible disconnected state when Bluetooth is unavailable.

- [ ] **Step 4: Implement authenticated TCP preference**

Use Network.framework's Objective-C C API (`nw_connection_t`) to connect to the BLE-advertised IPv4 and port `48189`. Send `MLNK`, version `1`, and the 16-byte boot token. Select Wi-Fi only after the server's authenticated response; use BLE when the one-second attempt fails. Never change transport during a session.

- [ ] **Step 5: Add privacy strings and frameworks**

Add `NSBluetoothAlwaysUsageDescription` and `NSLocalNetworkUsageDescription`. Link `CoreBluetooth` and `Network`; do not add AudioServerPlugIn or any audio-device entitlement.

- [ ] **Step 6: Run focused and full logic tests**

Expected: manager tests and all existing `KoeLogicTests` pass.

- [ ] **Step 7: Commit**

```bash
git add apps/koe-mac-link
git commit -m "feat(mac): receive authenticated Chat Stick audio"
```

### Task 3: Route Chat Stick frames through Koe and integrate the macOS UI

**Files:**
- Modify: `apps/koe-mac-link/KoeApp/Koe/AppDelegate/SPAppDelegate.h`
- Modify: `apps/koe-mac-link/KoeApp/Koe/AppDelegate/SPAppDelegate.m`
- Modify: `apps/koe-mac-link/KoeApp/Koe/StatusBar/SPStatusBarManager.h`
- Modify: `apps/koe-mac-link/KoeApp/Koe/StatusBar/SPStatusBarManager.m`
- Modify: `apps/koe-mac-link/KoeApp/Koe/SetupWizard/SPSetupWizardWindowController.h`
- Modify: `apps/koe-mac-link/KoeApp/Koe/SetupWizard/SPSetupWizardWindowController.m`
- Modify: `apps/koe-mac-link/KoeApp/Koe/AppDelegate/SPAppDelegateLogicTests.m`
- Modify: `apps/koe-mac-link/KoeApp/project.yml`

**Interfaces:**
- `SPAppDelegate` implements `SPChatStickLinkManagerDelegate`.
- `START -> beginSessionWithMode:`, `AUDIO -> pushAudioFrame`, `STOP -> endSession`, `CANCEL -> cancelSession`, and `TEXT_UTF8 -> existing final-text delivery`.
- Status bar accepts `updateChatStickState:transport:`.

- [ ] **Step 1: Add failing source-routing tests**

Assert that selecting Chat Stick disables local capture, a `START/AUDIO/STOP` sequence calls the Rust bridge in order, disconnect cancels, and `TEXT_UTF8` uses the same clipboard/paste method as an ASR final result.

- [ ] **Step 2: Observe RED, then implement the minimum routing**

Store input source and delivery mode in `NSUserDefaults`. In Chat Stick source mode, ignore hotkey-driven `SPAudioCaptureManager` activation and let device frames own session lifetime. Do not duplicate Koe's final-text pipeline; extract its current body to one shared method and call it from both Rust and `TEXT_UTF8`.

- [ ] **Step 3: Add the integrated controls**

Add a `Chat Stick` toolbar pane with source, connection, transport, delivery, reconnect, forget, and paste-last controls. Add connection/transport rows to the status menu. Keep Koe dictionary, templates, history, and correction configuration unchanged.

- [ ] **Step 4: Give the fork a stable product identity**

Set product name `Chat Stick Koe`, bundle ID `com.umgbhalla.chatstick.koe`, and an app version that does not reuse upstream Sparkle feeds. Disable upstream automatic updates for the fork until a fork-specific signed feed exists.

- [ ] **Step 5: Verify tests and release build**

Run all logic tests, then:

```bash
cd apps/koe-mac-link
make build
```

Expected: tests pass and `Chat Stick Koe.app` builds without a virtual-audio component.

- [ ] **Step 6: Commit**

```bash
git add apps/koe-mac-link
git commit -m "feat(mac): integrate Chat Stick dictation into Koe"
```

### Task 4: Implement the firmware protocol and transport test-first

**Files:**
- Create: `devices/firmware/common/src/services/MacLinkProtocol.h`
- Create: `devices/firmware/common/src/services/MacLinkProtocol.cpp`
- Create: `devices/firmware/common/src/services/MacLinkTransport.h`
- Create: `devices/firmware/common/src/services/MacLinkTransport.cpp`
- Create: `devices/firmware/common/test/mac_link_protocol_test.cpp`
- Modify: `devices/firmware/common/src/services/BleKeyboardService.h`
- Modify: `devices/firmware/common/src/services/BleKeyboardService.cpp`

**Interfaces:**
- `MacLinkTransport::begin(BLEServer *, BLEAdvertising *)`, `poll(IPAddress)`, `ready`, `transportName`, `sendStart`, `sendAudio`, `sendStop`, `sendCancel`, and `sendText`.
- `BleKeyboardService` remains the only `BLEDevice`/`BLEServer` owner and exposes `macLink()`.

- [ ] **Step 1: Write the failing host protocol self-check**

Exercise big-endian framing, maximum lengths, sequential audio counters, BLE fragmentation offsets, TCP handshakes, and invalid tokens using plain `assert` and no Arduino runtime.

- [ ] **Step 2: Observe RED**

```bash
c++ -std=c++17 -Idevices/firmware/common/src devices/firmware/common/test/mac_link_protocol_test.cpp devices/firmware/common/src/services/MacLinkProtocol.cpp -o /tmp/mac-link-protocol-test
```

Expected: missing production files/symbols.

- [ ] **Step 3: Implement fixed-size protocol helpers and observe GREEN**

Use byte arrays and explicit bounds. No heap allocation is allowed in per-fragment encoding. Run `/tmp/mac-link-protocol-test`; expected exit code `0`.

- [ ] **Step 4: Implement the encrypted custom GATT service**

Create the approved UUIDs on the existing server, apply encrypted read/write permissions, advertise the service alongside HID, track event/audio subscriptions independently, size fragments from `BLEDevice::getMTU() - 3`, and forward characteristic writes to `MacLinkTransport`.

- [ ] **Step 5: Implement the one-client authenticated TCP server**

Listen on `48189`, generate the 16-byte boot token with `esp_fill_random`, accept only the current token, close the socket when BLE disconnects, and choose TCP only after the Mac writes its selection over BLE. Retain at most two capture chunks and cancel on sustained backpressure.

- [ ] **Step 6: Commit**

```bash
git add devices/firmware/common
git commit -m "feat(firmware): add authenticated Mac Link transport"
```

### Task 5: Add persistent Mac Link mode and ESP menu page

**Files:**
- Modify: `devices/firmware/common/src/app/AppController.h`
- Modify: `devices/firmware/common/src/app/AppControllerImpl.h`
- Modify: `devices/firmware/common/src/services/SettingsStore.h`
- Modify: `devices/firmware/common/src/services/SettingsStore.cpp`
- Modify: `devices/firmware/common/src/state/StateTypes.h`
- Modify: `devices/firmware/waveshare/src/Config.h`

**Interfaces:**
- Persist `InputMode::{Chat, BleKeyboard, MacLink}` with default `Chat`.
- The ESP `MenuState::MacLink` reads live state from `MacLinkTransport`.
- Recording routes to exactly one of `LiveSessionService` or `MacLinkTransport`.

- [ ] **Step 1: Add failing mode-routing checks**

Add a pure helper that maps mode/readiness to `LiveSession`, `MacLink`, or `Reject`, and assert Mac Link never maps to `LiveSession` even when Cloudflare is connected.

- [ ] **Step 2: Observe RED, implement the enum and persistence, then observe GREEN**

Use one new NVS byte key. Preserve the existing BLE-enabled key and default old installs to chat.

- [ ] **Step 3: Route recording at the shared boundary**

Branch `startRecording`, `commitRecording`, `sendAudioChunk`, `stopRecording`, and menu-open cancellation on `InputMode`. Mac Link requires `macLink().ready()`, emits local frames, and returns to `Ready` after `STOP`; the AI path remains byte-for-byte routed through `_live`.

- [ ] **Step 4: Add the dedicated menu page**

Add `Device -> Mac Link` with status, transport, format, pairing instruction, start/stop, mode toggle, and link test. Do not reuse touch-to-send transcript behavior.

- [ ] **Step 5: Increment firmware version and build**

Increment from the current worktree's version, then:

```bash
pio run -d devices/firmware/waveshare -e waveshare-esp32-s3-touch-amoled-1_8
```

Expected: successful release build, binary fits the OTA partition, and the prior Grok change remains untouched.

- [ ] **Step 6: Commit**

```bash
git add devices/firmware/common devices/firmware/waveshare/src/Config.h
git commit -m "feat(firmware): add Mac Link mode and status page"
```

### Task 6: Install and prove the real macOS/device path

**Files:**
- Modify only if a test exposes a defect: files owned by Tasks 1–5

**Interfaces:**
- Consumes the built app and Waveshare firmware.
- Produces physical acceptance evidence required by the goal and OTA gate.

- [ ] **Step 1: Install the app at a stable path**

Copy the release bundle to `/Applications/Chat Stick Koe.app`, ad-hoc sign it when no Developer ID identity is available, launch it, and grant Bluetooth, Local Network, and Accessibility. Do not grant or request microphone access for the Chat Stick-source test.

- [ ] **Step 2: Detect and flash the device without erasing NVS**

Rediscover `/dev/cu.usbmodem*`, run the Waveshare upload target, and hash the flashed application against the build artifact. Do not use `erase_flash`.

- [ ] **Step 3: Prove Wi-Fi transport and paste**

Open Mac Link on the device, confirm the app reports Wi-Fi, focus a controlled text field, speak a unique sentence, and verify the exact transcript appears through Koe.

- [ ] **Step 4: Prove BLE fallback and paste**

Make TCP `48189` unreachable without unpairing Bluetooth, confirm both UIs show Bluetooth, speak a second unique sentence, and verify the second paste.

- [ ] **Step 5: Prove safety and regressions**

Confirm macOS audio-input enumeration contains no Chat Stick device, reboot the app/device and verify reconnect, run BLE HID Type Test, and complete one AI-chat turn.

- [ ] **Step 6: Repair and repeat when any gate fails**

Return to the owning task, add a failing regression test, make the minimum fix, rebuild both artifacts, and repeat every physical gate. Do not weaken acceptance criteria.

### Task 7: Publish and install the proven OTA release

**Files:**
- Modify only release metadata produced by the existing OTA script

**Interfaces:**
- Consumes the exact binary proven in Task 6.
- Produces OTA URL, local/remote SHA-256 match, physical install, and running-version readback.

- [ ] **Step 1: Publish exactly the proven binary**

```bash
./publish-ota-release.sh waveshare
```

- [ ] **Step 2: Verify remote provenance**

Download the advertised binary, compare SHA-256 to the physically proven local artifact, and verify the OTA metadata reports the new version for `waveshare`.

- [ ] **Step 3: Install through the device UI**

Use `Device -> Check for updates`, install, let the device reboot, and read the running version from the UI and serial log.

- [ ] **Step 4: Run the final acceptance replay**

Repeat one Mac Link Wi-Fi paste after OTA installation. If BLE fallback code changed after Task 6, repeat that gate too.

- [ ] **Step 5: Commit release metadata and push the owned branch**

```bash
git add devices/firmware/waveshare/src/Config.h
git commit -m "chore(release): publish Mac Link firmware"
git push umgbhalla codex/openrouter-waveshare
```

### Task 8: Final requirement audit

**Files:**
- Modify: `docs/goals/mac-link/state.yaml`

**Interfaces:**
- Consumes every task receipt, current diff, app/device state, and OTA state.
- Produces `full_outcome_complete: true` only when every explicit requirement has direct current evidence.

- [ ] **Step 1: Audit each requirement**

Map evidence for Koe-based app, integrated controls, ESP menu page, live raw audio, Wi-Fi preference, BLE fallback, automatic paste, no virtual microphone, no Cloudflare call, reconnect persistence, chat/HID preservation, physical device proof, and installed OTA.

- [ ] **Step 2: Reject weak evidence**

Treat build-only, simulator-only, callback-only, remote-binary-only, and uninstalled-OTA evidence as incomplete.

- [ ] **Step 3: Record the final receipt**

Set `full_outcome_complete: true` only if no required Worker task remains and every gate has current proof; otherwise activate the smallest missing repair task and continue.

# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

A handheld voice assistant built on ESP32-S3 devices: M5StickS3 and Waveshare ESP32-S3 Touch AMOLED 1.8. Hold a button, talk, release to hear the AI respond. Audio streams over WiFi/WebSocket to a Cloudflare Worker, which relays each turn to OpenRouter GPT Audio for speech-to-speech AI.

```
ESP32-S3 device ──WebSocket──▶ Cloudflare Worker (Durable Object) ──SSE──▶ OpenRouter GPT Audio
  mic/speaker/display        relay + tool handling                           speech-to-speech AI
```

## Repository Structure

Two independent codebases in one repo:

- **`devices/firmware/m5-stick/`** — PlatformIO/Arduino C++ project targeting M5StickS3
- **`devices/firmware/waveshare/`** — PlatformIO/Arduino C++ project targeting Waveshare ESP32-S3 Touch AMOLED 1.8
- **`server/`** — Cloudflare Worker (TypeScript) with Durable Objects, D1, R2, and optional Vectorize/Workers AI

## Build & Run Commands

### Server (Cloudflare Worker)

```bash
cd server
npm install
npm run dev          # wrangler dev (local)
npm run deploy       # wrangler deploy (production)

# D1 migrations
wrangler d1 migrations apply --local

# Docs indexing
DOCS_PATH=/path/to/docs npx tsx scripts/build-docs-index.ts
wrangler dev scripts/index-docs-worker.ts --port 8799
curl http://localhost:8799/index
```

### Firmware (PlatformIO)

```bash
cd devices/firmware/m5-stick      # or devices/firmware/waveshare
pio run -t upload          # build & flash
pio device monitor         # serial monitor (115200 baud)
python monitor.py          # alternative serial monitor
```

Serial port is configured in `platformio.ini` (`upload_port`/`monitor_port`). Update these when switching USB ports.

## Architecture Details

### Server

- **Entry point**: `server/src/index.ts` — HTTP router handling `/ws`, `/health`, `/history/:deviceId`, `/session/:chatId`, `/firmware/check`, `/firmware/download`, and admin endpoints
- **`LiveSession` Durable Object** (`server/src/openrouter-session.ts`) — one instance per device. Converts each completed device audio turn to an OpenRouter streaming request, relays PCM audio and tool calls, and persists conversation history to D1
- **Tool call routing**:
  - Server-side tools: keyword docs search and device-scoped file CRUD
  - Device-side tools: brightness, volume, speaker, gain, text, sounds, melodies, power, status, and timers
- **Docs search** (`server/src/docs-search.ts`) — keyword search (in-memory JSON index) with vector search fallback (Cloudflare Vectorize + Workers AI embeddings)
- **Device files** (`server/src/files.ts`) — device-scoped notes/files in D1, every query filtered by `device_id`. `MAX_FILE_BYTES = 100_000`. Append uses SQL concat for atomicity (no read-then-write)
- **D1 schema** — authoritative source is `server/migrations/`: `0001_initial.sql` (`conversations`/`message_log`/`tool_log`), `0002_files.sql` (`files`), `0003_images.sql` (`images`), and `0004_uploads.sql` (`uploads`). `server/schema.sql` is a snapshot reference. Apply with `wrangler d1 migrations apply --local` (or `--remote`)

### Firmware

- **Device projects** live under `devices/firmware/<device>/`; shared behavior is intentionally mirrored between the M5 and Waveshare firmware where hardware allows.
- **`main.cpp`** — thin shell delegating to `AppController`
- **`AppController`** (`app/`) — central coordinator. Owns all services, manages state machine (`AppState`: Connecting → Ready → Recording → Thinking → Playing), handles button input, menu navigation, and display updates
- **Services** (`services/`):
  - `LiveSessionService` — WebSocket client to the server; handles connection, audio streaming, tool call dispatch, history fetches, firmware update checks
  - `AudioService` — mic capture (16kHz) and speaker playback (24kHz PCM)
  - `WiFiService` — multi-network connection with saved credential support
  - `SettingsStore` — NVS persistence for brightness, volume, voice, speaker settings, and legacy chat_id cleanup
  - `TimerService` — countdown timers persisted in NVS, surviving reboots. Stable monotonic `id` per timer (never reused); `harvestExpired()` is polled by `AppController` so the device can chime + show a bell glyph when a timer fires. Tool dispatch happens device-side, not server-side
- **`ButtonStateMachine`** (`input/`) — debounced press/long-press/release detection for A (push-to-talk) and B (menu) buttons
- **`PowerManager`** (`power/`) — firmware-owned idle timeout cascade: dim → screen off → power off
- **`TextDisplay`** (`ui/`) — 135×240 LCD rendering with header/body/footer layout, menus, and state-based coloring
- **`Config.h`** — all hardware constants, server endpoints, audio rates, pin assignments, power timeouts

### Key Data Flows

1. **Voice exchange**: Button A press → mic capture at 16kHz → PCM chunks over WebSocket → server sends the completed turn to OpenRouter → streamed audio deltas become raw PCM binary frames → speaker playback at 24kHz
2. **Tool calls**: OpenRouter emits streamed tool-call arguments → server handles server-side tools directly or forwards device-side tools as JSON → device executes and returns `tool_response` → server continues the model turn
3. **Startup session**: On boot, device starts with no `chat_id` so the server creates a fresh conversation. Previous conversations remain available through the Resume chat menu.

## Credentials

All deployment-specific config is gitignored. Templates exist at:
- `server/.dev.vars.example` → `server/.dev.vars` (OPENROUTER_API_KEY, HISTORY_API_TOKEN, optional ADMIN_API_TOKEN and DEVICE_AUTH_TOKEN)
- `server/wrangler.toml.example` → `server/wrangler.toml` (Cloudflare bindings — D1 database_id, optional `[[send_email]]` and `[[r2_buckets]]` blocks). The committed `wrangler.toml.example` is the canonical structure; do not edit `wrangler.toml` expecting forks to inherit it
- `devices/firmware/<device>/src/credentials.h.example` → `devices/firmware/<device>/src/credentials.h` (server endpoints, optional device token, WiFi networks)

## Audio Format

- Input (mic → OpenRouter): 16-bit PCM, 16kHz, mono
- Output (OpenRouter → speaker): 16-bit PCM, 24kHz, mono
- Short/silent clips are detected and ignored (MIN_TURN_BYTES, SILENCE_AVG_ABS_THRESHOLD)

## Convenience Scripts (repo root)

- `./flash.sh [m5-stick|waveshare] [--monitor]` — build firmware and upload over USB
- `./deploy.sh` — `wrangler deploy` the Cloudflare Worker
- `./publish-ota-release.sh [m5-stick|waveshare]` — bump version if needed, build firmware, and publish it to private R2
- `./publish.sh` — deploy worker + publish OTA (chains the two above)

## Releasing Firmware (OTA)

1. Run `./publish-ota-release.sh m5-stick` or `./publish-ota-release.sh waveshare`
2. Devices running an older version pick up the new binary on next boot via `/firmware/check` → `/firmware/download`

The worker selects the highest private R2 firmware release per device. Because `credentials.h` is compiled into the binary, **never commit built `.bin` files** — `strings` will surface WiFi creds and the worker URL.

## Display Layout

`designs.md` is the canonical reference for screen layout (header/body/footer rows, the 232×112 chat-area bounding box used for images, glyph metrics). Consult it before changing `TextDisplay` or anything that draws on the LCD — the image-generation pipeline depends on those exact dimensions.

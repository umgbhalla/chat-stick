# chat-stick

A handheld voice interface for large language models, built on ESP32-S3 devices including the [M5StickS3](https://docs.m5stack.com/en/core/M5StickS3) and [Waveshare ESP32-S3 Touch AMOLED 1.8](https://www.waveshare.com/esp32-s3-touch-amoled-1.8.htm?srsltid=AfmBOopWm_MZL8aGf5XV585tGT0jWPlOl0W76xvRGnrxafm7xtMon-yv).

Hold the primary button, talk, release, and hear the model respond. A Cloudflare Worker sends each audio turn to OpenRouter's GPT Audio endpoint and routes tool calls back to the device or to server-side services.

The project is currently configured for `openai/gpt-audio`, with `openai/gpt-audio-mini` providing the transcript used by conversation history and the optional BLE keyboard mode.

## What It Does

- Speech-to-speech chat over WiFi/WebSocket.
- Device controls for brightness, volume, speaker output, sounds, melodies, text display, status, and power.
- Countdown timers and alarms that persist across chat sessions and reboots.
- Server-side tools for docs search and persistent device files.
- Conversation history and resume support per device.
- Private OTA firmware delivery from Cloudflare R2.

## Controls

- **Button A**: hold to record, release to send. In menus, press to select.
- **Button B**: hold to open the menu or go back. Click to cycle menu items or page through on-screen text/images.
- **A + B hold**: factory reset prompt. This clears saved settings and WiFi credentials, then restarts.

## Architecture

```text
ESP32-S3 device ──WebSocket──▶ Cloudflare Worker / Durable Object ──SSE──▶ OpenRouter GPT Audio
  mic/speaker/display          relay, history, tools, OTA                speech-to-speech AI
```

**Firmware** lives in `devices/firmware/`, with one PlatformIO/Arduino project per device: `m5-stick/` and `waveshare/`. Each captures 16 kHz PCM audio, streams it to the worker, plays 24 kHz PCM audio responses, manages the screen/menu/buttons, stores local settings in ESP32 NVS, and executes device-side tool calls.

**Server** (`server/`) is a Cloudflare Worker with a `LiveSession` Durable Object per device. It keeps the device WebSocket open while translating each push-to-talk turn to OpenRouter's streamed chat-completions API. Conversation, tool, file, and upload metadata is durable in D1; OTA binaries live in R2.

## Prerequisites

- M5StickS3 or Waveshare ESP32-S3 Touch AMOLED 1.8, plus USB-C cable.
- [PlatformIO](https://platformio.org/install) for firmware builds.
- Node.js 18+ and npm for the server.
- [Wrangler CLI](https://developers.cloudflare.com/workers/wrangler/install-and-update/).
- OpenRouter API key with access to `openai/gpt-audio` and `openai/gpt-audio-mini`.
- Cloudflare account with Workers, Durable Objects, D1, and R2 for OTA.

## Setup

### Server

```bash
cd server
npm install

cp .dev.vars.example .dev.vars
# Edit .dev.vars:
#   OPENROUTER_API_KEY=...
#   HISTORY_API_TOKEN=...
#   Optional: ADMIN_API_TOKEN, DEVICE_AUTH_TOKEN, EMAIL_SENDER, EMAIL_RECIPIENT

cp wrangler.toml.example wrangler.toml
# Edit wrangler.toml with your Cloudflare D1 database id and R2 bucket.

wrangler d1 create m5-live-conversations
# Paste the returned database_id into wrangler.toml.

wrangler d1 migrations apply DB --local
npm run dev
```

For production, also apply migrations remotely:

```bash
cd server
wrangler d1 migrations apply DB --remote
```

### Firmware

```bash
cd devices/firmware/m5-stick
# or: cd devices/firmware/waveshare

cp src/credentials.h.example src/credentials.h
# Edit src/credentials.h:
#   DEVELOPMENT_SERVER_ADDRESS: LAN IP of the machine running `wrangler dev`
#   PRODUCTION_SERVER_ADDRESS: deployed worker hostname
#   DEVICE_AUTH_TOKEN: only if the worker has DEVICE_AUTH_TOKEN configured
#   WIFI_NETWORKS: known SSIDs/passwords for first boot

# Update upload_port/monitor_port in platformio.ini for your serial port.

pio run -t upload
pio device monitor
```

From the repository root, `./flash.sh m5-stick --monitor` and `./flash.sh waveshare --monitor` build, flash, and optionally open the monitor.

The device also has a captive WiFi setup flow. From the menu, use `Device -> Set up WiFi`, join the `chat-stick-setup` access point, and submit credentials in the browser form.

### Deploy

```bash
cd server
wrangler secret put OPENROUTER_API_KEY
wrangler secret put HISTORY_API_TOKEN
wrangler secret put ADMIN_API_TOKEN      # optional
wrangler secret put DEVICE_AUTH_TOKEN    # optional; must match firmware
wrangler d1 migrations apply DB --remote
wrangler deploy
```

After deploying, set `PRODUCTION_SERVER_ADDRESS` in the device's `src/credentials.h`, rebuild, and flash the device.

## Cloudflare Bindings

### R2 Storage

R2 stores private OTA binaries and control-page uploads. Uploads fall back to D1 when it is absent, but OTA requires the `STORAGE` binding.

```bash
cd server
wrangler r2 bucket create your-bucket-name
```

Then uncomment the `[[r2_buckets]]` block in `wrangler.toml` with binding `STORAGE`.

### Email Notifications

The model only receives the `email_me` tool when the Email Routing binding and email secrets are configured. Cloudflare Email Routing can send only to verified destination addresses, so this is for self-notifications.

```bash
cd server

# Enable Email Routing for your domain in Cloudflare and verify a destination.
# Uncomment [[send_email]] in wrangler.toml and set destination_address.

wrangler secret put EMAIL_SENDER       # e.g. chat-stick@your-domain.com
wrangler secret put EMAIL_RECIPIENT    # verified destination address
wrangler deploy
```

For local development, add `EMAIL_SENDER` and `EMAIL_RECIPIENT` to `server/.dev.vars`. Mail is not delivered from `wrangler dev`; deploy to test.

## Server APIs

- `GET /health` — unauthenticated health check.
- `GET /ping` — device connectivity check. Requires `DEVICE_AUTH_TOKEN` when configured.
- `GET /history/:deviceId` — recent conversations for a device.
- `GET /session/:chatId` — last saved assistant message for a chat.
- `GET /firmware/check?version=<n>&device=<m5-stick|waveshare>` — returns OTA availability for a device.
- `GET /firmware/download?device=<m5-stick|waveshare>` — downloads a signed private firmware release.
- `GET /admin/index` — indexes `src/docs-index.json` into Vectorize.
- `GET /admin/search?q=...` — tests Vectorize search.
- `GET /ws?device_id=...&chat_id=...` — device WebSocket endpoint.

History endpoints require `X-History-Token`, `Authorization: Bearer ...`, or `?token=...`. Admin endpoints use `X-Admin-Token` or fall back to the history token. Device endpoints use `X-Device-Token` or `?device_token=...` when `DEVICE_AUTH_TOKEN` is configured; if no device token is configured, device endpoints are open.

## Knowledge Base

The server can search a docs index through keyword search and Cloudflare Vectorize. Source content is expected to be `.mdx` files grouped by directory, where each directory becomes a section.

```text
my-docs/
  getting-started/
    installation.mdx
  guides/
    configuration.mdx
```

Each `.mdx` file should include YAML frontmatter:

```yaml
---
title: Installation
keywords:
  - setup
  - install
status: published
---
```

Build the committed JSON index:

```bash
cd server
DOCS_PATH=/path/to/my-docs npx tsx scripts/build-docs-index.ts
```

Index into Vectorize using the running worker:

```bash
curl -H "X-Admin-Token: $ADMIN_API_TOKEN" http://localhost:8787/admin/index
curl -H "X-Admin-Token: $ADMIN_API_TOKEN" "http://localhost:8787/admin/search?q=setup"
```

Or use the standalone indexing worker:

```bash
cd server
wrangler dev scripts/index-docs-worker.ts --port 8799
curl http://localhost:8799/index
curl "http://localhost:8799/search?q=setup"
```

Local keyword search can be checked with:

```bash
cd server
npx tsx scripts/test-search.ts
```

## Device Tools

GPT Audio can call tools that the worker handles directly or forwards to the device.

Server-side tools include `search_docs`, `list_files`, `read_file`, `write_file`, `append_to_file`, and `search_files`.

Device-side tools include `set_brightness`, `set_volume`, `set_speaker`, `set_external_speaker_gain`, `show_text`, `set_timer`, `list_timers`, `cancel_timer`, `extend_timer`, `play_sound`, `play_melody`, `power_off`, and `get_device_status`.

## Test Data

`test-data/` contains sample `.m4a` audio files for development and testing.

## Releases and OTA

This repository is source-only. Do not publish pre-built `.bin` firmware files publicly. `credentials.h` is compiled into the firmware, so local binaries contain WiFi SSIDs, passwords, device tokens, and server URLs in plaintext.

OTA distribution is per deployment. Each user publishes firmware privately to their own R2 bucket and serves it through their Worker.

Convenience scripts:

| Script | What it does |
| --- | --- |
| `./flash.sh [m5-stick\|waveshare] [--monitor]` | Build firmware and upload over USB. |
| `./deploy.sh` | Deploy the Cloudflare Worker. |
| `./publish-ota-release.sh [m5-stick\|waveshare]` | Bump version if needed, build firmware, and publish it to R2. |
| `./publish.sh [m5-stick\|waveshare]` | Deploy the worker, then publish the OTA binary to R2. |

To cut a firmware release:

1. Enable R2, create the configured bucket, then deploy the Worker and apply D1 migrations.
2. Run `./publish-ota-release.sh m5-stick` or `./publish-ota-release.sh waveshare`.
3. Devices on older versions install the update on next boot, or from `Device -> Check for updates`.

The worker chooses the highest release version stored under `chat-stick/firmware/<device>/`. `publish-ota-release.sh` asks the deployed worker for the latest version before building, then uploads the new binary to R2. Set `OTA_CHECK_URL`, `OTA_BUCKET`, or `CLOUDFLARE_ENV_FILE` when the defaults do not match the deployment.

## Credentials

All deployment-specific files are gitignored:

| File | Purpose | Template |
| --- | --- | --- |
| `server/.dev.vars` | Local secrets for Wrangler dev. | `server/.dev.vars.example` |
| `server/wrangler.toml` | Cloudflare bindings and account-specific ids. | `server/wrangler.toml.example` |
| `devices/firmware/<device>/src/credentials.h` | Server endpoints, device token, WiFi networks. | `devices/firmware/<device>/src/credentials.h.example` |

Never commit credentials or firmware binaries built with credentials embedded.

## Hardware

- **Devices**: M5StickS3 and Waveshare ESP32-S3 Touch AMOLED 1.8
- **Buttons**: M5 A/B buttons; Waveshare BOOT for A and PMU power key for B
- **Audio**: 16-bit PCM, 16 kHz input, 24 kHz output
- **Optional speaker**: M5Stack HAT SPK2 external speaker

## License

MIT

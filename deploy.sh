#!/usr/bin/env bash
# Deploy the Cloudflare Worker.
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")"

(cd server && npx wrangler d1 migrations apply DB --remote)
(cd server && npx wrangler deploy "$@")

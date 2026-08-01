#!/usr/bin/env bash
# Deploy the Worker and migrations first, then publish the OTA binary to R2.
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")"

./deploy.sh
./publish-ota-release.sh "$@"

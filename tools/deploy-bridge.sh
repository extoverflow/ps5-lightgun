#!/usr/bin/env bash
# Build the bridge payloads and upload them to /data/ps5-lightgun/ on the PS5 over FTP.
#   tools/deploy-bridge.sh            PS5_HOST (or PS5_HOST=... in .env) gives the address
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
[ -f "$(dirname -- "$0")/../.env" ] && . "$(dirname -- "$0")/../.env"
host=${PS5_HOST:?set PS5_HOST to the console address (or put PS5_HOST=... in .env)}
make -s -C "$here/bridge"
for f in reaperd.elf reaperd-probe.elf sindenprobe.elf sindencam.elf; do
    curl -sS --ftp-create-dirs -T "$here/bridge/build/$f" "ftp://$host:2121/data/ps5-lightgun/$f"
    echo "uploaded $f ($(sha256sum "$here/bridge/build/$f" | cut -c1-16))"
done
curl -sS "ftp://$host:2121/data/ps5-lightgun/" | grep -E "reaperd|sinden" || true

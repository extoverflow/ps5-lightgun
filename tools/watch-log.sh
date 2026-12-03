#!/usr/bin/env bash
# Follow the bridge's log stream (it replays its last 600 lines on connect) and keep a copy.
#   tools/watch-log.sh [seconds]      PS5_HOST (or PS5_HOST=... in .env) gives the address; default 150 s
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
[ -f "$(dirname -- "$0")/../.env" ] && . "$(dirname -- "$0")/../.env"
host=${PS5_HOST:?set PS5_HOST to the console address (or put PS5_HOST=... in .env)}
mkdir -p "$here/logs"
out="$here/logs/reaperd-$(date +%Y%m%d-%H%M%S).log"
timeout "${1:-150}" bash -c "exec 3<>/dev/tcp/$host/47013; cat <&3" | tee "$out" || true
echo "saved $out"

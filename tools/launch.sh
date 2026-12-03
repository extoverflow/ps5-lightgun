#!/usr/bin/env bash
# Launch a bridge payload on the PS5 through the web file manager's Launch ELF.
#   tools/launch.sh probe|bridge|sinden      PS5_HOST (or PS5_HOST=... in .env) gives the address
set -euo pipefail
[ -f "$(dirname -- "$0")/../.env" ] && . "$(dirname -- "$0")/../.env"
host=${PS5_HOST:?set PS5_HOST to the console address (or put PS5_HOST=... in .env)}
case ${1:-} in
probe) elf=/data/ps5-lightgun/reaperd-probe.elf ;;
bridge) elf=/data/ps5-lightgun/reaperd.elf ;;
sinden) elf=/data/ps5-lightgun/sindenprobe.elf ;;
sindencam) elf=/data/ps5-lightgun/sindencam.elf ;;
*) echo "usage: $0 probe|bridge|sinden|sindencam" >&2; exit 2 ;;
esac
curl -sS -m 10 -X POST --data-urlencode "path=$elf" "http://$host:8888/api/launch-elf"
echo

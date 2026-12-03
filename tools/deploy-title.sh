#!/usr/bin/env bash
# Build Reaper Range and update /data/homebrew/PPSA99733 on the PS5 over FTP (the boilerplate's deploy).
# Close the title on the console first: control centre -> Switcher -> Options -> Close Game (the Game Hub
# never offers Close for it, and "Play Game" only resumes the old process).
#   tools/deploy-title.sh             PS5_HOST (or PS5_HOST=... in .env) gives the address
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
make -s -C "$here/title"
"$here/tools/check-eboot.sh" "$here/title/build/eboot.elf"
[ -f "$here/.env" ] && . "$here/.env"
make -s -C "$here/title" deploy PS5_HOST="${PS5_HOST:?set PS5_HOST to the console address (or put PS5_HOST=... in .env)}"

#!/usr/bin/env bash
# Refuses an eboot the PS5 loader would reject: every LOAD segment's file offset must match its address modulo
# the segment alignment (rtld "segment #N ... is not page aligned", CE-107750-0; seen 2026-12-02 when pointer
# tables put a .data.rel.ro section in front of .got).
#   tools/check-eboot.sh [title/build/eboot.elf]
set -euo pipefail
elf=${1:-$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)/title/build/eboot.elf}
readelf -lW "$elf" | awk '$1=="LOAD" { off=strtonum($2); va=strtonum($3); al=strtonum($NF);
    if (al > 1 && (off % al) != (va % al)) { printf "check-eboot: LOAD offset %s va %s align %s misaligned\n", $2, $3, $NF; bad=1 } }
    END { exit bad }'
echo "check-eboot: $elf segments aligned"

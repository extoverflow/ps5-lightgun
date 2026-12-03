#!/usr/bin/env bash
# Upload one file to the PS5 through the web file manager (:8888), for when FTP is not running.
# Same calls as the manager's own page (main.js): upload/prepare, upload-file, upload/finish.
#   tools/upload-http.sh LOCAL_FILE REMOTE_DIR        PS5_HOST (or PS5_HOST=... in .env) gives the address
set -euo pipefail
[ -f "$(dirname -- "$0")/../.env" ] && . "$(dirname -- "$0")/../.env"
host=${PS5_HOST:?set PS5_HOST to the console address (or put PS5_HOST=... in .env)}
src=$1 dir=$2
name=$(basename "$src")
size=$(stat -c %s "$src")
prep=$(curl -sS -m 10 -X POST --data-urlencode "path=$dir" --data-urlencode "src=$name" \
    --data-urlencode "total=$size" --data-urlencode "count=1" --data-urlencode "rels=$name" \
    --data-urlencode "sizes=$size" --data-urlencode "overwrite=1" "http://$host:8888/api/upload/prepare")
id=$(python3 -c 'import json,sys; d=json.loads(sys.argv[1]); assert d.get("ok"), d; print(d["task_id"])' "$prep")
enc() { python3 -c 'import sys,urllib.parse; print(urllib.parse.quote(sys.argv[1], safe=""))' "$1"; }
curl -sS -m 60 -X POST -H "Content-Type: application/octet-stream" -H "X-WFM-Task-ID: $id" \
    -H "X-WFM-Path: $(enc "$dir")" -H "X-WFM-Rel: $(enc "$name")" -H "X-WFM-Size: $size" \
    -H "X-WFM-Overwrite: 1" --data-binary "@$src" "http://$host:8888/api/upload-file"
echo
curl -sS -m 10 "http://$host:8888/api/upload/finish?task_id=$id"
echo

#!/usr/bin/env bash
# Put a file on the card through the device's own web server.
#
#   exp/put_on_card.sh 192.168.1.50 exp/fixtures/hard_scan.pdf [targetDir]
#
# Needs the File Transfer app open on the device (it prints its address), and
# the Mac on the same network.  WebDAV is NOT an alternative: its handler
# refuses any path segment containing a dot, which every fixture name has.
# 1.5 GHz Wi-Fi and a 7 MB file is seconds; if it stalls, the app is not running
# or the two are on different networks (the /upload POST answers 400 with the
# reason, which is printed here rather than swallowed).
set -euo pipefail
IP=${1:?usage: put_on_card.sh <device-ip> <file> [dir]}
FILE=${2:?missing file}
DIR=${3:-/}
[ -f "$FILE" ] || { echo "no such file: $FILE" >&2; exit 2; }
NAME=$(basename "$FILE")
echo "uploading $NAME -> http://$IP/upload?path=$DIR"
code=$(curl -sS -o /tmp/put_on_card.out -w '%{http_code}' \
  -F "file=@$FILE;filename=$NAME" "http://$IP/upload?path=$DIR" || true)
echo "HTTP $code: $(head -c 200 /tmp/put_on_card.out)"
[ "$code" = "200" ] || { echo "upload failed (is the File Transfer app open?)" >&2; exit 1; }

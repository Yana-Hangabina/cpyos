#!/bin/sh
# FB2 converter regression gate: a healthy file converts, a truncated file and
# an empty-body file fail LOUDLY (nonzero rc + a reason on the log channel).
# The reason is what the firmware popup shows, because the converter ABI has no
# failure-text field (PluginHost keeps the last api->log() line).
set -eu
here="$(CDPATH= cd -- "$(dirname "$0")" && pwd)"
src="$here/../src"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

cc -std=c11 -O1 -I"$src" -o "$tmp/host" "$here/kindle_host.c" \
  "$src/kindle_util.c" "$src/kindle_zip.c" "$src/kindle_html.c" "$src/kindle_mobi.c" \
  "$src/kindle_epub.c" "$src/kindle_convert.c" "$src/kindle_kf8.c" "$src/kindle_fb2.c"

python3 - "$tmp" <<'EOF'
import sys
tmp = sys.argv[1]
body = '<section><p>Hello. ' + ("The quick brown fox jumps over the lazy dog. " * 20) + '</p></section>'
open(tmp + "/ok.fb2", "w").write('''<?xml version="1.0" encoding="utf-8"?>
<FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0">
<description><title-info><book-title>T</book-title></title-info></description>
<body>''' + body + '''</body>
</FictionBook>
''')
full = open(tmp + "/ok.fb2").read()
open(tmp + "/truncated.fb2", "w").write(full[:full.index("<section>") + 5])
open(tmp + "/empty.fb2", "w").write(full.replace(body, ""))
EOF

fail=0
run() { # name expect_rc expect_text file [--short]
  out="$tmp/$1.log"
  set +e
  "$tmp/host" "$tmp/$4" "$tmp/$1.epub" T ${5:-} >"$out" 2>&1
  rc=$?
  set -e
  if [ "$rc" -ne "$2" ]; then
    echo "FAIL $1: rc=$rc want $2"; sed -n 1,6p "$out"; fail=1; return
  fi
  if ! grep -q "$3" "$out"; then
    echo "FAIL $1: reason '$3' not logged"; sed -n 1,6p "$out"; fail=1; return
  fi
  echo "ok   $1"
}

run ok        0 "chapters=1"  ok.fb2
run ok_short  0 "chapters=1"  ok.fb2 --short
run truncated 1 "truncated"   truncated.fb2
run empty     1 "no readable sections" empty.fb2

[ "$fail" -eq 0 ] || exit 1
echo "fb2 gate: 4 checks OK"
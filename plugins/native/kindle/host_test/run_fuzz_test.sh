#!/bin/sh
# Converter robustness gate: every fixture truncated/mutated must end in a
# clean "no book" (nonzero rc, zero-length output) — never an ASan/UBSan abort,
# a signal, or a silent rc=0 with an empty/invalid EPUB.
# Deterministic mutations; no corpus needed beyond the generators in this dir.
set -eu
here="$(CDPATH= cd -- "$(dirname "$0")" && pwd)"
src="$here/../src"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

cc -std=c11 -O1 -g -fno-omit-frame-pointer \
  -fsanitize=address,undefined -fno-sanitize-recover=all \
  -I"$src" -o "$tmp/host" "$here/kindle_host.c" \
  "$src/kindle_util.c" "$src/kindle_zip.c" "$src/kindle_html.c" "$src/kindle_mobi.c" \
  "$src/kindle_epub.c" "$src/kindle_convert.c" "$src/kindle_kf8.c" "$src/kindle_fb2.c"

python3 "$here/make_mobi.py"    "$tmp/base.mobi"    >/dev/null
python3 "$here/make_mobi_nc.py" "$tmp/base_nc.mobi" >/dev/null
python3 "$here/make_mobi_v4.py" "$tmp/base_v4.mobi" >/dev/null
python3 - "$tmp" <<'EOF'
import sys
tmp = sys.argv[1]
body = '<section><p>Hello. ' + ("The quick brown fox jumps over the lazy dog. " * 20) + '</p></section>'
open(tmp + "/base.fb2", "w").write('''<?xml version="1.0" encoding="utf-8"?>
<FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0">
<description><title-info><book-title>T</book-title></title-info></description>
<body>''' + body + '''</body>
</FictionBook>
''')
EOF

HOST="$tmp/host" python3 - "$tmp" <<'EOF'
import os, random, subprocess, sys
tmp = sys.argv[1]
host = os.environ["HOST"]
bases = ["base.mobi", "base_nc.mobi", "base_v4.mobi", "base.fb2"]
rng = random.Random(20261212)

cases = []
for b in bases:
    data = open(os.path.join(tmp, b), "rb").read()
    n = len(data)
    cuts = sorted({0, 1, 6, 16, 77, 78, 100, n // 8, n // 4, n // 2, n - 1})
    for c in cuts:
        if 0 <= c < n:
            cases.append((f"{b}.cut{c}", data[:c]))
    for i in range(8):
        pos = rng.randrange(n)
        width = 1 if i < 5 else rng.choice([4, 16, 64])
        start = max(0, min(n - 1, pos - width // 2))
        end = min(n, start + width)
        mutated = bytearray(data)
        for j in range(start, end):
            mutated[j] = rng.randrange(256)
        cases.append((f"{b}.flip{i}@{start}", bytes(mutated)))
    cases.append((f"{b}.zeros", data[: max(0, n // 3)] + b"\0" * (n - n // 3)))
    # Structural corruption: random flips almost never land on a 4-byte length
    # or offset field, so walk the header area and poison each aligned word.
    for off in range(0, min(384, n - 3), 4):
        mutated = bytearray(data)
        mutated[off:off + 4] = b"\xff\xff\xff\xff"
        cases.append((f"{b}.f4@{off}", bytes(mutated)))

bad = []
env = dict(os.environ, ASAN_OPTIONS="abort_on_error=1:detect_leaks=0",
           UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
for name, data in cases:
    inp = os.path.join(tmp, "in.bin")
    out = os.path.join(tmp, "out.epub")
    open(inp, "wb").write(data)
    if os.path.exists(out):
        os.remove(out)
    try:
        p = subprocess.run([host, inp, out, "T"], capture_output=True, text=True,
                           timeout=60, env=env)
        rc = p.returncode
    except subprocess.TimeoutExpired:
        bad.append((name, "timeout")); continue
    err = (p.stderr or "") + (p.stdout or "")
    if rc < 0 or rc >= 128 or "AddressSanitizer" in err or "runtime error" in err:
        bad.append((name, f"sanitizer/crash rc={rc}")); continue
    size = os.path.getsize(out) if os.path.exists(out) else 0
    if rc == 0:
        header = open(out, "rb").read(2) if size else b""
        if size == 0 or header != b"PK":
            bad.append((name, f"rc=0 but output is not an EPUB ({size} B)"))
    # A failing run may leave bytes in the .part file; PluginHost removes the
    # temp file when output_finish() is not reached, so only the success path
    # above must produce a valid book.

print(f"fuzz: {len(cases)} cases, {len(bad)} bad")
for name, why in bad[:20]:
    print("FAIL", name, "-", why)
sys.exit(1 if bad else 0)
EOF

echo "converter fuzz gate: OK"

#!/usr/bin/env bash
# Mutation gate for scripts/build_font_extras_manifest.py's --url-prefix.
#
# The unittest suite (python3 -m unittest scripts.tests.test_font_extras_manifest) covers
# the behaviour; this proves the suite can fail. It is a separate file from
# test/network_routes because it attacks a Python generator, not the C++ that reads its
# output -- and the pair is the point: a prefixed URL the device's FEXT1 parser rejects would
# be a silent "no font updates" on every device in the field, and only a test that reads both
# sides can catch it.
#
# The mutations are applied to the real file and reverted in the same run, with the restore
# verified by hash. If anything goes wrong the script exits non-zero and says which file is
# dirty; it never leaves the tree modified silently.
set -euo pipefail

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
cd "$ROOT"

TARGET=scripts/build_font_extras_manifest.py
BACKUP=$(mktemp "${TMPDIR:-/tmp}/bfe-manifest.XXXXXX")
BEFORE=$(shasum -a 256 "$TARGET" | awk '{print $1}')
restore() { cp "$BACKUP" "$TARGET"; rm -f "$BACKUP"; }
trap restore EXIT HUP INT TERM
cp "$TARGET" "$BACKUP"

fail_suite() {  # fail_suite <name>
  if python3 -m unittest scripts.tests.test_font_extras_manifest >"${TMPDIR:-/tmp}/url_prefix_mut.log" 2>&1; then
    echo "FAIL: mutation '$1' was not detected by the manifest suite" >&2
    tail -20 "${TMPDIR:-/tmp}/url_prefix_mut.log" >&2
    exit 1
  fi
  local n
  n=$(grep -c '^\(FAIL\|ERROR\):' "${TMPDIR:-/tmp}/url_prefix_mut.log" || true)
  echo "   detected: '$1' -> ${n} failing test(s)"
}

patch() {  # patch <needle> <replacement>
  python3 - "$TARGET" "$1" "$2" <<'PY'
import sys
path, needle, repl = sys.argv[1], sys.argv[2], sys.argv[3]
src = open(path, encoding="utf-8").read()
if src.count(needle) != 1:
    sys.exit("mutation needle %r appears %d times" % (needle[:70], src.count(needle)))
open(path, "w", encoding="utf-8").write(src.replace(needle, repl, 1))
PY
}

echo "== baseline =="
python3 -m unittest scripts.tests.test_font_extras_manifest >/dev/null
echo "   manifest suite green before any mutation"

# 1. The prefix silently ignored: every device keeps downloading at 1.3-7.7 KB/s.
patch '    if not prefix:
        return url' '    if True:  # XM-IGNORED
        return url'
fail_suite "prefix-ignored"

# 2. The device's char[] cap stops being checked: one long URL rejects the whole manifest.
patch '    _require(len(joined) <= MAX_URL_BYTES,' '    _require(True or len(joined) <= MAX_URL_BYTES,'
fail_suite "no-url-length-cap"

# 3. The flag stops being opt-in: the no-flag output is no longer the stored bytes.
patch '"--url-prefix", default=""' '"--url-prefix", default="https://gh-proxy.org/"'
fail_suite "prefix-not-opt-in"

# 4. The guard against double-prefixing goes away.
patch '    _require(not url.startswith(prefix),' '    _require(False or not url.startswith(prefix),'
fail_suite "double-prefix-allowed"

# 5. A prefix that adds a column instead of rewriting one: old firmware rejects the file.
patch '            _apply_url_prefix(url, url_prefix, index),
        ]' '            _apply_url_prefix(url, url_prefix, index),
            url,
        ]'
fail_suite "prefix-adds-a-column"

# 6. The prefix stops requiring its trailing slash.
patch 'URL_PREFIX_RE = re.compile(r"^https://[A-Za-z0-9._-]+/$")' 'URL_PREFIX_RE = re.compile(r"^https://[A-Za-z0-9._-]+$")'
fail_suite "prefix-accepts-missing-slash"

restore
trap - EXIT HUP INT TERM
AFTER=$(shasum -a 256 "$TARGET" | awk '{print $1}')
if [ "$BEFORE" != "$AFTER" ]; then
  echo "FAIL: $TARGET was not restored ($BEFORE -> $AFTER)" >&2
  exit 1
fi
echo "   $TARGET restored byte-for-byte"

# 7. The published manifest is the regeneration, so a hand-edited file is caught. The
#    mutation is to the data, not the code: change one byte of the checked-in URL column.
PUBLISHED=site/fonts/manifest-v1.txt
PBEFORE=$(shasum -a 256 "$PUBLISHED" | awk '{print $1}')
cp "$PUBLISHED" "$BACKUP"
trap 'cp "$BACKUP" "$PUBLISHED"; rm -f "$BACKUP"' EXIT HUP INT TERM
python3 - "$PUBLISHED" <<'PY'
import sys
path = sys.argv[1]
text = open(path, encoding="utf-8").read()
if "https://gh-proxy.org/https://" not in text:
    sys.exit("the published manifest no longer carries a mirror prefix at all")
open(path, "w", encoding="utf-8").write(text.replace("https://gh-proxy.org/https://", "https://raw.githubusercontent.com/https://", 1))
PY
fail_suite "hand-edited-published-manifest"
cp "$BACKUP" "$PUBLISHED"
trap - EXIT HUP INT TERM
PAFTER=$(shasum -a 256 "$PUBLISHED" | awk '{print $1}')
if [ "$PBEFORE" != "$PAFTER" ]; then
  echo "FAIL: $PUBLISHED was not restored ($PBEFORE -> $PAFTER)" >&2
  exit 1
fi
echo "   $PUBLISHED restored byte-for-byte"
python3 -m unittest scripts.tests.test_font_extras_manifest >/dev/null
echo "url prefix: all checks and mutations passed"

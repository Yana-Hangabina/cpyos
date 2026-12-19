#!/usr/bin/env bash
# Flash the development Plus image: app to both OTA slots plus the data
# partition (language pack, emoji, reading core), leaving the partition table
# alone. The packs are force-written because an app-only flash leaves the old
# data behind, and a stale language pack is rejected at boot -> English-only UI.
# Pass --app-only to skip the packs (daily iteration, unchanged data layout).
#
#   bash ports/metalio_plus/scripts/flash_dev.sh [--port /dev/cu.usbmodemXXXX]
#                                                [--allow-repo-packs]
#
# The language pack comes from the port build (build_shell/i18n_pack.dat), the
# same source the release workflow copies. A pack built from the repository's
# all-language header is rejected by the firmware at boot (its key set and
# content signature differ), so a missing port build is an error rather than a
# silent fallback; --allow-repo-packs is the explicit opt-out.
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
repo="$(cd "$here/../.." && pwd)"
image="$here/build_shell/cpyos_metalio_plus.bin"
if [ ! -f "$image" ]; then
  echo "error: $image is missing; build it first" >&2
  exit 1
fi
port=""
allow_repo_packs=""
with_data="--with-data"
while [ $# -gt 0 ]; do
  case "$1" in
    --port) port="${2:?--port needs a device node}"; shift 2 ;;
    --allow-repo-packs) allow_repo_packs="--allow-repo-packs"; shift ;;
    --app-only) with_data=""; shift ;;
    *)
      echo "error: unknown argument $1 (use --port <node> / --allow-repo-packs / --app-only)" >&2
      exit 2
      ;;
  esac
done
python3 "$here/scripts/stage_port_packs.py" \
  --build-dir "$here/build_shell" \
  --repo-build "$repo/build" \
  $allow_repo_packs
# The pack that gets written is the staged one, i.e. exactly the bytes the
# manifest describes. Without --i18n the planner falls back to
# ports/metalio_plus/build/i18n_pack.dat, which an older `-B build` tree can
# leave behind: a stale pack of the right size that the firmware rejects.
pack="$repo/build/i18n_pack.dat"
if [ ! -f "$pack" ]; then
  echo "error: $pack is missing; build the port (or pass --allow-repo-packs with a repo pack)" >&2
  exit 1
fi
python3 "$repo/scripts/generate_data_manifest.py" \
  --partitions ports/metalio_plus/partitions_plus_ota.csv \
  --out build/data_manifest_plus.txt
cmd=(python3 "$here/scripts/flash_metalio_plus.py" --layout port-ota --slot both --allow-versioned
     --firmware "$image" --i18n "$pack")
if [ -n "$with_data" ]; then cmd+=("$with_data"); fi
if [ -n "$port" ]; then cmd+=(--port "$port"); fi
# One 16 MiB backup is the restore point for the whole chip; reuse it on later
# flashes so daily iteration does not pay a full read every time.
backup="${CPYOS_PLUS_BACKUP:-$(cd "$repo/.." && pwd)/device/plus_full_backup.bin}"
mkdir -p "$(dirname "$backup")"
if [ -f "$backup" ]; then cmd+=(--reuse-backup "$backup"); else cmd+=(--backup "$backup"); fi
"${cmd[@]}"
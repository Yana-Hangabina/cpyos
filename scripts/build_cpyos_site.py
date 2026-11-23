#!/usr/bin/env python3
"""Assemble the GitHub Pages site from site/ plus one CPYOS release bundle.

The flasher must not depend on GitHub release redirects or CORS, so the release
binaries are copied into the Pages artifact and every manifest references a
sibling file. The function is deliberately dumb: it refuses to publish a
manifest whose parts are missing, or an OTA manifest whose firmware URL does not
match the copied file.

Usage:
  python3 scripts/build_cpyos_release.py --version 0.1.0
  python3 scripts/build_cpyos_site.py --release-dir dist/cpyos/0.1.0 --output _site
"""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import sys
from pathlib import Path

REQUIRED_MANIFESTS = ('manifest-install.json', 'manifest-upgrade.json', 'manifest-app.json')


def fail(message: str) -> None:
    print(f'error: {message}', file=sys.stderr)
    raise SystemExit(1)


def load(path: Path) -> dict:
    try:
        return json.loads(path.read_text(encoding='utf-8'))
    except (OSError, json.JSONDecodeError) as error:
        fail(f'cannot read {path}: {error}')


def check_manifest(release_dir: Path, name: str) -> None:
    manifest = load(release_dir / name)
    builds = manifest.get('builds')
    if not isinstance(builds, list) or len(builds) != 1:
        fail(f'{name} must contain exactly one build')
    parts = builds[0].get('parts')
    if not isinstance(parts, list) or not parts:
        fail(f'{name} has no parts')
    for part in parts:
        path = part.get('path')
        if not isinstance(path, str) or '/' in path:
            fail(f'{name} has a non-local part path: {path!r}')
        if not (release_dir / path).is_file():
            fail(f'{name} references {path}, which is not in {release_dir}')


def blob_header_app_tag(blob_bytes: bytes) -> str:
    """The 32-byte appTag at PdfModuleHeader offset 60, as lowercase hex.

    Same field `scripts/flash_pdf_xip.py::check_pairing` reads and the device
    compares against the running image's `0xb0` ELF SHA before it will run the
    engine.  A short read yields a short string, which simply never matches.
    """
    return blob_bytes[60:92].hex()


def firmware_is_xip_build(firmware: Path) -> bool:
    """True when this app image carries the XIP engine loader.

    Basis: `PdfModuleRuntime.cpp` is entirely inside `#if defined(CROSSPOINT_PDF_XIP)`
    and holds a log line no other translation refers to, so it cannot reach a normal
    image; confirmed present in a real `readpico_pdf` build.

    ★ Do NOT key this on '/pdfmod.bin'.  That string looks like a better marker and is
    a trap: it is the text of STR_PDF_ENGINE_INSTALL ("From /pdfmod.bin?"), so it also
    ships inside the embedded EN/ZH translation blob -- in *every* firmware, XIP or
    not.  Keying on it would classify ordinary releases as PDF builds and then refuse
    them for having no pdf-engine directory.  `test_translation_text_is_not_an_xip_marker`
    pins that.
    """
    try:
        blob = firmware.read_bytes()
    except OSError:
        return False
    return b'refusing the XIP engine' in blob


def check_pdf_engine(output: Path, firmware: Path | None = None) -> None:
    """Verify the engine-update directory that ships beside the site.

    `site/pdf-engine/` is what makes "update the PDF engine without re-flashing"
    work: the device reads manifest-v1.txt, downloads the sibling pdfmod.bin and
    checks size + sha256 before it erases anything.  Nothing else in this script
    covered those two files, so the ordinary accident -- a fresh manifest
    published beside a stale blob, or one of the two simply forgotten -- would
    reach production and make 检查更新 fail on every device.

    `firmware` is the app image published in the same release.  Comparing it with
    the staged blob is the check the generator cannot do: the generator has the
    build machine's `firmware.elf`, but only the published `.bin` proves which app
    the engine was paired against.  An engine whose appTag is not this app's
    `0xb0` ELF SHA is refused on load, so publishing the pair anyway would ship an
    update that every device declines -- the same class of mistake as the
    2026-11-19 crash, just caught on the host instead of on the panel.
    """
    engine = output / 'pdf-engine'
    if not engine.is_dir():
        # Absence used to be unconditional silence, which let the worst case
        # through: release an XIP firmware and forget the engine entirely, and every
        # device on it can never update PDF rendering again -- no 检查更新 can fix
        # what was never published.  A non-XIP release is still unaffected.
        if firmware is not None and firmware_is_xip_build(firmware):
            fail(f'{firmware} is an XIP PDF build (it carries the engine loader) but '
                 f'{engine} does not exist: stage the paired engine and its manifest -- '
                 f'scripts/build_pdf_module.py, scripts/build_pdf_engine_manifest.py, then '
                 f'copy both into site/pdf-engine/ (recipe in '
                 f'docs/engineering/pdf-xip.md "Publishing an engine build")')
        return
    manifest = engine / 'manifest-v1.txt'
    if not manifest.is_file():
        fail(f'{engine} exists without manifest-v1.txt')
    lines = [line for line in manifest.read_text(encoding='utf-8').splitlines() if line.strip()]
    if not lines:
        fail(f'{manifest} is empty')
    app_tag = None
    if firmware is None or not firmware.is_file():
        # Publishing an engine you cannot prove is paired is exactly the mistake
        # this function exists to catch, so a missing app image is a failure --
        # not a skip.  A site-only engine republish still runs against the latest
        # release directory, which always contains it.
        fail(f'pdf-engine/ is staged but the release firmware {firmware} is missing; '
             f'cannot verify the engine/app pairing')
    image = firmware.read_bytes()
    if len(image) >= 0xd0:
        app_tag = image[0xB0:0xD0].hex()
    else:
        fail(f'{firmware} is too short to carry an esp_app_desc ELF SHA at 0xb0')
    checked = 0
    for line in lines:
        fields = line.split('\t')
        if len(fields) != 4:
            fail(f'{manifest}: expected url/size/sha256/appTag, got {line!r}')
        url, size_text, want_sha, app_tag_field = fields
        if not app_tag_field or len(app_tag_field) != 64:
            fail(f'{manifest}: bad appTag {app_tag_field!r}')
        name = url.rsplit('/', 1)[-1]
        blob = engine / name
        if not blob.is_file():
            fail(f'{manifest} references {name}, which is not in {engine}')
        if size_text != str(blob.stat().st_size):
            fail(f'{manifest} says {name} is {size_text} B, the file is {blob.stat().st_size} B')
        blob_bytes = blob.read_bytes()
        actual = hashlib.sha256(blob_bytes).hexdigest()
        if actual != want_sha:
            fail(f'{manifest} sha256 for {name} is {want_sha}, the file hashes to {actual}')
        if app_tag_field != blob_header_app_tag(blob_bytes):
            fail(f'{manifest} appTag {app_tag_field[:12]}… is not the appTag in {name}’s own header '
                 f'({blob_header_app_tag(blob_bytes)[:12]}…): the manifest describes a different blob')
        if app_tag is not None and app_tag != app_tag_field:
            fail(f'{name} is paired for a different firmware: engine appTag {app_tag_field[:12]}… but '
                 f'{firmware.name} carries ELF SHA {app_tag[:12]}… — devices running this release would '
                 f'refuse the download, so rebuild the engine (scripts/build_pdf_module.py) and '
                 f'restage it (scripts/build_pdf_engine_manifest.py)')
        checked += 1
    print(f'pdf-engine: {checked} asset(s) verified against {manifest.name}'
          + (f' and paired with {firmware.name}' if app_tag else ''))


def build(release_dir: Path, source: Path, output: Path, pages_base: str) -> dict:
    release_dir = release_dir.resolve()
    source = source.resolve()
    output = output.resolve()
    if not (source / 'index.html').is_file():
        fail(f'no {source / "index.html"}')
    latest = load(release_dir / 'latest.json')
    version = latest.get('version')
    if not isinstance(version, str) or not version:
        fail('latest.json has no version')
    for name in REQUIRED_MANIFESTS:
        check_manifest(release_dir, name)

    ota = load(release_dir / 'ota' / 'readpico.json')
    firmware_url = ota.get('assets', [{}])[0].get('browser_download_url', '')
    firmware_name = latest['firmware'].get('filename', 'readpico-firmware.bin')
    # 0.1.1 and older advertise the Pages copy; 0.1.2+ deliberately point the
    # device at the GitHub release asset (mirror-prefixed), because Pages is slow
    # from mainland China. Accept either, but it must name THIS version's file.
    pages_suffix = f'/downloads/{version}/{firmware_name}'
    github_suffix = f'/releases/download/cpyos-{version}/{firmware_name}'
    if firmware_url and not (firmware_url.endswith(pages_suffix) or firmware_url.endswith(github_suffix)):
        fail(f'OTA firmware URL {firmware_url!r} ends with neither {pages_suffix!r} nor {github_suffix!r}')
    if latest['firmware'].get('sha256') != ota.get('assets', [{}])[0].get('sha256'):
        fail('latest.json and the OTA manifest disagree on the firmware sha256')

    if output.exists():
        shutil.rmtree(output)
    shutil.copytree(source, output)
    (output / '.nojekyll').write_text('', encoding='utf-8')
    check_pdf_engine(output, release_dir / firmware_name)

    downloads = output / 'downloads' / version
    downloads.mkdir(parents=True, exist_ok=True)
    copied = 0
    for path in sorted(release_dir.iterdir()):
        if not path.is_file():
            continue
        if path.name in {'latest.json'} or path.suffix == '.zip':
            continue
        shutil.copy2(path, downloads / path.name)
        copied += 1
    (output / 'ota').mkdir(exist_ok=True)
    shutil.copy2(release_dir / 'ota' / 'readpico.json', output / 'ota' / 'readpico.json')
    packs = release_dir / 'readpico-packs.txt'
    if packs.is_file():
        shutil.copy2(packs, output / 'ota' / 'readpico-packs.txt')
    shutil.copy2(release_dir / 'latest.json', output / 'latest.json')

    print(f'Pages artifact -> {output}')
    print(f'  release {version}: {copied} files under downloads/{version}')
    print(f'  OTA manifest: /ota/readpico.json')
    return latest


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description='Assemble the CPYOS GitHub Pages artifact.')
    parser.add_argument('--release-dir', required=True)
    parser.add_argument('--source', default=str(Path(__file__).resolve().parent.parent / 'site'))
    parser.add_argument('--output', default=str(Path(__file__).resolve().parent.parent / '_site'))
    parser.add_argument('--pages-base', default='https://yana-hangabina.github.io/cpyos')
    args = parser.parse_args(argv)
    build(Path(args.release_dir), Path(args.source), Path(args.output), args.pages_base)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())

#!/usr/bin/env python3
"""ReleaseDescriptor generator and validator (R2.1/R2.2/R2.3).

One immutable, schema-versioned description per release/device/artifact.  OTA
manifests, web install plans, market entries and asset verification all derive
their compatibility answer from this descriptor instead of inferring it from a
tag name or version string.

    python3 scripts/release_descriptor.py --release-dir dist/cpyos/0.8.12 \
        --device readpico --version 0.8.12 --artifact-kind ota-app --out /tmp/desc.json

Exit status is 1 on any invalid combination (layout changed yet descriptor is
OTA, wrong artifact kind, missing primary artifact, digest mismatch).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_release_compatibility  # noqa: E402
import install_plan  # noqa: E402

SCHEMA_VERSION = 1
ALLOWED_ARTIFACT_KINDS = ("factory", "ota-app", "data-pack", "plugin", "pdf-engine")
CHANNELS = ("stable", "beta", "development")


class DescriptorError(ValueError):
    pass


def _sha256(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _find_primary(release_dir: pathlib.Path, device: str, artifact_kind: str) -> pathlib.Path | None:
    patterns = {
        "factory": ["*factory*.bin"],
        "ota-app": ["*firmware*.bin", "cpyos-plus-*.bin", "cpyos-*.bin"],
        "data-pack": ["*packs*.txt", "*data*.bin"],
        "plugin": ["*.cpx", "*.cplug"],
        "pdf-engine": ["*pdfmod*.bin", "*pdf-engine*.bin"],
    }[artifact_kind]
    for pattern in patterns:
        candidates = [p for p in sorted(release_dir.glob(pattern))
                      if p.is_file() and ("plus" in p.name) == (device == "plus")]
        if candidates:
            return candidates[0]
    if artifact_kind == "factory" and device == "readpico" and (release_dir / "manifest-install.json").is_file():
        # Read Pico ships a full install bundle (bootloader/table/slots/packs) rather
        # than one merged factory blob; the firmware is the image that identifies it.
        for candidate in sorted(release_dir.glob("*firmware*.bin")):
            if candidate.is_file() and "plus" not in candidate.name:
                return candidate
    return None


def build_descriptor(
    release_dir: pathlib.Path,
    device: str,
    version: str,
    artifact_kind: str,
    *,
    previous_dir: pathlib.Path | None = None,
    min_previous_version: str = "0.8.0",
    capabilities: list[str] | tuple[str, ...] = (),
    dependencies: list[str] | tuple[str, ...] = (),
    channel: str = "stable",
) -> dict:
    if device not in ("readpico", "plus"):
        raise DescriptorError(f"unsupported device: {device}")
    if artifact_kind not in ALLOWED_ARTIFACT_KINDS:
        raise DescriptorError(f"invalid artifactKind: {artifact_kind}")
    if channel not in CHANNELS:
        raise DescriptorError(f"invalid channel: {channel}")
    release_dir = pathlib.Path(release_dir)
    if not release_dir.is_dir():
        raise DescriptorError(f"release directory does not exist: {release_dir}")
    try:
        layout = check_release_compatibility.describe(release_dir, device)
    except SystemExit as exc:
        raise DescriptorError(str(exc)) from exc

    if previous_dir is not None:
        try:
            previous = check_release_compatibility.describe(pathlib.Path(previous_dir), device)
        except SystemExit as exc:
            raise DescriptorError(str(exc)) from exc
        changed = check_release_compatibility.compare(layout, previous)
        if changed and artifact_kind == "ota-app":
            raise DescriptorError("layout changed; an OTA descriptor is invalid: " + "; ".join(changed))
        if changed:
            upgrade_manifests = [name for name in check_release_compatibility.UPGRADE_MANIFESTS
                                 if (release_dir / name).is_file()]
            if upgrade_manifests:
                raise DescriptorError("layout changed but release still ships " + ", ".join(upgrade_manifests))

    primary = _find_primary(release_dir, device, artifact_kind)
    if primary is None:
        raise DescriptorError(f"no {artifact_kind} artifact found for {device} in {release_dir}")
    if artifact_kind == "factory" and "factory" not in primary.name:
        readpico_bundle = device == "readpico" and (release_dir / "manifest-install.json").is_file()
        if not readpico_bundle:
            raise DescriptorError(f"factory descriptor points at non-factory artifact {primary.name}")

    descriptor = {
        "schemaVersion": SCHEMA_VERSION,
        "product": "cpyos",
        "boardId": device,
        "hardwareRevision": "rev0.2" if device == "readpico" else "e4p",
        "chipId": install_plan.DEVICES[device]["chipId"],
        "layoutKey": layout["layoutKey"],
        "appVersion": version,
        "minPreviousVersion": min_previous_version,
        "artifactKind": artifact_kind,
        "packSchema": 1,
        "pluginAbi": 1,
        "engineAbi": 4,
        "hostApi": 1,
        "capabilities": sorted(set(capabilities)),
        "sha256": _sha256(primary),
        "size": primary.stat().st_size,
        "dependencies": sorted(set(dependencies)),
        "primaryArtifact": primary.name,
        "channel": channel,
    }
    validate_descriptor(descriptor, release_dir)
    return descriptor


def descriptor_json(descriptor: dict) -> str:
    return json.dumps(descriptor, sort_keys=True, separators=(",", ":"), ensure_ascii=False) + "\n"


def validate_descriptor(descriptor: dict, release_dir: pathlib.Path | None = None) -> None:
    required = ("schemaVersion", "product", "boardId", "chipId", "layoutKey", "appVersion",
                "artifactKind", "capabilities", "sha256", "size", "dependencies")
    missing = [key for key in required if key not in descriptor]
    if missing:
        raise DescriptorError("descriptor missing fields: " + ", ".join(missing))
    if descriptor["schemaVersion"] != SCHEMA_VERSION:
        raise DescriptorError(f"unsupported schemaVersion {descriptor['schemaVersion']}")
    if descriptor["artifactKind"] not in ALLOWED_ARTIFACT_KINDS:
        raise DescriptorError(f"invalid artifactKind: {descriptor['artifactKind']}")
    expected_chip = install_plan.DEVICES.get(descriptor["boardId"], {}).get("chipId")
    if expected_chip is None or descriptor["chipId"] != expected_chip:
        raise DescriptorError("chipId does not match boardId")
    if release_dir is not None:
        primary = release_dir / descriptor.get("primaryArtifact", "")
        if not primary.is_file():
            raise DescriptorError(f"primary artifact missing: {primary}")
        if primary.stat().st_size != descriptor["size"]:
            raise DescriptorError("primary artifact size mismatch")
        if _sha256(primary) != descriptor["sha256"]:
            raise DescriptorError("primary artifact digest mismatch")
        layout = check_release_compatibility.describe(release_dir, descriptor["boardId"])
        if layout["layoutKey"] != descriptor["layoutKey"]:
            raise DescriptorError("layoutKey does not match the release partition table")


def consume(descriptor: dict, consumer: str, device: str, expected_kind: str) -> str:
    """Compatibility verdict shared by device OTA, web flasher and market."""
    if consumer not in ("ota", "web-flasher", "market"):
        raise DescriptorError(f"unknown consumer: {consumer}")
    validate_descriptor(descriptor)
    if descriptor["boardId"] != device:
        raise DescriptorError(f"{consumer}: descriptor is for {descriptor['boardId']}, not {device}")
    if descriptor["artifactKind"] != expected_kind:
        raise DescriptorError(
            f"{consumer}: artifactKind {descriptor['artifactKind']} refused, expected {expected_kind}")
    return "accept"


def advance_channel(pointers: dict, channel: str, version: str) -> dict:
    """Explicit channel advance; creating a release never calls this implicitly."""
    if channel not in CHANNELS:
        raise DescriptorError(f"invalid channel: {channel}")
    updated = dict(pointers)
    updated[channel] = version
    return updated


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--release-dir", required=True)
    parser.add_argument("--device", choices=("readpico", "plus"), required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--artifact-kind", choices=ALLOWED_ARTIFACT_KINDS, required=True)
    parser.add_argument("--previous", default=None)
    parser.add_argument("--channel", choices=CHANNELS, default="stable")
    parser.add_argument("--out", default=None)
    args = parser.parse_args(argv)
    try:
        descriptor = build_descriptor(
            pathlib.Path(args.release_dir), args.device, args.version, args.artifact_kind,
            previous_dir=pathlib.Path(args.previous) if args.previous else None,
            channel=args.channel,
        )
    except DescriptorError as exc:
        print(f"release descriptor: {exc}", file=sys.stderr)
        return 1
    text = descriptor_json(descriptor)
    if args.out:
        pathlib.Path(args.out).write_text(text, encoding="utf-8")
    else:
        sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())

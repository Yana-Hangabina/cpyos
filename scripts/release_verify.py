#!/usr/bin/env python3
"""Final-asset verification helpers (R2.4) shared by release gates and tests.

Each historical incident is a negative case here:
  * latest stolen by a Plus-only release -> device OTA URLs 404;
  * a pack manifest naming a file that is not in the release;
  * a factory descriptor consuming an app-only image (or vice versa).
"""
from __future__ import annotations

import pathlib

from release_descriptor import DescriptorError, validate_descriptor


class VerificationError(ValueError):
    pass


def verify_latest_pointer(pointers: dict, device: str, expected_version: str) -> None:
    actual = pointers.get("latest")
    if actual != expected_version:
        raise VerificationError(
            f"latest pointer is {actual!r}; device updates for {device} require {expected_version!r}")
    if device == "readpico" and actual.startswith("cpyos-plus"):
        raise VerificationError("readpico latest pointer was stolen by a Plus release")


def verify_manifest_assets(release_dir: pathlib.Path, listing_name: str = "readpico-packs.txt") -> None:
    listing = release_dir / listing_name
    if not listing.is_file():
        raise VerificationError(f"missing pack manifest: {listing_name}")
    names = []
    for line in listing.read_text(encoding="utf-8").splitlines():
        fields = line.split()
        if len(fields) >= 4:
            names.append(fields[0])
    if not names:
        raise VerificationError(f"{listing_name} lists no assets")
    missing = [name for name in names if not (release_dir / name).is_file()]
    if missing:
        raise VerificationError("manifest names missing assets: " + ", ".join(missing))


def verify_artifact_kind(release_dir: pathlib.Path, descriptor: dict, expected_kind: str,
                         require_factory: bool = False) -> None:
    if descriptor.get("artifactKind") != expected_kind:
        raise VerificationError(
            f"artifactKind {descriptor.get('artifactKind')} refused; expected {expected_kind}")
    primary = descriptor.get("primaryArtifact", "")
    if expected_kind == "factory" and "factory" not in primary:
        raise VerificationError("factory install requires a full factory image, not app-only")
    if expected_kind == "ota-app" and "factory" in primary:
        raise VerificationError("OTA descriptor must not point at a factory image")
    if require_factory and expected_kind != "factory":
        raise VerificationError("market inventory requires a factory artifact")
    try:
        validate_descriptor(descriptor, release_dir)
    except DescriptorError as exc:
        raise VerificationError(str(exc)) from exc


def verify_final_assets(release_dir: pathlib.Path, descriptor: dict, pointers: dict,
                        device: str, expected_version: str, expected_kind: str,
                        listing_name: str = "readpico-packs.txt") -> None:
    verify_latest_pointer(pointers, device, expected_version)
    verify_art_manifest_if_present(release_dir, listing_name)
    verify_artifact_kind(release_dir, descriptor, expected_kind,
                         require_factory=(device == "plus" and expected_kind == "factory"))


def verify_art_manifest_if_present(release_dir: pathlib.Path, listing_name: str) -> None:
    if (release_dir / listing_name).is_file():
        verify_manifest_assets(release_dir, listing_name)

#!/usr/bin/env python3
"""Every GitHub-hosted download must run on the measured policy, not its own copy.

Why this exists: the 2026-12-08 hardware round turned the font-extension download
from 0-8 KB/s (13-45 s stalls) into 10.4 MB at 87 KB/s over one connection. The
font packs were only one of six features fetching the same kind of asset, and the
others had each grown their own -- or no -- route handling: a single URL per
file, a handshake per file, no Range resume, no measured route pick. A green
module suite says nothing about that; this gate reads the wiring.

Assertions (named so a failure says which link broke):

  helper-uses-policy  src/network/AssetDownload.cpp builds the shared shortlist,
                      measures the route, runs one netdl::Session, asks for Range
                      resume and stops the ladder when the network itself is gone.
  helper-keeps-bytes  the helper never deletes the caller's file, so a dropped
                      link costs waiting time rather than the bytes already on the
                      card.
  callers-migrated    the four pack-style call sites reference
                      netdl::downloadAsset and no longer call
                      HttpDownloader::downloadToFile directly.
  floor               at least four callers are checked: a scan that matches
                      nothing reports the same green as one that checked
                      everything.

Teeth: three mutations (drop the NoWifi stop, drop the resume argument, revert one
caller to downloadToFile) must each turn the gate red.

Run: python3 -m unittest scripts.tests.test_asset_download_policy
"""
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
HELPER = ROOT / "src/network/AssetDownload.cpp"
CALLERS = [
    ROOT / "src/plugins/PluginCatalog.cpp",
    ROOT / "src/activities/settings/FontDownloadActivity.cpp",
    ROOT / "src/activities/settings/DictionaryDownloadActivity.cpp",
    ROOT / "src/network/OtaUpdater.cpp",
    ROOT / "src/pdf/PdfEngineUpdate.cpp",
    ROOT / "src/activities/CatalogActivity.cpp",
]

LINE_COMMENT = re.compile(r"//[^\n]*")
BLOCK_COMMENT = re.compile(r"/\*.*?\*/", re.S)


def without_comments(text: str) -> str:
    return LINE_COMMENT.sub("", BLOCK_COMMENT.sub("", text))


def helper_problems(text: str) -> list[str]:
    code = without_comments(text)
    problems = []
    checks = [
        ("shortlist", "buildGithubShortlist("),
        ("measured route", "selectUrl("),
        ("session", "Session session("),
        ("resume", "sizeOnCard("),
        ("caller-owned staging", "Staging::CallerOwned"),
        ("network stop", "HttpDownloader::NO_WIFI"),
    ]
    for name, needle in checks:
        if needle not in code:
            problems.append(f"helper lost {name}: expected {needle!r}")
    if "Storage.remove(" in code:
        problems.append("helper removes the caller's file; a dropped link must keep the bytes")
    return problems


MANIFEST_MARK = "MANIFEST"


def caller_problems(path: pathlib.Path) -> list[str]:
    return caller_problems_with_text(path.name, path.read_text(encoding="utf-8"))


def caller_problems_with_text(name: str, text: str) -> list[str]:
    """A manifest is a few KB of JSON: a bare fetch is right for it. The rule is
    about *packs* -- the multi-hundred-KB bodies -- which must go through the
    shared policy. A direct downloadToFile call is tolerated only when its own
    argument list names the manifest temp."""
    code = without_comments(text)
    problems = []
    if "netdl::downloadAsset(" not in code:
        problems.append(f"{name}: does not use netdl::downloadAsset")
    for match in re.finditer(r"HttpDownloader::downloadToFile\(", code):
        window = code[match.start():match.start() + 260]
        if MANIFEST_MARK in window:
            continue
        problems.append(f"{name}: a pack still calls HttpDownloader::downloadToFile directly")
        break
    return problems


class AssetDownloadPolicy(unittest.TestCase):
    def test_shipped_wiring(self):
        self.assertTrue(HELPER.is_file(), f"missing {HELPER}")
        self.assertEqual([], helper_problems(HELPER.read_text(encoding="utf-8")))
        problems = []
        for path in CALLERS:
            self.assertTrue(path.is_file(), f"missing {path}")
            problems += caller_problems(path)
        self.assertEqual([], problems)
        self.assertGreaterEqual(len(CALLERS), 4)

    def test_mutations_are_caught(self):
        text = HELPER.read_text(encoding="utf-8")
        for needle, why in (
            ("HttpDownloader::NO_WIFI", "dropping the NoWifi stop"),
            ("sizeOnCard(", "dropping the resume offset"),
            ("selectUrl(", "dropping the measured route pick"),
        ):
            self.assertIn(needle, text)
            mutated = text.replace(needle, "/* removed */")
            self.assertNotEqual(text, mutated)
            self.assertTrue(helper_problems(mutated), f"mutation not caught: {why}")

        caller = CALLERS[0].read_text(encoding="utf-8")
        reverted = caller.replace("netdl::downloadAsset(", "HttpDownloader::downloadToFile(", 1)
        self.assertNotEqual(caller, reverted)
        self.assertTrue(caller_problems_with_text(CALLERS[0].name, reverted), "caller revert not caught")

    def test_empty_source_is_red(self):
        self.assertTrue(helper_problems(""))


if __name__ == "__main__":
    unittest.main()
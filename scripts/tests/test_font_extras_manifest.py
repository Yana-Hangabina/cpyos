import hashlib
import json
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts" / "build_font_extras_manifest.py"
sys.path.insert(0, str(ROOT / "scripts"))
import build_font_extras_manifest as bfe  # noqa: E402  (shared regexes, not restated here)


class FontExtrasManifestTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        (self.dir / "Ext.ttf").write_bytes(b"\x00\x01\x00\x00" + b"x" * 508)
        (self.dir / "Emoji.ttf").write_bytes(b"\x00\x01\x00\x00" + b"e" * 1020)
        self.spec = {
            "packs": [
                {
                    "id": "emoji-full",
                    "kind": "emoji",
                    "family": "-",
                    "name": "Emoji",
                    "file": "Emoji.ttf",
                    "url": "https://github.com/o/r/releases/download/f/Emoji.ttf",
                },
                {
                    "id": "ext",
                    "kind": "fallback",
                    "family": "CPYOSExt",
                    "name": "Ext",
                    "file": "Ext.ttf",
                    "url": "https://github.com/o/r/releases/download/f/Ext.ttf",
                },
            ]
        }

    def tearDown(self):
        self.tmp.cleanup()

    def run_build(self, spec=None, out=None, check=False, fmt=None, url_prefix=None):
        spec_path = self.dir / "packs.json"
        spec_path.write_text(json.dumps(spec if spec is not None else self.spec), encoding="utf-8")
        cmd = [sys.executable, str(SCRIPT), "--spec", str(spec_path), "--assets-dir", str(self.dir)]
        if out is not None:
            cmd += ["--out", str(out)]
        if fmt is not None:
            cmd += ["--format", fmt]
        if url_prefix is not None:
            cmd += ["--url-prefix", url_prefix]
        if check:
            cmd += ["--check"]
        return subprocess.run(cmd, text=True, capture_output=True)

    def test_builds_manifest_with_size_and_sha(self):
        out = self.dir / "manifest-v1.txt"
        result = self.run_build(out=out)
        self.assertEqual(result.returncode, 0, result.stderr)
        lines = out.read_text(encoding="utf-8").splitlines()
        self.assertEqual(lines[0], "FEXT1")
        emoji = lines[1].split("\t")
        self.assertEqual(emoji[0], "pack")
        self.assertEqual(emoji[1], "emoji-full")
        self.assertEqual(emoji[2], "emoji")
        self.assertEqual(emoji[3], "-")
        self.assertEqual(emoji[6], "1024")
        self.assertEqual(emoji[7], hashlib.sha256(b"\x00\x01\x00\x00" + b"e" * 1020).hexdigest())
        ext = lines[2].split("\t")
        self.assertEqual(ext[2], "fallback")
        self.assertEqual(ext[3], "CPYOSExt")
        self.assertEqual(ext[6], "512")

    def test_check_detects_stale_manifest(self):
        out = self.dir / "manifest-v1.txt"
        self.assertEqual(self.run_build(out=out).returncode, 0)
        self.assertEqual(self.run_build(out=out, check=True).returncode, 0)
        (self.dir / "Ext.ttf").write_bytes(b"y" * 512)
        self.assertNotEqual(self.run_build(out=out, check=True).returncode, 0)

    def test_rejects_duplicate_id_and_family(self):
        spec = json.loads(json.dumps(self.spec))
        spec["packs"][0]["id"] = "ext"
        spec["packs"][1]["id"] = "ext"
        result = self.run_build(spec=spec)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("duplicate id", result.stderr)

        spec = json.loads(json.dumps(self.spec))
        spec["packs"][0].update({"kind": "fallback", "family": "CPYOSExt"})
        spec["packs"][1].update({"kind": "fallback", "family": "CPYOSExt"})
        result = self.run_build(spec=spec)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("duplicate family", result.stderr)

    def test_rejects_unsafe_or_invalid_fields(self):
        cases = [
            ({"id": "bad id"}, "invalid id"),
            ({"family": "../x"}, "invalid family"),
            ({"file": "../Ext.ttf"}, "invalid file"),
            ({"file": "Ext.cpfont"}, ".ttf/.otf/.ttc"),
            ({"file": "..Ext.ttf"}, "invalid file"),
            ({"name": "Bad\x01Name"}, "invalid name"),
            ({"url": "http://e/Ext.ttf"}, "https"),
            ({"url": "https:///Ext.ttf"}, "https"),
            ({"kind": "other"}, "kind"),
        ]
        for index, (patch, needle) in enumerate(cases):
            spec = json.loads(json.dumps(self.spec))
            spec["packs"][1].update(patch)
            result = self.run_build(spec=spec)
            self.assertNotEqual(result.returncode, 0, f"case {index} should fail")
            self.assertIn(needle, result.stderr)

    def test_rejects_missing_or_tiny_asset(self):
        self.spec["packs"][1]["file"] = "missing.ttf"
        result = self.run_build(spec=self.spec)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("missing asset", result.stderr)

        self.spec["packs"][1]["file"] = "Ext.ttf"
        (self.dir / "Ext.ttf").write_bytes(b"x" * 10)
        result = self.run_build(spec=self.spec)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("out of range", result.stderr)

    def test_rejects_non_sfnt_asset(self):
        (self.dir / "Ext.ttf").write_bytes(b"x" * 512)
        result = self.run_build(spec=self.spec)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not an sfnt", result.stderr)

    def test_v2_adds_the_tier_column_and_defaults_to_none(self):
        spec = json.loads(json.dumps(self.spec))
        spec["packs"][1]["tier"] = "8105"
        out = self.dir / "manifest-v2.txt"
        result = self.run_build(spec=spec, out=out, fmt="v2")
        self.assertEqual(result.returncode, 0, result.stderr)
        lines = out.read_text(encoding="utf-8").splitlines()
        self.assertEqual(lines[0], "FEXT2")
        self.assertEqual(len(lines[1].split("\t")), 10)
        self.assertEqual(lines[2].split("\t")[-1], "8105")
        # A pack that claims nothing writes "-", it does not shrink the row.
        self.assertEqual(lines[1].split("\t")[-1], "-")

    def test_v1_refuses_to_drop_a_declared_tier(self):
        """The ordering footgun, made un-shippable.

        Publishing a manifest whose field the device cannot read would be silent; publishing
        v1 with the field quietly dropped is the same mistake in the other direction. FEXT2
        stays opt-in until firmware parses it, so this must be an error rather than a warning.
        """
        spec = json.loads(json.dumps(self.spec))
        spec["packs"][1]["tier"] = "8105"
        result = self.run_build(spec=spec)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("--format v2", result.stderr)

    def test_v2_rejects_an_unusable_tier(self):
        for bad in ("8 105", "12345678", "", "8105;rm"):
            spec = json.loads(json.dumps(self.spec))
            spec["packs"][1]["tier"] = bad
            result = self.run_build(spec=spec, fmt="v2")
            self.assertNotEqual(result.returncode, 0, f"{bad!r} was accepted")
            self.assertIn("tier", result.stderr)

    def test_default_output_is_still_v1(self):
        # Nothing may start publishing v2 by accident; the flag is the only way.
        result = self.run_build(out=self.dir / "m.txt")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.dir / "m.txt").read_text(encoding="utf-8").splitlines()[0], "FEXT1")

    def test_tier_rule_agrees_with_the_device_parser(self):
        """One rule, two languages -- checked structurally, because that is the drift class.

        The generator must not emit a value the firmware rejects (a manifest the device refuses
        reads as a silent "no updates"). So compare what each side actually allows: the alphabet
        and the length bound, read out of the sources instead of restated here.
        """
        src = (ROOT / "src" / "FontExtrasFormat.cpp").read_text()
        header = (ROOT / "src" / "FontExtrasFormat.h").read_text()
        body = src.split("bool isValidTier", 1)[1].split("\n}", 1)[0]
        self.assertIn("asciiAlphaNum(c)", body, "the C++ tier rule no longer allows alphanumerics")
        cpp_punct = set(re.findall(r"c == '(.)'", body))
        self.assertTrue(cpp_punct, "no explicit punctuation found in isValidTier")

        char_class = re.search(r"\[([^\]]+)\]", bfe.TIER_RE.pattern).group(1)
        py_punct = set(char_class.replace("A-Z", "").replace("a-z", "").replace("0-9", "").replace("\\.", "."))
        self.assertEqual(cpp_punct, py_punct, f"alphabet drift: {cpp_punct} vs {py_punct}")

        # ... and the comparison has to discriminate. Without this loop the assertion above is
        # only as good as the day it was written: if one side later loses a character, the set
        # equality is the whole defence, so prove it fires by removing each one in memory.
        for needle in (" || c == '_'", " || c == '.'", " || c == '-'"):
            self.assertEqual(body.count(needle), 1, f"expected exactly one {needle} in isValidTier")
            dropped = set(re.findall(r"c == '(.)'", body.replace(needle, "")))
            self.assertNotEqual(dropped, py_punct, f"dropping {needle} went unnoticed")

        max_bytes = int(re.search(r"kMaxTierBytes = (\d+)", header).group(1))
        bound = re.search(r"\{1,(\d+)\}", bfe.TIER_RE.pattern)
        self.assertIsNotNone(bound, "the python tier rule lost its length bound")
        self.assertEqual(int(bound.group(1)), max_bytes - 1,
                         "python allows a length the device's char[] cannot hold")



class UrlPrefixTest(unittest.TestCase):
    """--url-prefix: the only speed fix that reaches firmware already in the field.

    Three properties have to hold at once, so each gets its own test:
      * with the flag, every URL column is prefixed and nothing else changed;
      * the prefixed row is still something the FEXT1 parser accepts (9 columns, https://,
        a non-slash at offset 8, fits char url[321]) -- a row the device rejects is a whole
        manifest the device rejects, and that reads to the user as "no updates";
      * without the flag the bytes are exactly what the script wrote before the flag existed.
    """

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        (self.dir / "Ext.ttf").write_bytes(b"\x00\x01\x00\x00" + b"x" * 508)
        self.spec = {"packs": [{"id": "ext", "kind": "fallback", "family": "CPYOSExt", "name": "Ext",
                                "file": "Ext.ttf", "url": "https://raw.githubusercontent.com/o/r/x.ttf"}]}
        self.spec_path = self.dir / "packs.json"
        self.spec_path.write_text(json.dumps(self.spec), encoding="utf-8")

    def tearDown(self):
        self.tmp.cleanup()

    def build(self, url_prefix=None, spec=None):
        path = self.dir / "spec.json"
        path.write_text(json.dumps(spec if spec is not None else self.spec), encoding="utf-8")
        cmd = [sys.executable, str(SCRIPT), "--spec", str(path), "--assets-dir", str(self.dir)]
        if url_prefix is not None:
            cmd += ["--url-prefix", url_prefix]
        return subprocess.run(cmd, text=True, capture_output=True)

    def test_prefix_rewrites_only_the_url_column(self):
        bare = self.build()
        self.assertEqual(bare.returncode, 0, bare.stderr)
        prefixed = self.build("https://gh-proxy.org/")
        self.assertEqual(prefixed.returncode, 0, prefixed.stderr)
        bare_rows = bare.stdout.splitlines()
        new_rows = prefixed.stdout.splitlines()
        self.assertEqual(bare_rows[0], new_rows[0], "header must not change: a new column means a new format")
        self.assertEqual(len(bare_rows), len(new_rows))
        for before, after in zip(bare_rows[1:], new_rows[1:]):
            b, a = before.split("\t"), after.split("\t")
            self.assertEqual(len(b), 9)
            self.assertEqual(len(a), 9, "the prefix must not add a column")
            self.assertEqual(b[:8], a[:8], "sha256/size describe the unmodified font, so they must not move")
            self.assertEqual(a[8], "https://gh-proxy.org/" + b[8])

    def test_prefixed_rows_still_pass_the_device_url_rules(self):
        """Re-derive isValidUrl() out of the shipped C++ rather than restating it."""
        src = (ROOT / "src" / "FontExtrasFormat.cpp").read_text()
        body = src.split("bool isValidUrl", 1)[1].split("\n}", 1)[0]
        self.assertIn('rfind("https://", 0) != 0', body, "the device url rule changed shape; update this probe")
        result = self.build("https://gh-proxy.org/")
        self.assertEqual(result.returncode, 0, result.stderr)
        for row in result.stdout.splitlines()[1:]:
            fields = row.split("\t")
            self.assertEqual(len(fields), 9, "column count is a hard rejection in FontExtrasFormat.cpp")
            url = fields[8]
            self.assertTrue(url.startswith("https://"))
            self.assertNotEqual(url[8], "/", "the device rejects a slash right after the scheme")
            self.assertFalse([c for c in url if ord(c) <= 0x20 or ord(c) == 0x7F])
            self.assertLessEqual(len(url), bfe.MAX_URL_BYTES)

    def test_max_url_cap_agrees_with_the_device(self):
        header = (ROOT / "src" / "FontExtrasFormat.h").read_text()
        cap = int(re.search(r"kMaxUrlBytes = (\d+)", header).group(1))
        self.assertEqual(cap, bfe.MAX_URL_BYTES,
                         "generator cap and the device's char[] disagree: prefixed rows could be truncated")

    def test_every_advertised_mirror_is_in_the_firmware_list(self):
        """A manifest may only prefix a route the firmware knows how to strip.

        download_routes::stripMirrorPrefix() and mirrorPrefixForUrl() walk
        CPYOS_DOWNLOAD_MIRRORS, so a prefix that is not in that array makes the device
        treat the prefixed URL as some other origin: the shortlist then contains the mirror
        twice over and never contains GitHub direct at all. That is a silent route-planning
        failure, and it is exactly the drift between the site's data and the firmware's.
        """
        endpoints = (ROOT / "src" / "network" / "CrossMuxEndpoints.h").read_text()
        block = endpoints.split("CPYOS_DOWNLOAD_MIRRORS[] = {", 1)[1].split("};", 1)[0]
        mirrors = set(re.findall(r'"(https://[^"]+)"', block))
        self.assertTrue(mirrors, "no mirrors found in CrossMuxEndpoints.h -- this check is vacuous")
        published = ROOT / "site" / "fonts" / "manifest-v1.txt"
        if not published.is_file():
            self.skipTest("no published manifest to check")
        for row in published.read_text(encoding="utf-8").splitlines()[1:]:
            url = row.split("\t")[8]
            if url.startswith("https://raw.") or url.startswith("https://github.com/"):
                continue  # unprefixed is always legal
            prefix = url[:url.index("https://", 8)]
            self.assertIn(prefix, mirrors, f"{prefix!r} is advertised but the firmware cannot strip it")

    def test_without_the_flag_the_output_is_the_stored_bytes(self):
        expected = (
            "FEXT1\n"
            "pack\text\tfallback\tCPYOSExt\tExt\tExt.ttf\t512\t"
            + hashlib.sha256(b"\x00\x01\x00\x00" + b"x" * 508).hexdigest()
            + "\thttps://raw.githubusercontent.com/o/r/x.ttf\n"
        )
        result = self.build()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, expected)
        # An explicitly empty prefix is the same thing, not a fourth state.
        empty = self.build("")
        self.assertEqual(empty.stdout, expected)

    def test_rejects_a_prefix_that_would_emit_an_unusable_url(self):
        cases = [
            ("https://gh-proxy.org", "trailing slash"),
            ("http://gh-proxy.org/", "https"),
            ("https://gh-proxy.org/proxy/", "path after the authority"),
            ("https://a b/", "space"),
            ("//gh-proxy.org/", "no scheme"),
        ]
        for prefix, _ in cases:
            result = self.build(prefix)
            self.assertNotEqual(result.returncode, 0, f"{prefix!r} was accepted as a prefix")
            self.assertIn("--url-prefix", result.stderr)

    def test_refuses_to_double_prefix(self):
        spec = json.loads(json.dumps(self.spec))
        spec["packs"][0]["url"] = "https://gh-proxy.org/https://raw.githubusercontent.com/o/r/x.ttf"
        result = self.build("https://gh-proxy.org/", spec=spec)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("already carries the prefix", result.stderr)

    def test_rejects_a_prefixed_url_the_device_cannot_hold(self):
        spec = json.loads(json.dumps(self.spec))
        spec["packs"][0]["url"] = "https://raw.githubusercontent.com/o/" + "r" * (bfe.MAX_URL_BYTES - 30) + ".ttf"
        result = self.build("https://gh-proxy.org/", spec=spec)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("byte cap", result.stderr)

    def test_published_site_manifest_is_the_prefixed_regeneration(self):
        """The file devices actually fetch, gated against the spec that produces it.

        Without this the checked-in manifest can drift from font-extras/packs.json and
        nothing notices -- which is how a URL fix stays on a laptop.
        """
        published = ROOT / "site" / "fonts" / "manifest-v1.txt"
        if not (ROOT / "font-extras" / "packs.json").is_file() or not published.is_file():
            self.skipTest("site font assets not present")
        ttf = ROOT / "site" / "fonts" / "CPYOSCJKCore.ttf"
        if not ttf.is_file():
            self.skipTest("font binaries not checked out")
        out = self.dir / "regen.txt"
        result = subprocess.run([sys.executable, str(SCRIPT), "--spec", str(ROOT / "font-extras" / "packs.json"),
                                 "--assets-dir", str(ROOT / "site" / "fonts"), "--url-prefix", "https://gh-proxy.org/",
                                 "--out", str(out)], text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(out.read_text(encoding="utf-8"), published.read_text(encoding="utf-8"),
                         "site/fonts/manifest-v1.txt is stale for font-extras/packs.json")
        for row in published.read_text(encoding="utf-8").splitlines()[1:]:
            self.assertTrue(row.split("\t")[8].startswith("https://gh-proxy.org/https://"),
                            "a published pack URL still points at the bare slow host")

if __name__ == "__main__":
    unittest.main()

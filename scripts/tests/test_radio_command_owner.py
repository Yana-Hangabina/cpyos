#!/usr/bin/env python3
"""Machine gate for the single radio-command owner.

The rule (src/NetworkStartup.h, "Radio ownership"): ``esp_wifi`` does not tolerate
a second mode/connect/scan/stop while one is executing -- it answers
``ESP_ERR_WIFI_STATE`` -- and a screen reads that refusal as a dead network.  That
is the root cause behind every readpico 「连接失败 / 错误:通用故障」 report since
0.8.0, and the closure required two things:

  1. every driver *command* runs under one gate, inside one module;
  2. nothing outside that module can issue one, because a rule some callers skip
     is not a rule.

Point 2 used to live only in a comment.  This gate makes it a machine check, and
it exists because of what the comment failed to prevent: ``WifiPowerSaveGuard``
issued ``esp_wifi_get_ps()``/``esp_wifi_set_ps()``/``esp_wifi_start()`` from the
download and JJWXC worker tasks -- outside the gate, on the exact tasks that race
a screen's join -- and ``OtaUpdater`` wrote ``WIFI_PS_MIN_MODEM`` back on its
failure path, re-arming the PHY-PLL allocation the project's whole modem-sleep
policy exists to avoid.

What is allowed:

  * commands (``esp_wifi_start``, ``esp_wifi_set_ps``, ``esp_wifi_deinit``, ...)
    only in ``src/NetworkStartup.cpp``;
  * read-only queries (``esp_wifi_get_ps`` and friends) also in the bench command
    handler, which has to read the policy back to prove it is in force
    (``CMD:WIFIPS``) instead of inferring it from silence.

The checker runs against synthetic fixtures (one violation that must be caught, one
clean file that must not be), and the real-tree scan has floors: a regex that
quietly stops matching must not be able to report green over zero hits.

Run: python3 scripts/tests/test_radio_command_owner.py
"""
import os
import pathlib
import re
import unittest

# Same hook as test_internal_flash_guard: a release tree is checked with this gate
# before packaging.
ROOT = pathlib.Path(os.environ.get("CPYOS_GUARD_ROOT") or pathlib.Path(__file__).resolve().parents[2]).resolve()
SHARED_ROOTS = ("src", "lib")
OWNER = "src/NetworkStartup.cpp"
# Read-only driver queries this gate deliberately permits outside the owner.
GETTER_ALLOW = {"src/main.cpp"}

COMMAND = re.compile(r"\besp_wifi_(?!get_|sta_get_ap_info)[a-z_0-9]*\s*\(")

# The render-memory reclaim is the radio's reserve: prepare() releases the UI's CJK
# faces for the SAE / 4-way headroom. A screen that calls it from onEnter() spends
# that reserve on its own list before the join (measured on the WiFi sheet: tap-time
# DMA 5.4 KB, below the 7.9 KB that connected). Only the sheet may reclaim on entry,
# because its scan is what brings the driver up; every other entry reclaims through
# setMode() at the join.
ON_ENTER = re.compile(r"::onEnter\s*\([^)]*\)\s*(?:override\s*)?\{")
ON_ENTER_PREPARE_ALLOW = {"src/activities/network/WifiSelectionActivity.cpp"}


def on_enter_prepare_hits(text: str):
    """Offsets of ::onEnter() bodies that call NetworkStartup::prepare()."""
    hits = []
    for match in ON_ENTER.finditer(text):
        i = match.end() - 1  # the '{'
        depth = 0
        for j in range(i, len(text)):
            if text[j] == "{":
                depth += 1
            elif text[j] == "}":
                depth -= 1
                if depth == 0:
                    if "NetworkStartup::prepare(" in text[i:j + 1]:
                        hits.append(match.start())
                    break
    return hits

QUERY = re.compile(r"\besp_wifi_(?:get_[a-z_0-9]*|sta_get_ap_info)\s*\(")
BLOCK_COMMENT = re.compile(r"/\*.*?\*/", re.S)
LINE_COMMENT = re.compile(r"//[^\n]*")


def code_only(text: str) -> str:
    """Strip comments: this rule is documented in prose that names the calls."""
    return LINE_COMMENT.sub("", BLOCK_COMMENT.sub("", text))


def scan(root: pathlib.Path):
    """Yield (relative path, command hits, query hits) for the shared tree."""
    for sub in SHARED_ROOTS:
        base = root / sub
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if path.suffix not in {".cpp", ".h", ".hpp", ".c"}:
                continue
            try:
                text = code_only(path.read_text(encoding="utf-8", errors="replace"))
            except OSError:
                continue
            rel = str(path.relative_to(root))
            yield rel, COMMAND.findall(text), QUERY.findall(text)


class RadioCommandOwnerTest(unittest.TestCase):
    def setUp(self):
        self.assertTrue(ROOT.is_dir(), f"no tree at {ROOT}")

    # ---- fixture self-checks: the scanner must actually work ------------------
    def test_fixture_violation_is_caught(self):
        text = code_only("void f() {\n  esp_wifi_set_ps(WIFI_PS_NONE);\n}\n")
        self.assertEqual([m.group(0).strip() for m in COMMAND.finditer(text)],
                         ["esp_wifi_set_ps("],
                         "the command pattern no longer matches a raw driver command")

    def test_fixture_comment_mention_is_not_a_call(self):
        text = code_only("// it used to call esp_wifi_get_ps() directly\nvoid f() {}\n")
        self.assertEqual(COMMAND.findall(text), [])
        self.assertEqual(QUERY.findall(text), [])

    def test_fixture_query_is_not_a_command(self):
        text = code_only("esp_err_t e = esp_wifi_get_mode(&m); esp_wifi_start();\n")
        self.assertEqual([m.group(0).strip() for m in QUERY.finditer(text)], ["esp_wifi_get_mode("])
        self.assertEqual([m.group(0).strip() for m in COMMAND.finditer(text)], ["esp_wifi_start("])

    def test_fixture_destructor_after_comment_is_still_scanned(self):
        # WifiPowerSaveGuard's regression: the calls were real code that *looked*
        # like the prose around them.
        text = code_only("struct G {\n  ~G() { esp_wifi_set_ps(previous); }\n};\n")
        self.assertEqual(len(COMMAND.findall(text)), 1)

    def test_on_enter_reclaim_extractor(self):
        body = code_only("void A::onEnter() {\n  NetworkStartup::prepare(renderer);\n}\n")
        self.assertEqual(1, len(on_enter_prepare_hits(body)),
                         "the onEnter extractor no longer sees a prepare() in the body")
        nested = code_only("void A::onEnter() {\n  if (x) { y(); }\n  NetworkStartup::prepare(r);\n}\n")
        self.assertEqual(1, len(on_enter_prepare_hits(nested)), "a nested block hides the call")
        late = code_only("void A::onEnter() { }\nvoid A::loop() { NetworkStartup::prepare(r); }\n")
        self.assertEqual([], on_enter_prepare_hits(late), "a prepare outside onEnter is not this rule")

    def test_no_early_reclaim_in_on_enter(self):
        bad = []
        for sub in SHARED_ROOTS:
            base = ROOT / sub
            if not base.is_dir():
                continue
            for path in sorted(base.rglob("*")):
                if path.suffix not in {".cpp", ".h", ".hpp", ".c"}:
                    continue
                rel = str(path.relative_to(ROOT))
                if rel in ON_ENTER_PREPARE_ALLOW:
                    continue
                try:
                    text = code_only(path.read_text(encoding="utf-8", errors="replace"))
                except OSError:
                    continue
                if on_enter_prepare_hits(text):
                    bad.append(rel)
        self.assertEqual([], bad,
                         "a screen reclaims the radio's reserve in onEnter(); it is spent "
                         "on that screen's own list before the join (use setMode() at the join)")

    # ---- the rule must be able to fail over a real tree ----------------------
    def test_tree_rule_fails_on_an_injected_command(self):
        """A green scan is only worth anything if the same scan goes red on the bug.

        The fixtures above prove the regex; this proves the *rule*: a second
        `esp_wifi_stop()` in a screen, in a tree that otherwise looks like ours, has
        to be reported by the same code path the CI runs.
        """
        import shutil
        import tempfile

        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            (root / "src" / "activities").mkdir(parents=True)
            (root / "lib").mkdir()
            shutil.copyfile(ROOT / OWNER, root / OWNER)
            for name in ("src/main.cpp", "src/network/WifiPowerSaveGuard.h",
                         "src/activities/network/WifiSelectionActivity.cpp"):
                target = root / name
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(ROOT / name, target)
            # Clean first: the copied tree must pass, or the red below proves nothing.
            clean = [(rel, cmds) for rel, cmds, _q in scan(root) if cmds and rel != OWNER]
            self.assertEqual([], clean, "the copied tree already violates the rule; the fixture is not clean")

            (root / "src" / "activities" / "Sneaky.cpp").write_text(
                "#include <esp_wifi.h>\nvoid f() { esp_wifi_stop(); }\n", encoding="utf-8")
            offenders = [(rel, cmds) for rel, cmds, _q in scan(root) if cmds and rel != OWNER]
            self.assertEqual([("src/activities/Sneaky.cpp", ["esp_wifi_stop("])], offenders,
                             "an injected raw driver command slipped past the gate")

    # ---- the real tree -------------------------------------------------------
    def test_driver_commands_have_one_owner(self):
        offenders = []
        owner_hits = 0
        scanned = 0
        for rel, commands, _queries in scan(ROOT):
            scanned += 1
            if rel == OWNER:
                owner_hits += len(commands)
                continue
            if commands:
                offenders.append(f"{rel}: {sorted(set(c.strip() for c in commands))}")
        self.assertEqual([], offenders,
                         "esp_wifi driver commands outside src/NetworkStartup.cpp -- "
                         "they bypass the radio command gate (see this file's docstring)")
        # Floor: a pattern that stopped matching would pass the equality above with
        # zero hits, so the owner's own count is asserted too.
        self.assertGreaterEqual(owner_hits, 12,
                                f"only {owner_hits} driver commands found in the owner; "
                                "the pattern or the file has moved")
        self.assertGreaterEqual(scanned, 400,
                                f"only {scanned} shared sources scanned -- the roots are wrong")

    def test_queries_stay_where_they_are_needed(self):
        unexpected = []
        queries = 0
        for rel, _commands, found in scan(ROOT):
            queries += len(found)
            if found and rel != OWNER and rel not in GETTER_ALLOW:
                unexpected.append(f"{rel}: {sorted(set(q.strip() for q in found))}")
        self.assertEqual([], unexpected, "a new read-only driver query appeared outside the allow-list")
        self.assertGreaterEqual(queries, 4, f"only {queries} driver queries found; the pattern has moved")

    def test_power_save_guard_is_thin(self):
        # The specific regression this gate was written for.
        path = ROOT / "src/network/WifiPowerSaveGuard.h"
        text = code_only(path.read_text(encoding="utf-8"))
        self.assertEqual([], COMMAND.findall(text),
                         "WifiPowerSaveGuard must ask NetworkStartup, not the driver")
        self.assertEqual([], QUERY.findall(text))
        self.assertIn("NetworkStartup::requestNoModemSleep", text)
        # Restoring the previous mode is what re-armed the PHY PLL abort path.
        self.assertNotIn("WIFI_PS_MIN_MODEM", text)
        self.assertIn("NetworkStartup::hold", text)

    def test_ota_failure_path_does_not_rearm_modem_sleep(self):
        path = ROOT / "src/network/OtaUpdater.cpp"
        text = code_only(path.read_text(encoding="utf-8"))
        self.assertNotIn("WIFI_PS_MIN_MODEM", text,
                         "the OTA failure path writes modem sleep back on, which the "
                         "idle policy then has to fight")

    def test_sheet_does_not_trust_a_stored_status_for_its_deadline(self):
        # The released defect: one short wall-clock deadline over association *and*
        # DHCP, with the failure branch keyed on the two status values the Arduino
        # core happens to write for reasons 201/202 only.
        path = ROOT / "src/activities/network/WifiSelectionActivity.cpp"
        text = path.read_text(encoding="utf-8")
        self.assertIn("NetworkStartup::stationPhase", text,
                      "the sheet stopped asking the driver what the link is doing")
        self.assertIn("kAddressBudgetMs", text, "the address wait lost its own budget")
        self.assertNotIn("AUTO_CONNECTION_TIMEOUT_MS", text,
                         "the single short deadline over the whole join is back")
        # Every failure site must name its cause: the unclassified site is what made
        # the field reports undiagnosable, and made a refusal read as a cancellation.
        # Pinned loosely on purpose -- round 3 widened the argument from `cause` to a
        # `namedCause` that appends "; reboot needed", and an exact-match assertion
        # turned that improvement into a red gate without noticing anything wrong.
        self.assertRegex(
            text,
            r"recordFailure\(wifi_attempt::FailureKind::Refused,\s*\w+\)",
            "the refusal site stopped recording a named cause",
        )
        self.assertIn("; reboot needed", text,
                      "a bring-up the driver cannot roll back is no longer called out")
        self.assertIn("hadFailure_ = true", text)

    def test_deep_release_selects_the_smaller_reinit_ask(self):
        # The PDF reader deep-releases on entry. A re-init then only pays the driver's
        # own buffers (measured 24.9 KB returned), not the boot ask that also creates
        # the lwIP side. If the gate kept the boot number it would refuse a bring-up
        # that fits, and the Arduino core would then initialise the driver itself --
        # the ungated second owner this whole gate exists to prevent.
        text = code_only((ROOT / "src/NetworkStartup.cpp").read_text(encoding="utf-8"))
        deep = text.split("bool releaseRadioDeepInline() {", 1)
        if len(deep) != 2:
            deep = text.split("bool releaseRadioDeep() {", 1)
        self.assertEqual(2, len(deep), "releaseRadioDeep is gone")
        deep_body = deep[1].split("\n}", 1)[0]
        self.assertIn("g_driverDeepReleased.store(true", deep_body,
                      "the deep release no longer marks the smaller re-init ask")
        gate = text.split("const size_t coldInitNeed", 1)
        self.assertEqual(2, len(gate), "the cold-init gate no longer selects an ask")
        self.assertIn("g_driverDeepReleased", gate[1].split(";", 2)[0] + gate[1].split(";", 2)[1],
                      "the gate ignores the deep-release state")
        started = text.split("if (started) {", 1)
        self.assertIn("g_driverDeepReleased.store(false", started[1].split("\n  }", 1)[0],
                      "a successful bring-up does not clear the deep-release state")

    def test_cold_bring_up_is_paid_at_boot_not_from_a_reader(self):
        # The measured root cause: esp_wifi_init costs ~42.8 KB of internal DMA and this
        # target never gives it back, so it is paid exactly once per boot. At boot the
        # heap can pay (~145 KB before the panel, granted); from inside a book screen it
        # cannot (38,599 B measured, refused) -- and a refusal is sticky, because the
        # failed init keeps 22 KB that esp_wifi_deinit() refuses to reclaim.
        boot = code_only((ROOT / "src/main.cpp").read_text(encoding="utf-8"))
        self.assertIn("NetworkStartup::warmUpDriverOnceAfterBoot", boot,
                      "the cold esp_wifi_init is back to being paid by whichever screen "
                      "needs the radio first, which on readpico is the reader")
        # ★ It must run BEFORE the fonts load, not merely at some point in setup(). The
        # paired reclaim strips the render state, and that state is the radio's DMA
        # headroom. Paying the driver after setupDisplayAndFonts() made the reclaim strip
        # faces the dashboard was drawing with, and the reload landed in the non-DMA RTC
        # heap: a later join then freed 7.6 KB of internal of which only 1.2 KB was
        # DMA-capable, and every attempt died in AUTH_EXPIRE (202).
        warm_at = boot.find("NetworkStartup::warmUpDriverOnceAfterBoot(")
        fonts_at = boot.find("setupDisplayAndFonts(resume != BootResume::Splash")
        self.assertGreaterEqual(warm_at, 0, "the boot-time warm-up call is gone")
        self.assertGreater(fonts_at, warm_at,
                           "the boot-time warm-up moved back after the font/UI load, so the "
                           "faces it strips can no longer be reclaimed for the radio")
        startup = code_only((ROOT / "src/NetworkStartup.cpp").read_text(encoding="utf-8"))
        body = startup.split("void warmUpDriverOnceAfterBoot", 1)
        self.assertEqual(2, len(body), "the boot-time warm-up is gone from NetworkStartup")
        # The warm-up must leave the driver allocated: an eager init that released the
        # driver afterwards would move the refusal later instead of fixing it.
        self.assertIn("dropAssociation", body[1].split("\n}", 1)[0],
                      "the boot-time warm-up no longer releases only the association")
        self.assertNotIn("shutdownStation", body[1].split("\n}", 1)[0],
                         "the warm-up tears the driver down, so the next join re-pays it")
        # Paying the driver at boot must not leave the RF listening: an e-reader that
        # reads offline all day would otherwise pay radio current for a network it did not
        # ask for. esp_wifi_stop() is the primitive that drops the RF and keeps the
        # buffers, which is the whole reason the light-sleep path uses it too.
        warm = body[1].split("\n}", 1)[0]
        self.assertIn("esp_wifi_stop", warm,
                      "the warm-up leaves the modem started, so boot costs battery")
        # ... and parking has to tolerate being already parked: StandbyActivity skips
        # light sleep outright when park reports failure, so treating
        # ESP_ERR_WIFI_NOT_STARTED as a refusal would trade a radio fix for a dead
        # standby timer.
        park = startup.split("bool parkRadioForLightSleep()", 1)
        self.assertEqual(2, len(park), "the light-sleep park helper is gone")
        self.assertIn("ESP_ERR_WIFI_NOT_STARTED", park[1].split("\n}", 1)[0],
                      "park calls an already-stopped station a failure, which blocks "
                      "light sleep for a device whose radio was parked at boot")


if __name__ == "__main__":
    unittest.main(verbosity=2)

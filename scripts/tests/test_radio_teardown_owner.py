#!/usr/bin/env python3
"""One owner for radio teardown -- checked structurally, no device.

Why this exists: four public entry points used to spell out their own teardown, and
only ``releaseRadio()`` knew that the Plus compat layer aliases the cellular modem
onto ``WIFI_STA`` (``ports/metalio_plus/components/cpyos_ui/compat/WiFi.cpp``, where
``WIFI_OFF`` reaches ``plus_cellular_stop()``). ``shutdownStation()`` and
``powerDownRadio()`` therefore took the always-on data path down on a 4G unit, from
the exit of an app that had merely used the network (WeRead, PixelSwitch, AirPage).

That is the same failure class as the 0.8.0 Wi-Fi closure: one rule enforced at one
of N call sites. One instance is a bug; the class is structural, so this reads
``src/NetworkStartup.cpp`` and proves:

  * the cellular decision appears exactly once, inside the teardown owner;
  * the only other reader of ``plus_cellular_active()`` is ``radioInUse()``, which
    is a predicate, not a teardown (an allow-list, so a third site fails);
  * every teardown entry point routes through the owner, with its own level;
  * the owner keeps one sequence per level (so a level cannot be silently dropped).

The same checks run over deliberately broken sources in this file (positive
controls), because a matcher that never matches would otherwise pass everything.

    python3 scripts/tests/test_radio_teardown_owner.py
    python3 scripts/tests/test_radio_teardown_owner.py --mutate   # mutation run

Mutation instruction (also performed by ``--mutate``): on a *copy* of
``src/NetworkStartup.cpp``, delete the ``#if defined(CROSSPOINT_PLUS_PORT)`` block
from inside ``teardownRadio()`` (or add a second ``plus_cellular_active()`` check to
``powerDownRadio()``). This test must then fail. Never edit the pristine file: the
harness digests it and refuses to pass if it changed.
"""
import hashlib
import pathlib
import re
import shutil
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE = ROOT / "src/NetworkStartup.cpp"

ENTRY_POINTS = {
    "dropAssociation": "TeardownLevel::DropAssociation",
    "releaseRadio": "TeardownLevel::ReleaseAssociation",
    "powerDownRadio": "TeardownLevel::PowerDown",
    "shutdownStation": "TeardownLevel::ShutdownStation",
    "releaseRadioDeep": "TeardownLevel::DeepRelease",
}

# Functions allowed to mention plus_cellular_active(). radioInUse() answers "is the
# radio busy", not "may this teardown touch it".
CELLULAR_ALLOWED = {"teardownRadio", "radioInUse"}


class SourceError(Exception):
    pass


def strip_comments(text):
    """Comments explain the very calls these checks look for ("Arduino's
    WiFi.mode() persists the mode to NVS") and name the entry points on purpose
    ("// dropAssociation(): association only"). Scanning raw text would report the
    explanation as the offence -- the same trap the render-path flash guard
    documents."""
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def function_body(text, name):
    """Text between the braces of ``name``'s definition, or raise SourceError.

    Only a real definition counts: the name must be followed by a balanced argument
    list and then ``{``. A mention in a comment ("// dropAssociation(): ...") or a
    call site is skipped, which matters because the enum comments name the entry
    points on purpose.
    """
    for match in re.finditer(r"\b" + re.escape(name) + r"\s*\(", text):
        index = match.end() - 1  # at "("
        depth = 0
        while index < len(text):
            char = text[index]
            if char == "(":
                depth += 1
            elif char == ")":
                depth -= 1
                if depth == 0:
                    break
            index += 1
        else:
            raise SourceError("%s: unbalanced argument list" % name)
        tail = index + 1
        while tail < len(text) and text[tail] in " \t\r\n":
            tail += 1
        if tail >= len(text) or text[tail] != "{":
            continue  # a comment, a call or a declaration
        depth = 0
        for cursor in range(tail, len(text)):
            char = text[cursor]
            if char == "{":
                depth += 1
            elif char == "}":
                depth -= 1
                if depth == 0:
                    return text[tail + 1 : cursor]
        raise SourceError("%s body never closes" % name)
    raise SourceError("no definition of %s" % name)


def enclosing_functions(text, needle):
    """Every function whose body contains ``needle`` (by name, from ENTRY_POINTS ∪ owner)."""
    names = list(ENTRY_POINTS) + ["teardownRadio", "runTeardown", "teardownLevelName"]
    found = []
    for name in names:
        try:
            body = function_body(text, name)
        except SourceError:
            continue
        if needle in body:
            found.append(name)
    return sorted(found)


def violations(text):
    """Every way this source can lose the single-owner property. Empty list = pass."""
    problems = []
    text = strip_comments(text)

    for name, level in ENTRY_POINTS.items():
        try:
            body = function_body(text, name)
        except SourceError as exc:
            problems.append("%s: %s" % (name, exc))
            continue
        if ("teardownRadio(%s)" % level) not in body:
            problems.append("%s does not route through teardownRadio(%s)" % (name, level))
        if "plus_cellular_active" in body:
            problems.append("%s decides about the modem itself; the owner must" % name)
        # A level that still contains a driver call is a second sequence.
        for call in ("WiFi.mode(", "esp_wifi_deinit(", "WiFi.disconnect("):
            if call in body:
                problems.append("%s still runs %s inline" % (name, call))

    try:
        owner = function_body(text, "teardownRadio")
    except SourceError as exc:
        problems.append("teardownRadio: %s" % exc)
        owner = ""
    if owner:
        if "plus_cellular_active" not in owner:
            problems.append("teardownRadio does not make the cellular decision")
        if "#if defined(CROSSPOINT_PLUS_PORT)" not in owner:
            problems.append("the cellular decision is not compiled only for CROSSPOINT_PLUS_PORT")
        if "runTeardown(" not in owner:
            problems.append("teardownRadio does not run the level's sequence")
        if owner.count("plus_cellular_active") != 1:
            problems.append("teardownRadio decides about the modem %d times, want once"
                            % owner.count("plus_cellular_active"))

    carriers = enclosing_functions(text, "plus_cellular_active")
    if carriers:
        unexpected = [name for name in carriers if name not in CELLULAR_ALLOWED]
        if unexpected:
            problems.append("plus_cellular_active also appears in %s" % ", ".join(unexpected))

    if text.count("plus_cellular_active") != 2:
        # One in the owner (teardown decision) and one in radioInUse() (busy
        # predicate). A different count means a third site was born.
        problems.append("plus_cellular_active appears %d times in src/NetworkStartup.cpp, want 2"
                        % text.count("plus_cellular_active"))

    try:
        sequence = function_body(text, "runTeardown")
    except SourceError as exc:
        problems.append("runTeardown: %s" % exc)
        sequence = ""
    if sequence:
        for level in ENTRY_POINTS.values():
            if ("case %s:" % level) not in sequence:
                problems.append("runTeardown has no case for %s" % level)

    return problems


def check_source(text):
    return violations(text)


class RealSourceTest(unittest.TestCase):
    def setUp(self):
        self.text = SOURCE.read_text()

    def test_single_owner_holds(self):
        self.assertEqual([], check_source(self.text))

    def test_all_five_levels_are_used(self):
        self.assertEqual(
            {"DropAssociation", "ReleaseAssociation", "PowerDown", "ShutdownStation", "DeepRelease"},
            set(re.findall(r"TeardownLevel::(\w+)", self.text)),
        )

    def test_matcher_is_actually_matching(self):
        # Guard against a parser that silently finds nothing and reports success.
        self.assertGreater(len(self.text.splitlines()), 400)
        self.assertTrue(function_body(self.text, "teardownRadio"))
        self.assertIn("runTeardown", function_body(self.text, "teardownRadio"))


class PositiveControlTest(unittest.TestCase):
    """Each case is a way the owner property was (or would be) lost."""

    def setUp(self):
        self.text = SOURCE.read_text()

    def test_guard_duplicated_into_an_entry_point(self):
        # The pre-fix shape: releaseRadio() knew about the modem, the other levels
        # did not. Inject the guard into powerDownRadio().
        broken = self.text.replace(
            "void powerDownRadio() {\n#if !defined(SIMULATOR)\n",
            "void powerDownRadio() {\n#if !defined(SIMULATOR)\n"
            "  if (plus_cellular_active()) return;\n",
            1,
        )
        self.assertNotEqual(self.text, broken, "fixture did not apply")
        self.assertTrue(check_source(broken), "a duplicate cellular decision must be reported")

    def test_owner_without_the_guard(self):
        start = self.text.index("#if defined(CROSSPOINT_PLUS_PORT) && !defined(SIMULATOR)")
        end = self.text.index("#else", start)
        stripped = self.text[:start] + "#if 0\n" + self.text[end + len("#else"):]
        problems = check_source(stripped)
        self.assertTrue(problems, "an owner that never decides must be reported")
        self.assertTrue(any("CROSSPOINT_PLUS_PORT" in p or "cellular decision" in p for p in problems))

    def test_entry_point_bypassing_the_owner(self):
        broken = self.text.replace(
            "  teardownRadio(TeardownLevel::PowerDown);\n",
            "  WiFi.mode(WIFI_OFF);\n",
            1,
        )
        self.assertNotEqual(self.text, broken, "fixture did not apply")
        problems = check_source(broken)
        self.assertTrue(problems, "a teardown that bypasses the owner must be reported")
        self.assertTrue(any("does not route" in p for p in problems), problems)

    def test_level_dropped_from_the_sequence(self):
        broken = self.text.replace("    case TeardownLevel::PowerDown: {\n", "    case TeardownLevel::DeepRelease: {\n", 1)
        self.assertNotEqual(self.text, broken, "fixture did not apply")
        problems = check_source(broken)
        self.assertTrue(any("PowerDown" in p for p in problems), problems)


def run_mutations():
    """Apply each mutation to a copy, and require the checks to notice."""
    original = SOURCE.read_text()
    digest = hashlib.sha256(original.encode()).hexdigest()
    workdir = pathlib.Path(tempfile.mkdtemp(prefix="radio_teardown_mut_"))
    failures = 0
    try:
        def mutate(name, transform):
            nonlocal failures
            mutated_path = workdir / ("NetworkStartup_%s.cpp" % name)
            mutated = transform(original)
            if mutated == original:
                print("FAIL: mutation '%s' did not change the source" % name)
                failures += 1
                return
            mutated_path.write_text(mutated)
            problems = check_source(mutated)
            if problems:
                print("ok: mutation detected (%s): %s" % (name, "; ".join(problems[:2])))
            else:
                print("FAIL: mutation not detected (%s)" % name)
                failures += 1

        def drop_owner_guard(text):
            start = text.index("#if defined(CROSSPOINT_PLUS_PORT) && !defined(SIMULATOR)")
            end = text.index("#else", start)
            return text[:start] + "#if 0  // mutation\n" + text[end + len("#else"):]

        def duplicate_guard(text):
            return text.replace(
                "void powerDownRadio() {\n#if !defined(SIMULATOR)\n",
                "void powerDownRadio() {\n#if !defined(SIMULATOR)\n"
                "  if (plus_cellular_active()) return;\n",
                1,
            )

        def bypass_owner(text):
            return text.replace("  teardownRadio(TeardownLevel::PowerDown);\n", "  WiFi.mode(WIFI_OFF);\n", 1)

        mutate("owner-guard-removed", drop_owner_guard)
        mutate("guard-duplicated-into-entry-point", duplicate_guard)
        mutate("entry-point-bypasses-owner", bypass_owner)
    finally:
        shutil.rmtree(workdir, ignore_errors=True)

    if hashlib.sha256(SOURCE.read_text().encode()).hexdigest() != digest:
        print("FAIL: the pristine source changed during the mutation run")
        failures += 1
    return 1 if failures else 0


if __name__ == "__main__":
    if "--mutate" in sys.argv[1:]:
        sys.exit(run_mutations())
    unittest.main()
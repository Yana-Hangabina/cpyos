"""Gate: the JJWXC book fixture must be unreachable in an image a user runs.

``src/jjwxc/app/JjwxcMockBook.*`` fakes the server's chapter replies so a background
whole-book run can be proven on a bench. That is only safe while nothing outside a bench
build can select it: a fixture that answered a real book's requests would report chapters as
cached that were never downloaded, which is the exact failure shape this project has been
burned by before (silent success, wrong artefact).

Two properties are checked, over the real tree, and each has a synthetic violation that must
make this test fail -- because a scanner that has never reported anything is not evidence:

  1. every reference to ``jjwxc_mock::`` outside the fixture's own files (and its host test)
     sits inside a ``CROSSPOINT_SERIAL_BENCH`` conditional branch, so a release build contains
     neither the call nor the branch;
  2. the fixture's transport is selected only for the novel id it owns, and the fixture's
     offline bypass cannot be reached with a real row in the queue.

Run from the repository root::

    python3 -m unittest scripts.tests.test_mock_book_boundary -v
"""

import os
import re
import tempfile
import unittest

GUARD = "CROSSPOINT_SERIAL_BENCH"
MOCK_REF = re.compile(r"\bjjwxc_mock::")

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))

# The fixture itself, and the host test that exercises its pure rules: neither is a caller.
OWN_FILES = (
    os.path.join("src", "jjwxc", "app", "JjwxcMockBook.h"),
    os.path.join("src", "jjwxc", "app", "JjwxcMockBook.cpp"),
)
OWN_DIRS = (os.path.join("src", "jjwxc", "test"),)

SCAN_DIRS = (
    os.path.join("src", "jjwxc", "app"),
    os.path.join("src", "jjwxc", "protocol"),
    os.path.join("src", "activities"),
)
SCAN_FILES = (os.path.join("src", "main.cpp"), os.path.join("src", "NetworkStartup.cpp"))


def _strip_noise(text):
    """Drop line comments and string contents so a mention inside either is not a call site.

    Order matters: a URL in a string can contain ``//`` and stripping comments first would eat
    real code. Same trap as the fault-code scanner.
    """
    out = []
    for line in text.splitlines():
        kept = []
        i = 0
        in_string = False
        in_char = False
        while i < len(line):
            c = line[i]
            if in_string:
                if c == "\\":
                    i += 2
                    continue
                if c == '"':
                    in_string = False
                i += 1
                continue
            if in_char:
                if c == "\\":
                    i += 2
                    continue
                if c == "'":
                    in_char = False
                i += 1
                continue
            if c == '"':
                in_string = True
                i += 1
                continue
            if c == "'":
                in_char = True
                i += 1
                continue
            if c == "/" and i + 1 < len(line) and line[i + 1] == "/":
                break
            kept.append(c)
            i += 1
        out.append("".join(kept))
    return out


def guarded_lines(text):
    """Yield (line_number, stripped_line, guarded_by_bench) for each source line."""
    lines = _strip_noise(text)
    stack = []  # True where the branch is the bench side
    result = []
    for number, line in enumerate(lines, start=1):
        stripped = line.strip()
        if stripped.startswith("#"):
            directive = stripped[1:].strip()
            keyword = directive.split(" ", 1)[0].rstrip("(").strip()
            if keyword in ("if", "ifdef", "ifndef"):
                stack.append(GUARD in directive)
            elif keyword in ("else", "elif"):
                # The non-bench side of a guarded branch is unguarded, including the #else of a
                # nested condition whose parent was guarded. #elif only replaces the branch, so
                # it must not push another level (that would desynchronise every #endif).
                if not stack:
                    stack.append(False)
                elif keyword == "elif":
                    stack[-1] = GUARD in directive
                else:
                    stack[-1] = False
            elif keyword == "endif":
                if stack:
                    stack.pop()
        result.append((number, stripped, True in stack))
    return result


def find_unguarded_references(text):
    return [number for number, code, guarded in guarded_lines(text) if MOCK_REF.search(code) and not guarded]


def guarded_call_sites(root):
    """Every fixture call site the scan can see, with whether a guard covers it.

    Reported separately from the violation list so a test can assert the scan is not green
    because it found nothing.
    """
    total = 0
    for rel, path in iter_sources(root):
        if rel in OWN_FILES:
            continue
        if any(rel.startswith(d + os.sep) for d in OWN_DIRS):
            continue
        with open(path, encoding="utf-8", errors="replace") as handle:
            text = handle.read()
        if not MOCK_REF.search("\n".join(_strip_noise(text))):
            continue
        for _number, _code, _guarded in guarded_lines(text):
            if MOCK_REF.search(_code):
                total += 1
    return total


def iter_sources(root):
    for rel in SCAN_FILES:
        path = os.path.join(root, rel)
        if os.path.isfile(path):
            yield rel, path
    for rel_dir in SCAN_DIRS:
        base = os.path.join(root, rel_dir)
        for dirpath, _dirs, files in os.walk(base):
            for name in sorted(files):
                if not name.endswith((".cpp", ".h", ".hpp", ".cc")):
                    continue
                full = os.path.join(dirpath, name)
                rel = os.path.relpath(full, root)
                yield rel, full


def unguarded_call_sites(root):
    offenders = []
    for rel, path in iter_sources(root):
        if rel in OWN_FILES:
            continue
        if any(rel.startswith(d + os.sep) for d in OWN_DIRS):
            continue
        with open(path, encoding="utf-8", errors="replace") as handle:
            text = handle.read()
        if not MOCK_REF.search("\n".join(_strip_noise(text))):
            continue
        for number in find_unguarded_references(text):
            offenders.append("%s:%d" % (rel, number))
    return offenders


class MockBookBoundary(unittest.TestCase):
    def test_shipped_tree_has_no_unguarded_fixture_call(self):
        offenders = unguarded_call_sites(ROOT)
        self.assertEqual(
            [],
            offenders,
            "jjwxc_mock:: is reachable outside a %s branch at: %s" % (GUARD, ", ".join(offenders)),
        )

    def test_elif_does_not_desynchronise_the_stack(self):
        # A scanner that pushes a level on #elif reports every line after the matching #endif as
        # guarded, which turns the whole gate into a formality.
        text = (
            "#if defined(A)\nint a = 1;\n#elif CROSSPOINT_SERIAL_BENCH\nint b = jjwxc_mock::installed();\n"
            "#endif\nint c = jjwxc_mock::chapterCount();\n"
        )
        states = {n: guarded for n, _line, guarded in guarded_lines(text)}
        self.assertTrue(states[4], "the #elif bench branch read as unguarded")
        self.assertFalse(states[6], "code after #endif read as still guarded")

    def test_the_scan_is_not_green_because_it_found_nothing(self):
        # The bench command, the service's transport selection, its offline bypass and its log
        # line: if any of those disappears, the previous test turns green for the wrong reason.
        total = guarded_call_sites(ROOT)
        self.assertGreaterEqual(
            total,
            8,
            "only %d fixture call sites visible to the scan; a refactor or a renamed namespace "
            "silently disables this gate" % total,
        )

    def test_fixture_compiles_away_without_the_bench_build(self):
        path = os.path.join(ROOT, "src", "jjwxc", "app", "JjwxcMockBook.cpp")
        with open(path, encoding="utf-8") as handle:
            text = handle.read()
        self.assertIn("#ifndef " + GUARD, text, "the .cpp must default the macro off, not assume it")
        stripped = _strip_noise(text)
        opens = [i for i, line in enumerate(stripped) if line.strip().startswith("#if") and GUARD in line]
        closes = [i for i, line in enumerate(stripped) if line.strip().startswith("#endif")]
        self.assertTrue(opens, "no %s conditional in JjwxcMockBook.cpp" % GUARD)
        self.assertTrue(closes, "unbalanced preprocessor conditionals")
        # Every definition of the device-side API has to sit after the guard opened.
        for name in ("createBook", "transport()", "uninstall"):
            at = next((i for i, line in enumerate(stripped) if name in line and "(" in line), None)
            self.assertIsNotNone(at, "fixture API %r disappeared" % name)
            self.assertTrue(
                any(at > opener for opener in opens),
                "fixture API %r is defined outside the bench guard" % name,
            )

    def test_transport_is_selected_only_for_the_fixture_novel(self):
        path = os.path.join(ROOT, "src", "jjwxc", "app", "JjwxcCacheService.cpp")
        with open(path, encoding="utf-8") as handle:
            text = handle.read()
        self.assertIn(
            "jjwxc_mock::transport()",
            text,
            "the service no longer selects the fixture, so the bench command tests nothing",
        )
        # The assignment must be driven by a flag derived from owns(), never unconditional: an
        # unconditional selection would answer a real book with canned chapters.
        self.assertRegex(
            text,
            r"mockRun\s*=\s*[^;]*jjwxc_mock::owns\(",
            "the fixture transport is not gated on the novel id it owns",
        )
        # Comment counts are a network call; a fixture run must not make one.
        self.assertRegex(
            text,
            r"hooks\.comments\s*=\s*mockRun\s*\?",
            "a fixture run still asks the server for comment counts",
        )

    def test_offline_bypass_requires_the_fixture(self):
        path = os.path.join(ROOT, "src", "jjwxc", "app", "JjwxcCacheService.cpp")
        with open(path, encoding="utf-8") as handle:
            text = handle.read()
        self.assertRegex(
            text,
            r"if\s*\(!jjwxc_mock::installed\(\)\)\s*return false;",
            "offlineFixtureRun() no longer refuses when nothing is installed",
        )
        self.assertRegex(
            text,
            r"if\s*\(!jjwxc_mock::owns\(s\.items\[i\]\.novelId\)\)\s*return false;",
            "offlineFixtureRun() would skip the radio for a queue holding a real book",
        )
        # Skipping the radio is only half of it: the same decision has to skip the work that
        # assumes a link exists. getaddrinfo with no station this boot asserts inside lwIP on a
        # null tcpip semaphore, which is how this rule was found (measured, not predicted).
        self.assertRegex(
            text,
            r"const bool offline = offlineFixtureRun\(\);",
            "the offline decision is not bound to one value, so the radio and the link work "
            "can disagree",
        )
        self.assertRegex(
            text,
            r"const WifiOutcome wifi = offline \? WifiOutcome::Ready : ensureWifi\(s\);",
            "the radio decision no longer follows the offline flag",
        )
        self.assertRegex(
            text,
            r"if \(!offline\) \{\n    addrinfo hints\{\};",
            "the DNS warm-up runs again for a fixture run with no station to resolve with",
        )

    # --- the scanner itself must be able to fail ------------------------------------------

    def test_unguarded_call_is_reported(self):
        with tempfile.TemporaryDirectory() as tmp:
            for rel in (
                os.path.join("src", "jjwxc", "app"),
                os.path.join("src", "jjwxc", "protocol"),
                os.path.join("src", "jjwxc", "test"),
                os.path.join("src", "activities"),
            ):
                os.makedirs(os.path.join(tmp, rel))
            with open(os.path.join(tmp, "src", "activities", "bad.cpp"), "w", encoding="utf-8") as handle:
                handle.write(
                    "void f() {\n"
                    "  auto* t = jjwxc_mock::transport();\n"
                    "  (void)t;\n"
                    "}\n"
                )
            offenders = unguarded_call_sites(tmp)
            self.assertEqual([os.path.join("src", "activities", "bad.cpp") + ":2"], offenders, "a release-reachable call went unnoticed")

    def test_guarded_call_is_accepted(self):
        with tempfile.TemporaryDirectory() as tmp:
            for rel in (
                os.path.join("src", "jjwxc", "app"),
                os.path.join("src", "jjwxc", "protocol"),
                os.path.join("src", "jjwxc", "test"),
                os.path.join("src", "activities"),
            ):
                os.makedirs(os.path.join(tmp, rel))
            with open(os.path.join(tmp, "src", "activities", "good.cpp"), "w", encoding="utf-8") as handle:
                handle.write(
                    "#ifndef CROSSPOINT_SERIAL_BENCH\n"
                    "#define CROSSPOINT_SERIAL_BENCH 0\n"
                    "#endif\n"
                    "void f() {\n"
                    "#if CROSSPOINT_SERIAL_BENCH\n"
                    "  auto* t = jjwxc_mock::transport();\n"
                    "  (void)t;\n"
                    "#else\n"
                    "  auto* t = real_transport();\n"
                    "  (void)t;\n"
                    "#endif\n"
                    "}\n"
                )
            self.assertEqual([], unguarded_call_sites(tmp))

    def test_a_mention_in_a_comment_or_string_is_not_a_call(self):
        # Without this, the gate would be satisfiable only by avoiding the words -- and the
        # first real comment explaining the fixture would be reported as a violation.
        lines = _strip_noise(
            '// we call jjwxc_mock::transport() here\nprintf("jjwxc_mock::owns");\nint x = 1;\n'
        )
        self.assertEqual(["", "printf();", "int x = 1;"], lines)

    def test_else_branch_of_the_guard_is_unguarded(self):
        text = (
            "#if CROSSPOINT_SERIAL_BENCH\nint a = 1;\n#else\nint b = jjwxc_mock::chapterCount();\n#endif\n"
        )
        offenders = [n for n, line, guarded in guarded_lines(text) if MOCK_REF.search(line) and not guarded]
        self.assertEqual([4], offenders, "the #else side of the bench guard read as bench code")


if __name__ == "__main__":
    unittest.main(verbosity=2)

#!/usr/bin/python3
"""Gate: the TLS handshake stays bounded and is never attempted twice against a silent peer.

Why this exists. ``JjwxcHttpTransport`` measured a failing chapter as 78 s -> 130 s of
silence on app-cdn: one handshake spent the caller's whole 45 s read timeout, and then
``connect()`` retried with an explicit TLS 1.2 ClientHello because a *timeout* and a
*version mismatch* both looked like "the handshake failed". Two independent facts:

  * a handshake that is going to complete does so in a few seconds (6.6-7 s measured on
    a healthy host), so it gets its own, shorter budget than the body read;
  * a peer that never answered will not answer a second ClientHello either, so the
    TLS-1.2 retry is for protocol failures only.

The rule is invisible from the app side (the app sees one ``connect()``), and
freeink-sdk is a gitlink whose edits live in ``patches/freeink-sdk/96de1be-local.patch``
-- a re-generated patch that drops these lines would silently restore the doubling. Hence
a source gate over the real file.

Run: python3 scripts/tests/test_handshake_budget.py
"""
import os
import pathlib
import re
import unittest

ROOT = pathlib.Path(os.environ.get("CPYOS_GUARD_ROOT") or pathlib.Path(__file__).resolve().parents[2]).resolve()
SOURCE = ROOT / "freeink-sdk/libs/network/SecureNet/src/SecureClient.cpp"
HEADER = ROOT / "freeink-sdk/libs/network/SecureNet/include/SecureClient.h"


def strip_comments(text):
    """Remove // and /* */ comments before scanning.

    Order matters and it is the reverse of a preprocessor: strings first would hide a
    comment marker inside a format string, so comments go first, then the scanner looks
    at code only. A rule that a comment can satisfy is not a rule.
    """
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def budget_violations(source, header):
    code = strip_comments(source)
    head = strip_comments(header)
    problems = []
    match = re.search(r"kHandshakeBudgetMs\s*=\s*(\d+)\s*\*?\s*(\d*)\s*;", code)
    if not match:
        problems.append("no kHandshakeBudgetMs constant")
    else:
        value = int(match.group(1)) * (int(match.group(2)) if match.group(2) else 1)
        if value > 15000:
            problems.append(f"handshake budget {value} ms is not shorter than the body timeout")
    if "configuredMs < kHandshakeBudgetMs ? configuredMs : kHandshakeBudgetMs" not in code:
        problems.append("the handshake deadline does not take the smaller of the two")
    if "_handshakeTimedOut = true;" not in code:
        problems.append("the deadline branch does not record the timeout")
    if "_transport.setConnectionTimeout(configuredMs);" not in code:
        problems.append("the body does not get the caller's timeout back after the handshake")
    if "_handshakeTimedOut" not in head:
        problems.append("the header has no _handshakeTimedOut flag")
    retry = re.search(r"if \(_aborted \|\| !_tcpConnected(.*?)\) return 0;", code)
    if not retry or "_handshakeTimedOut" not in retry.group(1):
        problems.append("the TLS-1.2 retry still runs after a timed-out handshake")
    return problems


class HandshakeBudgetGate(unittest.TestCase):
    def test_real_sources_satisfy_the_rule(self):
        self.assertTrue(SOURCE.is_file(), f"missing {SOURCE}")
        problems = budget_violations(SOURCE.read_text(), HEADER.read_text())
        self.assertEqual(problems, [], "handshake budget rule violated: " + "; ".join(problems))

    def test_gate_rejects_a_missing_budget(self):
        broken = SOURCE.read_text().replace("constexpr uint32_t kHandshakeBudgetMs = 12000;", "")
        self.assertIn("no kHandshakeBudgetMs constant", budget_violations(broken, HEADER.read_text()))

    def test_gate_rejects_the_unretried_fix_missing(self):
        broken = SOURCE.read_text().replace("if (_aborted || !_tcpConnected || _handshakeTimedOut) return 0;",
                                            "if (_aborted || !_tcpConnected) return 0;")
        self.assertIn("the TLS-1.2 retry still runs after a timed-out handshake",
                      budget_violations(broken, HEADER.read_text()))

    def test_gate_rejects_a_comment_satisfying_the_rule(self):
        # The rule must hold in code, not in prose: a comment that mentions the constant
        # while the assignment is gone has to fail.
        text = SOURCE.read_text().replace("constexpr uint32_t kHandshakeBudgetMs = 12000;",
                                          "// constexpr uint32_t kHandshakeBudgetMs = 12000;")
        self.assertIn("no kHandshakeBudgetMs constant", budget_violations(text, HEADER.read_text()))


if __name__ == "__main__":
    unittest.main(verbosity=2)
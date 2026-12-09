#!/usr/bin/env python3
"""A finished font install must reach the screen before the slow activation runs.

Reported on e4plus: the wait card sat at "2.4 MB / 2.4 MB" with nothing happening,
while the pack had in fact been installed. The transfer was never the stuck part --
``pollWorker()`` called ``afterInstall()`` (which re-reads a 2.5 MB core face from SD
into PSRAM and rebuilds it at every UI point size) *on the UI task* and only then set
``state_ = State::LIST``, so the completion frame could not be drawn until activation
was over, and ``loop()``'s 1 Hz repaint was blocked inside the same call stack.

The ordering is therefore the fix, and this gate is what keeps it a fix: swap the two
statements back and this turns red. The Plus TLS port is covered here too because the
same session showed its ``esp_tls_conn_read() == 0`` (peer close) being reported as
"no data yet", which is what let a dead route burn the whole body deadline.
"""
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
ACTIVITY = ROOT / "src/activities/settings/FontExtrasActivity.cpp"
PLUS_TLS_PORT = ROOT / "ports/metalio_plus/components/cpyos_ui/SecureClient_port.cpp"


def download_branch(text: str) -> str:
    """Body of the ``if (job == Job::Download)`` branch inside pollWorker().

    The same literal also opens the worker's own job dispatch, so the search must
    start at pollWorker() -- anchoring on the first match describes the worker half
    and reports the ordering fix as missing.
    """
    worker = text.index("void FontExtrasActivity::pollWorker()")
    start = text.index("if (job == Job::Download)", worker)
    depth = 0
    for idx in range(start, len(text)):
        if text[idx] == "{":
            depth += 1
        elif text[idx] == "}":
            depth -= 1
            if depth == 0:
                return text[start:idx]
    raise AssertionError("unbalanced braces in pollWorker()")


class FontExtrasActivationOrder(unittest.TestCase):
    def test_files_exist(self):
        for path in (ACTIVITY, PLUS_TLS_PORT):
            self.assertTrue(path.is_file(), f"{path.relative_to(ROOT)} moved")

    def test_installed_state_is_published_before_activation(self):
        branch = download_branch(ACTIVITY.read_text(errors="replace"))
        activate = branch.find("afterInstall(jobPack_)")
        leave = branch.find("state_ = State::LIST")
        self.assertGreater(activate, -1, "afterInstall(jobPack_) call disappeared")
        self.assertGreater(leave, -1, "state_ = State::LIST disappeared: nothing leaves DOWNLOADING")
        self.assertLess(leave, activate,
                        "activation runs before the installed list is published, so a completed "
                        "download can only ever show a frozen progress card")
        self.assertIn("requestUpdateAndWait()", branch[:activate],
                      "no synchronous frame push between publishing the list and activation: "
                      "the installed state may never reach the panel before the UI blocks")
        self.assertIn("font_extras::loadInstalled(installed)", branch[:activate],
                      "the installed record must be read back before the list is shown")

    def test_activation_duration_is_readable(self):
        branch = download_branch(ACTIVITY.read_text(errors="replace"))
        self.assertIn("activation of", branch,
                      "activation has no elapsed-time log, so a slow install cannot be told apart "
                      "from a stuck download in a field report")

    def test_plus_reports_peer_close_as_closed(self):
        text = PLUS_TLS_PORT.read_text(errors="replace")
        calls = [m.start() for m in re.finditer(r"esp_tls_conn_read\(", text)]
        self.assertGreaterEqual(len(calls), 2, f"only {len(calls)} esp_tls_conn_read() sites: port moved")
        stale = re.compile(r"if\s*\(\s*n\s*<\s*0\s*\)\s*\n?\s*_connected\s*=\s*false\s*;\s*\n?\s*return\s+0\s*;")
        for match in stale.finditer(text):
            self.fail(f"{PLUS_TLS_PORT.relative_to(ROOT)}:{text[:match.start()].count(chr(10)) + 1} treats "
                      "esp_tls_conn_read()==0 as 'no data yet', which keeps connected() true and makes "
                      "readFixed() wait out the whole body deadline on a route that is already gone")


if __name__ == "__main__":
    unittest.main(verbosity=2)

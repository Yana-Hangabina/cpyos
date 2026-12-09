#!/usr/bin/env python3
"""The download engine and the route memory must have a caller.

What this proves, and why it exists: two agents shipped `src/network/RouteMemory.{h,cpp}`
and the netdl engine (`DownloadSession`, `SegmentedDownload`, `SegmentPlan`) with the call
sites explicitly out of their scope, and every module suite stayed green while the firmware
kept doing what it had always done -- one RAM string in `src/FontExtras.cpp`, re-discovering
the route on every boot, one TLS handshake per pack, one connection per 2.5 MB body. A
module nobody calls is green and worthless at the same time. This gate is the link between
the two halves, and it reads the wiring rather than the modules.

Assertions (each named so a failure says which link broke):

  ram-route-gone   `g_preferredMirror` and this file's private `mirrorList()` wrapper are
                   gone; route_memory owns the answer and CrossMuxEndpoints owns the list.
  load-on-worker   route_memory::load() runs in FontExtrasActivity::runWorker(), the task
                   that already does every SD write in the flow -- not startWorker(),
                   onEnter() or loop(), which are the UI/render stack.
  remembered-route buildGithubShortlist() is fed route_memory::route(), and the buffer
                   keeps route_memory's direct-GitHub token untranslated.
  note-success     both served-body sites (manifest, pack) report up, and the manifest one
                   is guarded so a Pages answer cannot be recorded as "direct GitHub won".
  note-failure     a failed pack download charges the remembered route.
  session-owned    a netdl::Session is constructed for the run, handed to the transfer, and
                   closed on every exit of the transfer region: cancel, ABORTED, success,
                   failed candidate. RAII would also close it at scope exit; the explicit
                   calls are what make "no socket survives a failed route" checkable.
  segmented        netdl::planTransfer()/currentCapability()/downloadSegmented() are reached
                   from this file, so the parallel path is not dead code.

Teeth: `test_unwired_shape_is_red` runs the same checks over the pre-wiring source shape and
requires each rule to fire, and `test_empty_file_is_red` over an empty one. A source scan
that silently matches nothing reports the same green as one that checked everything, so the
counters are floored too.

Run: python3 -m unittest scripts.tests.test_download_route_wiring
     python3 scripts/tests/test_download_route_wiring.py
Mutate a copy instead of the tree:
     CPYOS_FEXT_SOURCE=/tmp/mutant.cpp python3 scripts/tests/test_download_route_wiring.py
"""
import os
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
FONT_EXTRAS = pathlib.Path(os.environ.get("CPYOS_FEXT_SOURCE") or ROOT / "src/FontExtras.cpp")
ACTIVITY = pathlib.Path(os.environ.get("CPYOS_FEXT_ACTIVITY") or
                        ROOT / "src/activities/settings/FontExtrasActivity.cpp")

CLOSE = re.compile(r"session\.close\(\);")
EXIT = re.compile(r"\b(return false|break)\b")
LINE_COMMENT = re.compile(r"//[^\n]*")
BLOCK_COMMENT = re.compile(r"/\*.*?\*/", re.S)


def without_comments(text: str) -> str:
    """Prose is not wiring.

    This file explains itself with the names it removed (`g_preferredMirror`, the
    `mirrorList()` wrapper), so a scan that reads comments would report the deletion
    as still-present -- and the temptation when that happens is to reword the comment
    rather than fix the scan. Blank the comments out instead; the code is what is checked.
    """
    return LINE_COMMENT.sub("", BLOCK_COMMENT.sub("", text))


def body(text: str, signature: str, end: str | None = None) -> str:
    """The source of one function, from its signature to the closing brace at column 0."""
    start = text.index(signature)
    stop = text.index("\n}\n", start) + 3
    return text[start:stop] if end is None else text[start:text.index(end, start)]


def find(text: str, pattern: str) -> bool:
    return re.search(pattern, text) is not None


def check_font_extras(src: str) -> list[str]:
    """Every rule that lives in src/FontExtras.cpp, as a list of plain-language failures."""
    src = without_comments(src)
    bad: list[str] = []
    if "g_preferredMirror" in src:
        bad.append("ram-route-gone: g_preferredMirror still exists -- route_memory is not the owner")
    if re.search(r"\bmirrorList\s*\(", src):
        bad.append("ram-route-gone: the private mirrorList() wrapper is still a second spelling "
                   "of where the mirror list lives")
    if "network/RouteMemory.h" not in src:
        bad.append("route_memory is not included, so nothing below can compile -- the header "
                   "was wired into the build but not into this file")
    if "network/SegmentedDownload.h" not in src or "network/DownloadSession.h" not in src:
        bad.append("segmented: the engine headers are not included from this file")

    override = body(src, "void setManifestUrlOverride(")
    if "route_memory::clear()" not in override:
        bad.append("note-failure: setManifestUrlOverride() does not drop the remembered route, "
                   "so an override keeps downloading through the old network's answer")

    if "route_memory::noteSuccess(" not in src:
        bad.append("note-success: nothing ever reports a working route, so the record never lands")
    elif src.count("route_memory::noteSuccess(") < 2:
        bad.append(f"note-success: expected the manifest site and the pack site to report, found "
                   f"{src.count('route_memory::noteSuccess(')}")

    if not find(src, r"route_memory\s*::\s*route\s*\("):
        bad.append("remembered-route: route_memory::route() is never read, so every run re-probes")
    shortlist = src[src.index("buildGithubShortlist("):] if "buildGithubShortlist(" in src else ""
    shortlist = shortlist[:shortlist.index(";")]
    if not find(shortlist, r"\bremembered\b"):
        bad.append("remembered-route: buildGithubShortlist() is not fed the remembered route -- "
                   "and it must receive route_memory's token untranslated")

    if "downloadAndInstall(" not in src:
        bad.append("downloadAndInstall() is gone; the rest of these checks have nothing to read")
        return bad
    install = body(src, "bool downloadAndInstall(")

    if "route_memory::noteFailure(" not in install:
        bad.append("note-failure: a failed pack download never charges the remembered route, "
                   "so a dead mirror stays preferred forever")
    else:
        tail = install[install.index("route_memory::noteFailure("):]
        if "下载失败" not in tail[:400]:
            bad.append("note-failure: noteFailure() is not on the failed-download path")

    if not find(install, r"netdl\s*::\s*Session\s+session\s*\("):
        bad.append("session-owned: no caller-owned netdl::Session, so each attempt builds its own "
                   "client and the run pays a handshake per connection")
        return bad
    if "&session" not in install:
        bad.append("session-owned: the Session is constructed but never handed to the transfer "
                   "-- a session nobody fetches over is the same bug with a name")
    for call in ("netdl::currentCapability(", "netdl::planTransfer(", "netdl::downloadSegmented("):
        if call not in install:
            bad.append(f"segmented: {call[:-1]} is not reached from downloadAndInstall(), so the "
                       "engine stays a module nobody calls")
    if "options.cancelFlag" not in install or "runRequest.cancelFlag" not in install:
        bad.append("session-owned: the caller's cancelFlag is not threaded into the request and "
                   "the segmented options, so Cancel only lands between requests")

    region = install[install.index("netdl::Session session("):install.index("if (!downloaded)")]
    lines = [line for line in region.splitlines() if line.strip()]
    closes = len(CLOSE.findall(region))
    if closes < 4:
        bad.append(f"session-owned: only {closes} session.close() calls in the transfer region; "
                   "cancel, ABORTED, success and a failed candidate each need one")
    for idx, line in enumerate(lines):
        if not EXIT.search(line):
            continue
        window = "\n".join(lines[max(0, idx - 8):idx + 1])
        if not CLOSE.search(window):
            bad.append("session-owned: an exit path leaves the run without closing the socket: "
                       + line.strip())

    # A Pages manifest is not evidence about GitHub, and route_memory turns the empty
    # prefix it yields into "direct GitHub won" -- the shortlist's slowest first entry.
    manifest = body(src, "bool fetchManifest(")
    if "noteSuccess" in manifest and "isGithubHosted" not in manifest:
        bad.append("note-success: the manifest site records a route without asking whether the "
                   "answer is evidence about GitHub; a Pages fetch becomes 'direct won'")

    # Floors: an edited-away HttpDownloader call, or a renamed function, must not read clean.
    if install.count("HttpDownloader::downloadToFile(") < 1:
        bad.append("session-owned: no downloadToFile() call survives in downloadAndInstall()")
    if "route_memory::" not in src and "netdl::" not in src:
        bad.append("nothing in this file references either module -- the wiring is absent")
    return bad


def check_activity(src: str) -> list[str]:
    src = without_comments(src)
    bad: list[str] = []
    if "network/RouteMemory.h" not in src:
        bad.append("load-on-worker: the activity does not include network/RouteMemory.h")
    if "route_memory::load()" not in src:
        bad.append("load-on-worker: route_memory::load() is never called, so the first read of "
                   "the record happens wherever route() happens to be asked from")
        return bad
    worker = body(src, "void FontExtrasActivity::runWorker()")
    if "route_memory::load()" not in worker:
        bad.append("load-on-worker: route_memory::load() is not in runWorker() -- it reads the "
                   "card, so it belongs on the download task and not on the UI/render stack")
    for other in ("bool FontExtrasActivity::startWorker(", "void FontExtrasActivity::onEnter(",
                  "void FontExtrasActivity::pollWorker("):
        if "route_memory::load()" in body(src, other):
            bad.append(f"load-on-worker: route_memory::load() moved into {other.split('(')[0].split()[-1]},"
                       " which runs on the render/UI stack")
    # The list-published -> requestUpdateAndWait() -> afterInstall() ordering is already
    # owned by test_font_extras_activation_order.py; a second copy here would be a second
    # owner free to drift from the first.
    return bad


class DownloadRouteWiring(unittest.TestCase):
    def setUp(self):
        self.assertTrue(FONT_EXTRAS.is_file(), f"{FONT_EXTRAS} moved")
        self.assertTrue(ACTIVITY.is_file(), f"{ACTIVITY} moved")
        self.source = FONT_EXTRAS.read_text(encoding="utf-8", errors="replace")
        self.activity = ACTIVITY.read_text(encoding="utf-8", errors="replace")

    def test_shipped_wiring(self):
        self.assertEqual([], check_font_extras(self.source))
        self.assertEqual([], check_activity(self.activity))

    def test_unwired_shape_is_red(self):
        """The pre-wiring source: a RAM string, no session, no engine, no memory."""
        unwired = """
std::string g_preferredMirror;
const char* const* mirrorList(size_t& count) { return nullptr; }
void setManifestUrlOverride(const char* url) { g_preferredMirror.clear(); }
bool fetchManifest() { g_preferredMirror = download_routes::mirrorPrefixForUrl(u, m, c); return true; }
bool downloadAndInstall(const Pack& pack) {
  size_t mirrorCount = 0;
  const char* const* mirrors = mirrorList(mirrorCount);
  auto candidates = download_routes::buildGithubShortlist(pack.url, g_preferredMirror, mirrors, mirrorCount, 3, 1);
  bool downloaded = false;
  for (const auto& candidate : candidates) {
    const auto result = HttpDownloader::downloadToFile(candidate.url, temp, progress, cancelFlag, "", "", {},
                                                       false, 30000, HttpDownloader::Staging::CallerOwned);
    if (result == HttpDownloader::OK) {
      g_preferredMirror = download_routes::mirrorPrefixForUrl(candidate.url, mirrors, mirrorCount);
      downloaded = true;
      break;
    }
    if (result == HttpDownloader::ABORTED) { return false; }
  }
  if (!downloaded) { return false; }
  return true;
}
"""
        failures = check_font_extras(unwired)
        joined = "\n".join(failures)
        for rule in ("ram-route-gone", "note-success", "note-failure", "remembered-route", "segmented"):
            self.assertIn(rule, joined, f"the {rule} check did not fire on an unwired tree")

    def test_missing_session_close_is_red(self):
        """Delete exactly the success-path close() and the gate must name that exit."""
        mutated = self.source.replace(
            "      session.close();\n      downloaded = true;\n      break;",
            "      downloaded = true;\n      break;", 1)
        self.assertNotEqual(self.source, mutated, "the success-path close() was not where this thinks it is")
        self.assertTrue(any("session-owned" in f for f in check_font_extras(mutated)))

    def test_empty_file_is_red(self):
        with self.assertRaises(ValueError):
            check_font_extras("")


if __name__ == "__main__":
    unittest.main(verbosity=2)

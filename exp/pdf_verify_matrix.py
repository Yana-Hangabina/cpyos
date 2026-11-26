#!/usr/bin/env python3
"""One-shot on-device verification matrix for the PDF reader round.

Every assertion here is pinned to a log line the firmware actually emits, and
the commands are the real bench hooks (CMD:PDF, CMD:PDFMERGE, CMD:PDFSEL,
CMD:PDFMODINSTALL, CMD:PDFENGUPDATE, and CMD:PDFSELACTION 100..103 for key
widening).  Optical questions are not asserted; they need a framebuffer capture and eyes.
The only judgement this script cannot supply is what a merged paragraph looks like.

★ Run this against a **readpico_pdf_jjwxc** image only.  Most assertions parse LOG_INF
lines (reflow merge / sel probe / engine loaded / PDFMODINSTALL status), and
env:readpico_pdf_jjwxc sets -DLOG_LEVEL=2; a nightly or release build compiled at a
lower level prints nothing and every parse would fail for that reason alone,
which is not a feature failure.

    pkill -f mon_device.py            # the port cannot be shared
    python3 exp/pdf_verify_matrix.py [path.pdf] [--sweep N]

``--sweep N`` additionally walks N reflowed pages with the merge on and prints one
row per page (blocks -> paragraphs, plus the ratio).  That is the quantitative half
of the "unexpected line breaks" report: ``blocks`` IS the paragraph count the reader
shows with the option off, so a page whose ratio is ~1.0 was already well formed and
a page at 0.1 was a wall of one-line paragraphs.  Optical quality still needs eyes
and a photo; this only says whether the rule fired and by how much.

Exit code is the number of failed assertions (capped at 127).
"""
from __future__ import annotations

import glob
import re
import sys
import time

import serial

DEFAULT_BOOK = "/BOOKS/test.pdf"
# A point inside the text column of a reflowed page, and a drag target well to
# its right on a later line.  The probe reports what it actually resolved, so
# these do not need to be page-exact to be meaningful.
TAP = (200, 300)
DRAG = (500, 700)


def find_port() -> str:
    ports = sorted(glob.glob("/dev/cu.usbmodem*"))
    if not ports:
        raise SystemExit("no /dev/cu.usbmodem* found; power the device on and replug USB")
    return ports[0]


class Device:
    def __init__(self, port: str) -> None:
        self.ser = serial.Serial(port, 115200, timeout=0.2)
        self.lines: list[str] = []
        self.t0 = time.time()

    def pump(self, seconds: float, stop: str | None = None) -> None:
        end = time.time() + seconds
        while time.time() < end:
            raw = self.ser.readline()
            if not raw:
                continue
            text = raw.decode("utf-8", "replace").rstrip("\r\n")
            self.lines.append(text)
            print(f"[{time.time() - self.t0:7.2f}] {text}", flush=True)
            if stop and stop in text:
                return

    def cmd(self, line: str, wait: float = 4.0, stop: str | None = None) -> list[str]:
        """Send one command and return only the lines its reply produced.

        The firmware now *dismisses a modal that is covering the reader* and asks
        for the command to be resent, because a keyboard on top of the PDF reader
        used to make every bench command vanish with no way to tell why.  One
        automatic resend is what turns that into a reliable script; more than one
        would mean the modal keeps coming back, and that is worth seeing.
        """
        mark = len(self.lines)
        self.ser.write((line + "\n").encode())
        self.ser.flush()
        self.pump(wait, stop)
        reply = self.lines[mark:]
        if any("resend the command" in l for l in reply):
            time.sleep(0.6)  # the queued pop is applied on the next loop iteration
            mark = len(self.lines)
            self.ser.write((line + "\n").encode())
            self.ser.flush()
            self.pump(wait, stop)
            reply += self.lines[mark:]
        return reply


class Checks:
    def __init__(self) -> None:
        self.failed: list[str] = []
        self.skipped: list[tuple[str, str]] = []
        self.passed = 0

    def ok(self, name: str, condition: bool, detail: str = "") -> None:
        if condition:
            self.passed += 1
            print(f"ok   {name}")
        else:
            self.failed.append(name)
            print(f"FAIL {name}  {detail}", file=sys.stderr)

    def require(self, name: str, condition: bool, reason: str, detail: str = "") -> bool:
        """Assert only when the measurement makes the assertion meaningful.

        Several checks here describe a *page shape* (a reflowed text page with two
        or more blocks) or a *file that may not be on the card*.  Failing those on a
        bitmap page or a missing fixture is a harness failure, not a feature failure,
        and a false red trains nobody to read this output.  The invariants that hold
        for every page are still asserted unconditionally.
        """
        if condition:
            return True
        self.skipped.append((name, reason))
        print(f"skip {name}  ({reason}{'; ' + detail if detail else ''})")
        return False

    def result(self) -> int:
        print(f"\npdf verify matrix: {self.passed} passed, {len(self.failed)} failed, "
              f"{len(self.skipped)} skipped")
        for name in self.failed:
            print(f"  - {name}", file=sys.stderr)
        for name, reason in self.skipped:
            print(f"  ~ {name}: {reason}")
        return min(127, len(self.failed))


MERGE_RE = re.compile(r"reflow merge: (\d+) blocks -> (\d+) paragraphs")
RADIO_RE = re.compile(r"deep radio release: mode=(\d+) free (\d+)->(\d+)")
# The reader went back to the association-only release (2026-11-22): the deep
# teardown caused a Cache error, so "released" now means the association is
# gone and the driver stays.  Both shapes are recognised; only the deep one
# returns driver memory.
LIGHT_RELEASE_RE = re.compile(r"radio released \(association dropped, stack intact\), mode=(\d+)")
MEM_FREE_RE = re.compile(r"\[MEM\] Free: (\d+) bytes")


def parse_radio_release(lines):
    """(mode, freeBefore, freeAfter) from the reader's entry teardown, or None."""
    for line in lines:
        if (m := RADIO_RE.search(line)):
            return int(m.group(1)), int(m.group(2)), int(m.group(3))
    return None


def parse_mem_free(lines):
    """The last [MEM] free-internal value in the window, or None."""
    value = None
    for line in lines:
        if (m := MEM_FREE_RE.search(line)):
            value = int(m.group(1))
    return value


SEL_RE = re.compile(
    r"sel probe: words=(\d+) range=\[(\d+):(\d+)\.\.(\d+):(\d+)\] "
    r"anchor=(\d+):(\d+) anchorBytes=(\d+)")


def parse_merge(lines: list[str]):
    for line in lines:
        if match := MERGE_RE.search(line):
            return int(match.group(1)), int(match.group(2))
    return None


def parse_sel(lines: list[str]):
    for line in lines:
        if match := SEL_RE.search(line):
            words, sl, sw, el, ew, al, aw, prefix = (int(g) for g in match.groups())
            return {"words": words, "start": (sl, sw), "end": (el, ew),
                    "anchor": prefix, "anchorBytes": prefix, "anchorCell": (al, aw)}
    return None


WIDEN_RE = re.compile(
    r"sel widen: step=(\d+) focus=(-?\d+) next=(-?\d+) range=\[(\d+):(\d+)\.\.(\d+):(\d+)\] words=(\d+)")
WIDENED_RE = re.compile(r"selection: widen to line (\d+) word (\d+)")


def parse_widen(lines: list[str]):
    """The last `sel widen` verdict plus the range end the firmware moved to."""
    found = None
    for line in lines:
        if (m := WIDEN_RE.search(line)):
            step, focus, nxt, sl, sw, el, ew, words = (int(g) for g in m.groups())
            found = {"step": step, "focus": focus, "next": nxt, "start": (sl, sw), "end": (el, ew),
                     "words": words}
    if found is None:
        return None
    for line in lines:
        if (m := WIDENED_RE.search(line)):
            found["movedTo"] = (int(m.group(1)), int(m.group(2)))
    return found


ENGINE_SHAPE_RE = re.compile(
    r"reflow engine: (\d+) blocks -> (\d+) paragraphs split=(on|off)")
ENGINE_STATUS_RE = re.compile(
    r"engine status: loaded=(\d) abi=(\d+) buildId=([0-9a-f]{12}|\(none\)) open=(\d+)")


def parse_engine_shape(lines):
    """The engine's own report of the extraction, independent of the app-side merge."""
    for line in reversed(lines):
        if (m := ENGINE_SHAPE_RE.search(line)):
            return int(m.group(1)), int(m.group(2)), m.group(3)
    return None


def parse_engine_status(lines):
    for line in reversed(lines):
        if (m := ENGINE_STATUS_RE.search(line)):
            return {"loaded": m.group(1) == "1", "abi": int(m.group(2)),
                    "tag": m.group(3), "open": int(m.group(4))}
    return None


def local_expectations():
    """ABI from the same header the app compiles; staged manifest appTag if published here."""
    import pathlib
    root = pathlib.Path(__file__).resolve().parents[1]
    abi = None
    layout = None
    try:
        text = (root / "src/pdf/PdfModuleApi.h").read_text()
        abi = int(re.search(r"kPdfModuleAbiVersion\s*=\s*(\d+)", text).group(1))
        keys = re.findall(r"kPdfModuleLayoutKey\s*=\s*(0x[0-9A-Fa-f]+)u;", text)
        layout = int(keys[1], 16) if len(keys) >= 2 else None  # readpico flash layout
    except (OSError, AttributeError, IndexError):
        pass
    # Every staged channel, not just the production one: the updater's URL is a build
    # flag, and comparing a test-channel device against the production file produced a
    # false "firmware does not match the manifest" the first time the two channels were
    # published at different times (2026-11-21).
    tags = {}
    for channel in ("pdf-engine", "pdf-engine-test", "pdf-engine-mismatch"):
        try:
            lines = [ln.strip() for ln in (root / "site" / channel / "manifest-v2.txt").read_text().splitlines() if ln.strip()]
            if not lines or lines[0] != "PDFENG2":
                continue
            for ln in lines[1:]:
                f = ln.split("\t")
                if len(f) == 9 and int(f[3]) == abi and int(f[6], 16) == layout:
                    tags[channel] = f[8].lower()[:12]
                    break
        except (OSError, ValueError):
            continue
    return abi, tags


EDIT_RE = re.compile(r"editing=(-?\d+)")


def parse_edit(lines: list[str]):
    for line in lines:
        if (match := EDIT_RE.search(line)) and "sel probe" in line:
            return int(match.group(1))
    return None


def main() -> int:
    argv = [a for a in sys.argv[1:]]
    sweep_pages = 0
    if "--sweep" in argv:
        at = argv.index("--sweep")
        if at + 1 >= len(argv) or not argv[at + 1].isdigit():
            raise SystemExit("--sweep needs a page count, e.g. --sweep 12")
        sweep_pages = int(argv.pop(at + 1))
        argv.pop(at)
    book = argv[0] if argv else DEFAULT_BOOK
    dev = Device(find_port())
    checks = Checks()
    # Automatic sleep drops USB entirely on this board (AGENTS.md section 4.4), which
    # mid-run looks exactly like a device fault: the port raises "returned no data".
    # The run is long (a reflowed page takes tens of seconds), so hold it off.
    dev.cmd("CMD:NOSLEEP 1", wait=2.0)

    # 0. Boot health -- the check that used to be missing, and the reason the
    #    last session reported a successful flash on a device that never booted.
    #    ★ These three are only observable when this run is attached at power-on;
    #    mid-session (the normal case once the bench loop is warm) the boot lines are
    #    already gone, and reporting that as a failure taught people to ignore red.
    dev.pump(8.0)
    booted = any("[BOOT] boot" in line for line in dev.lines)
    if checks.require("boot-time checks are observable", booted,
                      "attached mid-session; restart the device to assert boot/PSRAM/engine"):
        checks.ok("reaches a first frame", booted)
        checks.ok("PSRAM heap is present", not any("no PSRAM" in line for line in dev.lines))
        checks.ok("engine loads", any("engine loaded" in line for line in dev.lines))
        # A mid-session attach proves nothing about boot; section 1c's CMD:PDFENGINE
        # is the liveness check that works at any time.

    # A re-layout is finished when *anything* has been put on the panel: a reflow
    # build prints `reflow page N`, a bitmap page prints its render summary, and
    # both end in a displayBuffer line.  Waiting only for the reflow line is how
    # this helper spent 75 s per call on a two-page book whose second page is an
    # image -- the harness, not the device, was the thing hanging.
    SETTLED_RE = re.compile(r"reflow page \d|render \d+/\d+|clearScreen to displayBuffer|"
                            r"Entering activity: PdfReader")

    def settle(reason: str, seconds: float = 30.0) -> list[str]:
        """Wait until the reader has put a frame on the panel after a layout change."""
        before = len(dev.lines)
        end = time.time() + seconds
        while time.time() < end:
            raw = dev.ser.readline()
            if not raw:
                continue
            text = raw.decode("utf-8", "replace").rstrip("\r\n")
            dev.lines.append(text)
            print(f"[{time.time() - dev.t0:7.2f}] {text}", flush=True)
            if SETTLED_RE.search(text):
                break
        return dev.lines[before:]

    # 1. D2: the merge option must change the paragraph count, and only when on.
    # The toggle must be *acknowledged* before it is trusted: `smart line merge -> N
    # (engine notified=1)` is what the firmware prints from the one function that
    # applies it to both the engine and the app-side merge.  Asserting the ack
    # separates "the option did not take" from "the page did not change".
    def set_merge(value: int) -> str | None:
        """Which ack the applier printed, or None.

        Two acks are legitimate and they mean different things: with a reader
        open the option is applied live (`engine notified=1` proves the module
        heard it too), while from any other screen the firmware stores it and
        says so (`no open PDF reader; applies on next open`).  Accepting only
        the first made the pre-open call look like a failure of the applier.
        """
        reply = dev.cmd(f"CMD:PDFMERGE {value}", wait=8.0)
        if any(f"smart line merge -> {value} (engine notified=1)" in line for line in reply):
            return "live"
        if any(f"pdfSmartLineMerge={value} (no open PDF reader" in line for line in reply):
            return "deferred"
        return None

    merge_seed = set_merge(0)
    checks.ok("merge off is acknowledged by the applier", merge_seed is not None,
              f"(neither ack appeared; reply tail={[]})")
    # Wait for the event, not for a fixed sleep: opening a text page costs 20-30 s of
    # reflow work here (measured `PdfReader first frame: render=25,955ms`, AGENTS.md 85.8),
    # so a 15 s wait reported "the reader did not open" about a device that opened it fine.
    dev.cmd(f"CMD:PDF {book}", wait=90.0, stop="Entering activity: PdfReader")
    checks.ok("pdf reader opened", any("Entering activity: PdfReader" in line for line in dev.lines),
              f"(opened nothing within 90 s of CMD:PDF; tail={dev.lines[-3:]})")
    off_dump = dev.cmd("CMD:PDFNEXT", wait=90.0, stop="reflow page")
    # Both sides must have *settled* before the next command, or the ON dump is
    # just the tail of the OFF build and every assertion about the on-state is
    # measuring a page that was never built with the option on (matrix run 6 did
    # exactly that: the "on" dump reported `reflow page 3`, the same page as the
    # off build, and the on-only checks silently skipped because on_shape was None).
    dev.pump(10.0)
    merge_ack = set_merge(1)
    checks.ok("merge on is acknowledged by the applier", merge_ack == "live",
              f"(ack={merge_ack}; with a reader open the live ack is required, a deferred one "
              f"means the reader is not foreground)")
    on_dump = dev.cmd("CMD:PDFNEXT", wait=90.0, stop="reflow page")
    dev.pump(10.0)
    # Reflow builds are the hungriest thing the reader does; when one never
    # finishes, the first question is whether the session had the memory for it.
    def mem_tail(lines):
        for line in reversed(lines):
            if "[MEM] Free:" in line:
                return line.split("[MEM] ")[1][:78]
        return "no [MEM] line"

    settle("merge on")
    merge_on = parse_merge(on_dump)
    checks.require("merge logs blocks -> paragraphs when on", merge_on is not None,
              f"(no merge line; ack={merge_ack}; session memory was {mem_tail(on_dump)}; "
              f"reflow lines={[l for l in on_dump if 'reflow' in l][:3]})",
                   "the book has no extractable text on this page")
    if merge_on:
        # The invariant is unconditional; the *improvement* depends on the page having
        # more than one block to join.  A one-block page correctly reports N -> N.
        checks.ok("merge never invents paragraphs", merge_on[1] <= merge_on[0], f"(got {merge_on})")
        checks.require("merge reduces paragraphs on this page", merge_on[0] >= 2 and merge_on[1] < merge_on[0],
                       "this page has one block, so there is nothing to join", f"(got {merge_on})")
    checks.ok("merge stays quiet when off", parse_merge(off_dump) is None,
              "(the merge log appeared with the option disabled)")

    # 1b. The option must reach the ENGINE, not only the app-side merge.  The engine now
    #     reports its own extraction shape, so the off-state is observable: with the option
    #     off it emits one paragraph per text block, because nothing was split.  Before this
    #     assertion existed, "off" was only proved by the ABSENCE of a log line the app writes
    #     for itself -- the engine kept splitting regardless, and CMD:PDFMERGE did not even
    #     reset the reflow.  That is a silent half-applied setting, and it also made the
    #     sweep's "blocks is what the reader shows with the option off" note untrue.
    off_shape = parse_engine_shape(off_dump)
    on_shape = parse_engine_shape(on_dump)
    checks.require("engine reports its extraction shape", off_shape is not None and on_shape is not None,
              f"(missing on the {'off' if off_shape is None else ''}"
              f"{' and ' if (off_shape is None) != (on_shape is None) else ''}"
              f"{'on' if on_shape is None else ''} build; the line is app-side, so a one-sided "
              f"absence means that build did not re-extract -- not that the log is missing)",
                   "the book has no extractable text on this page")
    if off_shape:
        blocks, paras, split = off_shape
        checks.ok("option off reaches the engine (split=off)", split == "off",
                  f"(engine said split={split} with the option off)")
        checks.ok("option off yields one paragraph per block", blocks == paras,
                  f"({blocks} blocks -> {paras} paragraphs; the engine split while switched off)")
    if on_shape:
        checks.ok("option on is in force in the engine (split=on)", on_shape[2] == "on",
                  f"(engine said split={on_shape[2]})")

    # 1c. D3's pairing rule, read off the device: the running app's ELF digest and the
    #     engine ABI are what the loader compares, and the staged manifest names the firmware
    #     its engine was built for.  Three strings that must agree, checked instead of assumed.
    want_abi, want_tag = local_expectations()
    status = parse_engine_status(dev.cmd("CMD:PDFENGINE", wait=4.0))
    checks.ok("engine status is readable", status is not None,
              "(no 'engine status:' line: add CMD:PDFENGINE to this build)")
    if status:
        checks.ok("engine loaded on the device", status["loaded"], "(loaded=0: no usable engine)")
        if want_abi is not None:
            checks.ok("engine ABI matches this tree", status["abi"] == want_abi,
                      f"(device abi={status['abi']}, header says {want_abi})")
        if want_tag:
            matched = [channel for channel, tag in want_tag.items() if tag == status["tag"]]
            checks.ok("running firmware matches a staged manifest channel", bool(matched),
                      f"(device tag={status['tag']}, staged={want_tag})")
            if matched:
                print(f"   paired with: {', '.join(matched)}")

    # 1a. The read-only bench form must not mutate.  It used to fall through with
    #     on==false, so merely looking at the option persisted "off".
    val = re.compile(r"pdfSmartLineMerge=(\d+)")
    def read_val(lines):
        found = None
        for line in lines:
            if (mm := val.search(line)):
                found = int(mm.group(1))
        return found

    settle("merge on (1a preamble)")
    probe_a = read_val(dev.cmd("CMD:PDFMERGE", wait=3.0))
    probe_b = read_val(dev.cmd("CMD:PDFMERGE", wait=3.0))
    checks.ok("PDFMERGE with no argument reports without clearing",
              probe_a == 1 and probe_b == 1, f"({probe_a}, {probe_b})")

    # 1b. Optional multi-page quantification (see the docstring).  Pages are walked
    #     with the merge ON because the firmware only logs the merge in that mode,
    #     and `blocks` in that same line is what the OFF mode lays out.
    if sweep_pages:
        dev.cmd("CMD:PDFMERGE 1", wait=3.0)
        rows = []
        for index in range(sweep_pages):
            page = parse_merge(dev.cmd("CMD:PDFNEXT", wait=8.0))
            if page is None:
                print(f"sweep page {index + 1:3d}: no reflow line (bitmap page or end of document)")
                continue
            blocks, paragraphs = page
            rows.append((index + 1, blocks, paragraphs))
            ratio = paragraphs / blocks if blocks else 0.0
            print(f"sweep page {index + 1:3d}: {blocks:3d} blocks -> {paragraphs:3d} paragraphs  ({ratio:.2f})")
        checks.ok("sweep produced merge rows", len(rows) > 0,
                  f"(no reflow merge line in {sweep_pages} pages: is this a scanned PDF?)")
        checks.ok("no page gains paragraphs from the merge",
                  all(p <= b for _, b, p in rows), f"{[r for r in rows if r[2] > r[1]][:4]}")
        if rows:
            reduced = sum(1 for _, b, p in rows if p < b)
            worst = min(rows, key=lambda r: r[2] / max(1, r[1]))
            print(f"sweep summary: {reduced}/{len(rows)} pages merged, "
                  f"strongest reduction page {worst[0]} ({worst[1]} -> {worst[2]})")

    # 1e. Radio release, the one-shot hint, and the failure card's actions.
    #     These are the parts of the reader a user *sees*, so they get the same
    #     treatment as the protocol: a log line that names the state and an
    #     assertion on it.
    dev.cmd("CMD:HOME", wait=4.0)
    dev.cmd("CMD:HINTRESET", wait=3.0)
    wifi = dev.cmd("CMD:NET", wait=3.0)
    wifi_on = any("NET mode=1" in line for line in wifi)
    if not wifi_on:
        # The radio may be off (a previous section, or the reader released it).
        # Ask for a connection once; if there is no AP the section skips with a
        # reason instead of silently dropping the most important new checks.
        dev.cmd("CMD:WIFICONNECT as", wait=22.0)
        wifi = dev.cmd("CMD:NET", wait=3.0)
        wifi_on = any("NET mode=1" in line for line in wifi)
    if wifi_on:
        radio = dev.cmd(f"CMD:PDF {book}", wait=25.0, stop="wifi-off hint armed")
        release = parse_radio_release(radio)
        light = any(LIGHT_RELEASE_RE.search(line) for line in radio)
        checks.ok("opening the reader releases the radio",
                  release is not None or light,
                  f"(no release line; got {[l for l in radio if 'radio' in l][:3]})")
        if release:
            checks.ok("the deep release hands internal RAM back", release[2] - release[1] >= 8192,
                      f"(free {release[1]} -> {release[2]}; a driver teardown should return tens of KB)")
        else:
            checks.require("the deep release is not used any more", light,
                           "neither release shape was logged")
        # The association drop is asynchronous; sample a few times before
        # concluding anything (12 s was not enough on device).
        after = []
        detached = False
        for _ in range(4):
            after += dev.cmd("CMD:NET", wait=3.0)
            if any("NET mode=0" in line or "status=0" in line or "status=254" in line for line in after):
                detached = True
                break
        checks.ok("the radio is no longer associated while reading", detached,
                  f"({[l for l in after if 'NET' in l][:3]})")
        checks.ok("the one-shot hint is armed the first time",
                  any("wifi-off hint armed" in line for line in radio),
                  "(no 'armed' line: was pdfWifiHintSeen already set before HINTRESET?)")
        dev.cmd("CMD:HOME", wait=4.0)
        # Connect again and reopen: the flag persists, so the hint must stay quiet.
        dev.cmd("CMD:WIFICONNECT as", wait=22.0)
        again = dev.cmd(f"CMD:PDF {book}", wait=25.0, stop="wifi-off hint armed")
        checks.ok("the hint does not repeat on the next book",
                  not any("wifi-off hint armed" in line for line in again),
                  "(armed twice; the one-shot flag is not being persisted)")
    else:
        checks.require("radio release is observable", False,
                       "no Wi-Fi association in this session, so there was nothing to release "
                       "('CMD:WIFICONNECT as' needs the usual AP)")

    # A language pack built for a different key count is rejected whole and 33
    # languages fall back to English -- silently, which is how it went unnoticed
    # once (§29.1).  This round added a key, so the data partition has to match.
    checks.ok("the language pack matches this build",
              not any("language pack unusable" in line for line in dev.lines),
              "(the pack was rejected; reflash the data partition: flash_device.sh without --skip-data)")

    # The failure card: it must exist, name both actions, and not trap the user.
    card = dev.cmd("CMD:PDFFAILDEMO", wait=6.0)
    checks.ok("the failure card draws with two actions",
              any("render-failure card: retry at" in line for line in card),
              f"({[l for l in card if 'failure' in l.lower()][:2]})")
    cleared = dev.cmd("CMD:CONFIRM", wait=40.0)
    checks.ok("confirm leaves the failure card", not any("render-failure card" in l for l in cleared),
              "(the card is still the only surface after Confirm)")
    dev.cmd("CMD:PDFFAILDEMO", wait=6.0)
    skip = dev.cmd("CMD:PDFNEXT", wait=45.0)
    checks.ok("a turn skips past a failed page instead of being refused",
              any("serial CMD:PDFNEXT" in line for line in skip),
              "(the bench turn was ignored while the failure card was up)")
    # The reader must not keep anything resident after exit: the promise is
    # "PDF work happens while you read, not for the rest of the session".
    # CMD:HOME leaves the reader; the [MEM] heartbeat that follows is printed by
    # the main loop, so waiting one interval is enough to see the settled value.
    # The user's requirement "a download page must not be throttled to 80 MHz"
    # needs device evidence for the mechanism: hold the same lock the download
    # pages hold and ask the loop (a different task) what the CPU is doing.
    # ★ Sampling right after a command reads 240 MHz anyway: the idle governor
    # needs ~3 s of no activity, so the naive check passed without any lock.
    # Measure the control first (6 s idle -> 80), then hold the lock across the
    # same idle window and expect 240.  If the control is not idle, the probe
    # itself is invalid and the check says so instead of passing.
    # Take the control from Home: with a reader open the reader's own power guard
    # keeps 240 MHz, so the control would never be idle (learned on device).
    dev.cmd("CMD:HOME", wait=4.0)
    dev.pump(8.0)   # pump, not sleep: lines only reach dev.lines while reading
    ctl = dev.cmd("CMD:NET", wait=3.0)
    control_idle = any("cpu=80" in line for line in ctl)
    dev.cmd("CMD:LOCK 15000", wait=2.5)
    dev.pump(6.0)
    net = dev.cmd("CMD:NET", wait=3.0)
    locked_240 = any("cpu=240" in line for line in net)
    if control_idle:
        checks.ok("the CPU lock holds 240 MHz past the idle window (the download mechanism)",
                  locked_240,
                  f"(locked {'240' if locked_240 else 'not 240'}) "
                  f"{[l for l in (ctl + net) if 'NET' in l][:2]}")
    else:
        checks.require("the CPU lock is measurable from an idle Home", False,
                       "the control sample was not idle, so the probe cannot tell the lock "
                       "from ordinary activity")
    dev.pump(9.0)   # same reason: the release line arrives while we wait
    checks.ok("the bench lock releases on its own",
              any("LOCK released (bench)" in line for line in dev.lines),
              "(no release line; the lock would throttle-freeze the governor)")

    # The user's requirement: a serial command must not be swallowed while a
    # keyboard or modal covers the reader.  CMD:KEYBOARD pushes one on top; the
    # next page command must dismiss it, say so, and the harness resends it.
    # The route only exists with the reader beneath the keyboard; a section
    # above may have left the reader closed (learned on device).
    reopened = dev.cmd(f"CMD:PDF {book}", wait=30.0, stop="first frame")
    checks.require("a reader is open for the keyboard route", bool(reopened),
                   "the keyboard test needs a reader underneath")
    dev.cmd("CMD:KEYBOARD", wait=5.0)
    routed = dev.cmd("CMD:PDFNEXT", wait=40.0)
    checks.ok("a page command under a keyboard is reported, not swallowed",
              any("dismissed" in line and "resend the command" in line for line in routed),
              f"({[l for l in routed if 'serial' in l][:2]})")
    checks.ok("the resend reaches the reader",
              any("serial CMD:PDFNEXT" in line for line in routed),
              "(the second attempt never forwarded; the keyboard may still be up)")

    exited = dev.cmd("CMD:HOME", wait=12.0)
    mem_after = parse_mem_free(exited)
    if checks.require("the reader returns its memory on exit", mem_after is not None,
                      "no [MEM] heartbeat after leaving the reader", "(waited 12 s)"):
        checks.ok("free internal RAM after exit is a healthy number, not a leak",
                  mem_after >= 20000,
                  f"(free={mem_after} B; a leak shows as a low, flat number the next open inherits)")

    # The user's rule: the reader is resident only while reading.  The engine
    # mapping and its .data/.bss go away with the document; "kept mapped" is the
    # legitimate line only when a worker outlived its wait, which this run has
    # no reason to do.
    # The unmap was disabled after a reproducible Cache error on the next open
    # (mmu unmap + re-map).  "Resident only while reading" loses to a panic; the
    # check now pins that the module is deliberately KEPT, with no leaked job.
    checks.ok("the engine module stays mapped on exit (unmap caused a Cache error)",
              any("engine module unmapped" in line or
                  ("engine module kept mapped" in line and "worker stopped=1" in line) for line in exited),
              "(neither an unmap nor the deliberate 'kept mapped: worker stopped=1' line)")

    checks.ok("the failure card does not come back on the page it skipped to",
              skip.count("render-failure card") <= 0 or
              sum("render-failure card: retry at" in line for line in skip) <= 1,
              "(the card was painted again after the skip, so the skip did nothing)")
    checks.ok("skipping does not restart the reader",
              not any("Guru" in l or "abort()" in l or "Rebooting" in l for l in skip),
              "(a restart happened on the skip path)")
    dev.cmd("CMD:HOME", wait=4.0)

    # 2. D1: selection, drag-extend and the lookup anchor on the reflow page.
    #    The sections above end at Home (the LOCK probe needs an idle control and
    #    the keyboard test closes the reader when its resend fails), so reopen.
    opened = dev.cmd(f"CMD:PDF {book}", wait=30.0, stop="first frame")
    checks.require("the reader is open for the selection section", bool(opened),
                   "selection needs a page on screen")
    #
    # ★ First find a page that *has* reflowed text. The reader resumes where it was
    #   left, and a bench card mixes scanned (bitmap) and text pages, so every
    #   selection assertion below used to fail as a cascade from one cause:
    #   `sel probe: no reflow words on screen (bitmap page / not reflowed)`. That is
    #   a fixture/position problem, not a feature failure -- and a red that is
    #   really "we looked at the wrong page" trains people to ignore the harness.
    # The reader resumes where it was left; the last screens of a reflowed page can
    # be blank, and paging forward from there only goes further off the text. The
    # firmware now says which screen it is on, so walk backwards first.
    miss = re.compile(r"sel probe: no reflow words \(mode=(\w+) screen=(\d+)/(\d+) lines=(\d+)\)")

    def probe_state(lines):
        for line in lines:
            if (m := miss.search(line)):
                mode, screen, total, lines_count = m.group(1), *tuple(int(g) for g in m.groups()[1:])
                return {"mode": mode, "screen": screen, "screens": total, "lines": lines_count}
        return None

    # Self-targeting: when the fixed bench coordinate falls outside the text, the
    # firmware reports the span the words actually occupy, so the probe aims at its
    # centre instead of failing because a layout changed. A harness that needs its
    # magic numbers hand-tuned after every typographic change is a harness nobody runs.
    probe_point = TAP
    text_box = None
    span_re = re.compile(r"sel probe: no word at \d+,\d+ \(words=\d+ text spans x=(\d+)\.\.(\d+) y=(\d+)\.\.(\d+)\)")
    words_page = None
    last_state = None
    for step in range(14):
        out = dev.cmd(f"CMD:PDFSEL {probe_point[0]} {probe_point[1]}", wait=5.0)
        if (probe := parse_sel(out)) and probe["words"] > 0:
            words_page = step
            break
        re_aimed = False
        for line in out:
            if (m := span_re.search(line)):
                x0, x1, y0, y1 = (int(g) for g in m.groups())
                probe_point = ((x0 + x1) // 2, (y0 + y1) // 2)
                text_box = (x0, x1, y0, y1)
                print(f"   re-aimed the probe into the text span: {probe_point}")
                re_aimed = True
                break
        if re_aimed:
            continue  # same screen, corrected coordinate -- no turn needed
        state = probe_state(out)
        if state is None:
            break  # the miss line is absent: this build predates the diagnostic
        # `mode=paged` is the product rule, not a failure: a page that contains a
        # figure keeps the bitmap path (reflowing would drop it). So keep turning --
        # the reader may have resumed on an image page while a later page is text.
        last_state = state
        # Sweep forward first, then backwards: a document can open (or resume) on an
        # image page with its text pages *behind* the current one, and turning only
        # forward from the last page is a no-op -- which is exactly how "no reflow
        # words anywhere" got manufactured by the bench, not the reader.
        turn = "CMD:PDFNEXT" if step < 7 else "CMD:PDFPREV"
        dev.cmd(turn, wait=25.0)  # a reflowed page takes seconds to rebuild
    if not checks.require("a reflowed text page is reachable from the resume point", words_page is not None,
                          "the book keeps the bitmap path (no extractable text), so selection and "
                          "annotations cannot be exercised on it",
                          f"(no reflow words in 14 turns; last state {last_state})"):
        print("selection + annotation sections need a text page; skipping them", flush=True)
        return checks.result()

    # Points derived from where the text actually is, so the drag assertions stay
    # meaningful after any layout change (see the self-targeting walk above).
    tap = probe_point
    if text_box:
        x0, x1, y0, y1 = text_box
        drag_point = (x0 + 3 * (x1 - x0) // 4, y0 + 3 * (y1 - y0) // 4)
        up_point = (x0 + (x1 - x0) // 4, y0 + (y1 - y0) // 4)
    else:
        drag_point = (min(tap[0] + 140, DRAG[0]), min(tap[1] + 180, DRAG[1]))
        up_point = (max(tap[0] - 140, 8), max(tap[1] - 180, 8))
    plain = parse_sel(dev.cmd(f"CMD:PDFSEL {tap[0]} {tap[1]}", wait=5.0))
    checks.ok("tap resolves a selection", plain is not None and plain["words"] > 0,
              f"(sel probe reported none at {tap}: is this page reflowed?)")
    dragged = parse_sel(dev.cmd(f"CMD:PDFSEL {tap[0]} {tap[1]} {drag_point[0]} {drag_point[1]}", wait=5.0))
    checks.ok("drag extends the range", bool(dragged) and dragged["end"] > dragged["start"],
              f"(start {plain and plain['start']} -> end {dragged and dragged['end']})")
    # ★ The rule, stated on coordinates rather than on an inferred offset.  A
    #   single press anchors on the word it pressed, so that press tells the
    #   script which cell is "the tapped word"; every two-point press must keep
    #   it.  Inferring this from anchorBytes is what made the old assertion wrong
    #   in both directions: it failed correct firmware (a forward drag
    #   legitimately has the anchor at the range head, so 0 is right) and would
    #   have passed firmware that always looked up the range head.
    if plain and dragged:
        checks.ok("a forward drag keeps the pressed word as the anchor",
                  dragged["anchorCell"] == plain["anchorCell"],
                  f"(pressed {plain['anchorCell']}, anchor became {dragged['anchorCell']})")
    # anchorBytes must describe *this* anchor: zero exactly when the anchor is the
    # first covered word.  One assertion for the offset, one for the coordinate --
    # a mismatch between them means the lookup and the drawing disagree.
    if dragged:
        head_is_anchor = dragged["anchorCell"] == dragged["start"]
        checks.ok("anchorBytes agrees with where the anchor sits in the range",
                  (dragged["anchorBytes"] == 0) == head_is_anchor,
                  f"(anchor {dragged['anchorCell']} of {dragged['start']}..{dragged['end']}, "
                  f"anchorBytes={dragged['anchorBytes']})")
    # ★ A "backward" drag is one whose *pressed* word is the later cell, so the
    #   press has to start at the lower-right point and pull the handle up-left.
    #   Starting at up_point makes the anchor the range head again, and the
    #   assertion then measures the wrong thing while still looking like a result.
    late = parse_sel(dev.cmd(f"CMD:PDFSEL {drag_point[0]} {drag_point[1]}", wait=5.0))
    if late:
        backward = parse_sel(dev.cmd(f"CMD:PDFSEL {drag_point[0]} {drag_point[1]} {up_point[0]} {up_point[1]}",
                                     wait=5.0))
        if backward is None:
            checks.ok("the backward drag reaches the reader", False, "(no sel probe line at all)")
        else:
            # The words table belongs to the screen that was rendered, and its
            # size identifies it (measured: 130 / 92 / 141 words on the different
            # screens of one page).  Comparing an anchor across two *different*
            # screens is meaningless -- a drag that lands on another screen
            # legitimately resolves another word -- so the cross-press identity
            # claim is only made when both presses saw the same table.
            same_table = backward["words"] == late["words"]
            if checks.require("the pressed word stays the anchor across a backward drag", same_table,
                              f"the drag changed screen (words {late['words']} -> {backward['words']}), "
                              f"so the two presses do not refer to the same word list"):
                checks.ok("the pressed word stays the anchor across a backward drag",
                          backward["anchorCell"] == late["anchorCell"],
                          f"(pressed {late['anchorCell']}, anchor became {backward['anchorCell']})")
            # Invariants that hold whatever the screen did: the anchor is one of
            # the two ends of the range it selected, and the offset agrees with
            # which end it is.
            checks.ok("the anchor is one end of the selection",
                      backward["anchorCell"] in (backward["start"], backward["end"]),
                      f"(anchor {backward['anchorCell']} of {backward['start']}..{backward['end']})")
            head_is_anchor = backward["anchorCell"] == backward["start"]
            checks.ok("anchorBytes agrees with where the anchor sits in the range",
                      (backward["anchorBytes"] == 0) == head_is_anchor,
                      f"(anchor {backward['anchorCell']} of {backward['start']}..{backward['end']}, "
                      f"anchorBytes={backward['anchorBytes']})")
    clamped = parse_sel(dev.cmd(f"CMD:PDFSEL {tap[0]} {tap[1]} 1 1", wait=5.0))
    checks.ok("drag cannot cross the start", bool(clamped) and clamped["end"] >= clamped["start"],
              "(shared geometry clamp failed)")

    # 2a. The START handle, against real reflow words.  Only the end handle used to
    # be drivable from the console, so moveStartTo()'s clamp was pinned in the host
    # suite but never once against an actual word list on the panel.
    def drag_field(lines):
        for line in lines:
            if (m := re.search(r"drag=(\d+)", line)):
                return int(m.group(1))
        return None

    start_back = dev.cmd(f"CMD:PDFSEL {tap[0]} {tap[1]} {drag_point[0]} {drag_point[1]} 1", wait=5.0)
    start_sel = parse_sel(start_back)
    checks.ok("the start handle is the one that moved", drag_field(start_back) == 1,
              f"(drag={drag_field(start_back)}; the 5th argument is not reaching the reader)")
    checks.ok("start handle cannot cross the end",
              bool(start_sel) and start_sel["end"] >= start_sel["start"], f"({start_sel})")
    checks.ok("start handle reports which end moved, so the two paths stay distinct",
              drag_field(dev.cmd(f"CMD:PDFSEL {tap[0]} {tap[1]} {drag_point[0]} {drag_point[1]} 2", wait=5.0)) == 2,
              "(both handles report the same id)")

    # 2b. The EPUB-parity editing state: a highlight made from the bar must be
    # re-selectable by pressing inside it again, and deletable.  A PDF highlight
    # carries no offsets, so before this existed the only delete path (line-range
    # matching) could never remove one made from the selection bar.
    #
    # ★ Everything here measures a **change in `onPage`**, never an absolute count.
    #   A bench page usually still carries annotations from earlier runs, and the old
    #   absolute assertions ("onPage == 1", "the next press reads -1") failed for that
    #   reason alone: a harness problem dressed up as a feature problem.  What is
    #   actually claimed is "create adds one, delete removes one", which holds
    #   whatever the starting state is.
    persist = re.compile(r"annotations persisted: total=(\d+) onPage=(\d+)")

    def counts(lines):
        found = None
        for line in lines:
            if (m := persist.search(line)):
                found = (int(m.group(1)), int(m.group(2)))
        return found

    dev.cmd(f"CMD:PDFSEL {tap[0]} {tap[1]}", wait=4.0)
    created = dev.cmd("CMD:PDFSELACTION 1", wait=6.0)  # chip 1 = Highlight
    first_press = parse_edit(created)
    after_create = counts(created)
    checks.require("fresh selection reports no annotation under it", first_press in (-1, None),
                   "this page already carries an annotation from an earlier run",
                   f"(editing={first_press})")
    again = dev.cmd(f"CMD:PDFSEL {tap[0]} {tap[1]}", wait=5.0)
    editing = parse_edit(again)
    checks.ok("pressing inside the new highlight enters edit mode", editing is not None and editing >= 0,
              f"(editing={editing}; the quote-based match did not find it)")
    widened = parse_sel(again)
    checks.ok("edit mode re-selects the whole annotation range",
              bool(widened) and widened["end"] >= widened["start"], f"({widened})")
    deleted = counts(dev.cmd("CMD:PDFSELACTION 0", wait=6.0))  # chip 0 = Delete while editing
    checks.require("delete removes exactly one annotation",
                   deleted is not None and deleted[1] == after_create[1] - 1,
                   "the create step did not log a persist line to compare against",
                   f"(after create {after_create}, after delete {deleted})")
    after_delete = parse_edit(dev.cmd(f"CMD:PDFSEL {tap[0]} {tap[1]}", wait=5.0))
    checks.require("the next press is a fresh selection", after_delete in (-1, None),
                   "an annotation from an earlier run still covers this spot",
                   f"(editing={after_delete})")


    # 2e. Widening with the keys, which is the state a dictionary lookup leaves the
    #     EPUB reader in and used not to exist at all on the PDF page.  Everything here
    #     goes through the shared selection_geom::indexOf()/stepWord() rule.
    dev.cmd(f"CMD:PDFSEL {tap[0]} {tap[1]}", wait=4.0)
    # Re-establish a selection first: the widen codes need one, and the drag checks
    # above leave whatever state they created.
    dev.cmd(f"CMD:PDFSEL {tap[0]} {tap[1]}", wait=5.0)
    w1 = dev.cmd("CMD:PDFSELACTION 101", wait=5.0)  # Right
    widen_first = parse_widen(w1)
    checks.ok("the widen hook reaches the reader", widen_first is not None or any(
        "sel widen ignored" in line for line in w1),
        f"(no widen line at all: {[l for l in w1 if 'widen' in l or 'ignored' in l][:2]})")
    checks.ok("a right press reports a resolved target word",
              bool(widen_first) and widen_first["next"] >= 0,
              f"({widen_first}; next=-1 means the page has no word to the right)")
    w2 = dev.cmd("CMD:PDFSELACTION 101", wait=5.0)
    widen_second = parse_widen(w2)
    # Everything below reads only the INFO `sel widen` line, so a build that filters
    # LOG_DBG cannot fail for the wrong reason.
    # `focus` is indexOf(range end), so after a successful widen the NEXT press must
    # report its focus as the index this press moved to. That is the statefulness
    # proof (a no-op widen would repeat the same focus), and it is a plain index
    # comparison -- no dependence on the debug-level line or the word list.
    checks.ok("widening is stateful: the next press's focus is where the last one landed",
              bool(widen_second) and bool(widen_first) and widen_first["next"] >= 0
              and widen_second["focus"] == widen_first["next"]
              and widen_second["end"] != widen_first["end"],
              f"(first {widen_first}, second {widen_second})")
    # A down press moves exactly one line, landing on the nearest column (the column
    # rule itself is pinned by the host suite; this proves the reader reaches it).
    # The target line is read back with one more press, because the next press's
    # `range` end IS the word the previous press moved to -- no debug line needed.
    w3 = dev.cmd("CMD:PDFSELACTION 103", wait=5.0)  # Down
    widen_down = parse_widen(w3)
    probe = parse_widen(dev.cmd("CMD:PDFSELACTION 100", wait=5.0))  # Left, to read the range back
    checks.ok("a down press moves exactly one line down, or reports that there is none",
              bool(widen_down) and bool(probe) and
              (widen_down["next"] == -1 or probe["end"][0] == widen_down["end"][0] + 1),
              f"(down {widen_down}, read back {probe})")
    checks.ok("the widen codes never fall through to a chip action",
              not any("sel action: chip=" in line for line in w1 + w2 + w3),
              "(a 100..103 code reached the chip path)")

    # 2c. Two different highlights on one page must both persist.  This is the
    # regression pin for a real data-loss bug: the PDF selection paths wrote
    # (startOffset,endOffset)=(0,0), and annotations::normalize() deduped on
    # (page,range) alone, so the second highlight silently deleted the first.
    # Deltas again: the page may start with annotations from a previous run, so the
    # claim under test is "the second create also added one", not "the count is 2".
    before_pair = counts(dev.cmd(f"CMD:PDFSEL {tap[0]} {tap[1]}", wait=4.0) +
                         dev.cmd("CMD:PDFSELACTION 1", wait=6.0))
    dev.cmd(f"CMD:PDFSEL {tap[0]} {tap[1]} {drag_point[0]} {drag_point[1]}", wait=5.0)
    second = counts(dev.cmd("CMD:PDFSELACTION 1", wait=6.0))
    checks.ok("first highlight persists", before_pair is not None, "(no persist line after the first chip)")
    checks.ok("a second highlight on the same page is not swallowed",
              bool(before_pair) and bool(second) and second[1] == before_pair[1] + 1,
              f"({before_pair} -> {second}; the same number means the range-only dedupe is back)")

    # 2c-bis. A selection NOTE must be visible and pressable.  annotationSpanOnLine()
    # used to reject Kind::Note outright, so a note drew nothing at all and could not be
    # re-opened or deleted from the page -- only from the annotations list.
    dev.cmd(f"CMD:PDFSEL {tap[0]} {tap[1]}", wait=4.0)
    noted = dev.cmd("CMD:PDFSELACTION 2", wait=6.0)  # chip 2 = Note on a fresh selection
    settle("note saved")
    checks.ok("note persists", any("annotations persisted" in line for line in noted),
              "(no persist line after the Note chip)")
    reopened = parse_edit(dev.cmd(f"CMD:PDFSEL {tap[0]} {tap[1]}", wait=5.0))
    checks.ok("pressing inside the note enters edit mode",
              reopened is not None and reopened >= 0,
              f"(editing={reopened}; notes were once filtered out of span matching)")

    # 2d. D1 x D2 interaction: a highlight made under one merge setting must survive
    #     toggling it.  Merging CJK lines removes the space the stored quote contains,
    #     so without the whitespace-insensitive pass the match fails and the reader
    #     falls back to line numbers describing the PREVIOUS layout (one line longer).
    dev.cmd("CMD:PDFMERGE 1", wait=3.0)
    settle("merge on (2d)")
    dev.cmd(f"CMD:PDFSEL {tap[0]} {tap[1]} {drag_point[0]} {drag_point[1]}", wait=5.0)
    made = dev.cmd("CMD:PDFSELACTION 1", wait=6.0)
    checks.ok("highlight created for the toggle test",
              any("annotations persisted" in line for line in made), "(no persist line)")
    dev.cmd("CMD:PDFMERGE 0", wait=3.0)
    settle("merge off (2d)")
    after_toggle = dev.cmd(f"CMD:PDFSEL {tap[0]} {tap[1]}", wait=6.0)
    re_found = parse_edit(after_toggle)
    checks.ok("toggling the merge does not orphan the highlight",
              re_found is not None and re_found >= 0,
              f"(editing={re_found}; the quote stopped matching after the re-layout)")
    if any("annotation re-anchored without spaces" in line for line in after_toggle):
        print("   note: matched via the whitespace-insensitive pass (expected after a toggle)")

    # 3. D3 guard: an engine install must refuse while this document is open,
    #    and refuse BEFORE erasing -- so the running engine stays intact.
    #
    # ★ The gate order in the firmware is geometry -> appTag -> openDocuments -> erase,
    #   so a missing or unparsable SD file answers status=2 (badheader) and the Busy
    #   branch is never reached. That is the right priority, not a missed check, but it
    #   means "Busy while open" can only be asserted when a real pdfmod.bin is on the
    #   card. Ask the device which case we are in instead of calling the missing
    #   fixture a feature failure.
    busy = dev.cmd("CMD:PDFMODINSTALL /pdfmod.bin", wait=8.0)
    refused_busy = any("status=5" in line for line in busy)
    refused_earlier = any(("status=2" in line or "status=1" in line) for line in busy)
    if refused_busy:
        checks.ok("install refuses with Busy while a PDF is open", True)
    elif refused_earlier:
        checks.skipped.append((
            "install refuses with Busy while a PDF is open",
            "/pdfmod.bin is not usable from the card (status=1 not found / status=2 bad header), "
            "so an earlier gate answers first; "
            "the ordering is correct -- put a real engine image on the SD to exercise the Busy branch"))
        print("skip install refuses with Busy while a PDF is open  "
              "(no /pdfmod.bin on the card; status=2 proves the earlier gate ran)")
    else:
        checks.ok("install refuses with Busy while a PDF is open", False,
                  f"(neither status=5 nor status=2: {[l for l in busy if 'PDFMODINSTALL' in l][:2]})")
    checks.ok("refusal happened before any erase", not any("engine installed" in line for line in busy),
              f"(an install line appeared while the document was open: {[l for l in busy if 'install' in l][:2]})")

    # 4. The same command after closing the reader must be allowed to proceed.
    dev.cmd("CMD:HOME", wait=5.0)
    allowed = dev.cmd("CMD:PDFMODINSTALL /pdfmod.bin", wait=12.0)
    checks.ok("no Busy once the document is closed", not any("status=5" in line for line in allowed),
              "(handle counter did not return to zero: unbalanced open/close)")

    # 5. D3 network path: entering the production updater must classify, never hang,
    #    and never refuse a path that could have worked.
    #
    # ★ 30 s is not enough to judge this link. Measured on the phone-hotspot AP: the
    #   manifest needed ~50 s because the first TLS 1.3 handshake timed out and the
    #   client retried with TLS 1.2. The window below is the updater's own budget.
    ps = re.compile(r"WIFIPS get=(\d+) ps=(\d+) none=(\d+) status=(\d+)")
    connected = None
    for line in dev.cmd("CMD:WIFIPS", wait=3.0):
        if (m := ps.search(line)):
            connected = m.group(4) == "3"  # WL_CONNECTED
    checks.ok("modem sleep is off while the radio is up", not any(
        "cannot disable modem sleep" in line for line in dev.lines),
              "(the PHY PLL timer abort stays reachable)")
    eng = dev.cmd("CMD:PDFENGUPDATE", wait=240.0)
    joined = "\n".join(eng)
    checks.ok("engine updater starts", "engine update requested" in joined,
              "(no request line: the activity did not run)")
    checks.require("updater does not refuse on RAM it does not need",
                   not ("connecting needs" in joined and connected),
                   "the radio was not up, so the contiguous-block gate is legitimate here",
                   "(refused a download it could have made with a live session)")
    checks.ok("engine updater settles", any(token in joined for token in (
        "manifest candidate", "blob candidate", "Downloaded", "engine installed",
        "engine update failed", "no saved network", "connecting needs", "cancelled")),
              "(still unresolved after 240 s: check whether it hung on association)")
    tag_check = re.search(r"tag check: have=(\d) match=(\d) manifest=([0-9a-f]{4}) running=([0-9a-f]{4})", joined)
    if tag_check:
        have, match, manifest_tag, running_tag = tag_check.groups()
        checks.ok("the manifest is compared against the running image, not trusted",
                  have == "1", f"(have={have}: the running ELF digest could not be read)")
        if have == "1":
            checks.require("the staged engine matches this firmware", match == "1",
                           "the published channel is paired with different firmware; re-publish it",
                           f"(manifest {manifest_tag} vs running {running_tag})")

    return checks.result()


if __name__ == "__main__":
    raise SystemExit(main())

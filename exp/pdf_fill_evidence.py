#!/usr/bin/env python3
"""Turn the acceptance logs into the evidence table's device column.

  ~/.platformio/penv/bin/python exp/pdf_fill_evidence.py \
      /tmp/accept_round.log /tmp/accept_ux.log > /tmp/device_column.md

Each row is keyed by the phrase the check prints when it passes, so the mapping
cannot drift silently: if a check is renamed and no line matches, the row says
"missing" instead of quietly disappearing.  This only reads logs; editing the
document stays a human decision.
"""
import pathlib
import re
import sys

# row -> (title, [phrases that count as that row's device evidence])
ROWS = {
    1: ("fragmentation render", ["opening the reader releases", "coarse scan reaches a verdict"]),
    2: ("failure card + actions", ["failure card draws with two actions", "confirm leaves the failure card",
                                    "a turn skips past a failed page"]),
    3: ("slow page wait card", ["slow scan either renders or announces"]),
    4: ("radio off while reading", ["releases the radio completely", "hands internal RAM back",
                                     "radio really is off"]),
    5: ("one-shot Wi-Fi notice", ["one-shot hint is armed", "hint does not repeat"]),
    6: ("failed page is skippable", ["does not come back on the page it skipped", "skipping does not restart"]),
    7: ("resident only while reading", ["free internal RAM after exit", "engine module is unmapped"]),
    8: ("serial command under a keyboard", ["page command under a keyboard", "resend reaches the reader"]),
    9: ("downloads at 240 MHz", ["CPU lock holds 240 MHz", "bench lock releases"]),
    13: ("non-PDF stays and says so", ["non-PDF shows the unreadable card", "any input leaves the unreadable card"]),
}
SHOTS = ["artifacts/fail_card.png", "artifacts/wifi_hint.png", "artifacts/pdfux_load_card.png"]

# Two harness dialects: the matrix prints "ok   <name>" / "FAIL <name>  <detail>",
# the scenarios print "PASS  <name>  [detail]" / "FAIL  <name>  [detail]".
LINE_RE = re.compile(r"^(ok|PASS|FAIL)\s+(.*)$")


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    text = ""
    for p in sys.argv[1:]:
        path = pathlib.Path(p)
        if path.is_file():
            text += path.read_text(errors="replace") + "\n"
    verdicts = []
    for line in text.splitlines():
        m = LINE_RE.match(line.strip())
        if m:
            name = re.split(r"\s{2,}\[|\s{2,}", m.group(2).strip())[0]
            verdicts.append(("PASS" if m.group(1) in ("ok", "PASS") else "FAIL", name))

    print("| row | device evidence | verdict |")
    print("|---|---|---|")
    for row, (title, phrases) in sorted(ROWS.items()):
        hits = [(v, d) for v, d in verdicts if any(p in d for p in phrases)]
        if not hits:
            cell, verdict = "missing (check renamed or not run)", "?"
        else:
            fails = [d for v, d in hits if v == "FAIL"]
            cell = "; ".join(d[:70] for d in [d for _, d in hits][:2])
            verdict = "FAIL" if fails else "PASS"
        print(f"| {row} {title} | {cell} | {verdict} |")

    print()
    for shot in SHOTS:
        print(f"- {shot}: {'present' if pathlib.Path(shot).is_file() else 'missing'}")
    return 0 if verdicts and all(v != "FAIL" for v, _ in verdicts) else 1


if __name__ == "__main__":
    raise SystemExit(main())

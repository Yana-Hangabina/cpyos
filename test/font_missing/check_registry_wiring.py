#!/usr/bin/env python3
"""Static check that the coverage epoch is bumped where the face set changes.

`FontCacheManager` owns the epoch, but nothing inside it can know that a face was
added or removed: that only happens through `GfxRenderer::insertFont()` and
`GfxRenderer::removeFont()`, which are the only two writers of `fontMap`. If either
one stops notifying, the queue keeps entries measured under a face set that no
longer exists -- the false "download fonts" prompt comes back, and every host test
in this directory still passes because it drives the manager directly.

The pair is not host-compilable (GfxRenderer.cpp needs the ESP HAL, HalDisplay and
the panel drivers), so it is checked structurally: find the two function bodies and
require the notification inside them. The synthetic samples at the bottom are the
guard against a grep that matches nothing and therefore reports success -- this
tree has been bitten by that more than once.
"""

import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
HEADER = REPO_ROOT / "lib/GfxRenderer/GfxRenderer.h"
SOURCE = REPO_ROOT / "lib/GfxRenderer/GfxRenderer.cpp"


def strip_comments_and_strings(text: str) -> str:
    """Remove comments and string/char literals so brace matching is honest."""
    out = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                i += 1
        elif c == "/" and i + 1 < n and text[i + 1] == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                i += 1
            i += 2
        elif c in "\"'":
            quote = c
            i += 1
            while i < n and text[i] != quote:
                i += 2 if text[i] == "\\" else 1
            i += 1
            out.append(" ")
        else:
            out.append(c)
            i += 1
    return "".join(out)


def body_of(text: str, signature: str) -> str:
    start = text.find(signature)
    if start < 0:
        raise AssertionError(f"signature not found: {signature}")
    brace = text.find("{", start + len(signature))
    if brace < 0:
        raise AssertionError(f"body not found after: {signature}")
    depth = 0
    for index in range(brace, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return text[brace : index + 1]
    raise AssertionError(f"unbalanced body after: {signature}")


def wiring_problems(header_text: str, source_text: str) -> list:
    """Empty list means the epoch is bumped at both mutation points."""
    header = strip_comments_and_strings(header_text)
    source = strip_comments_and_strings(source_text)
    problems = []

    if "void noteFontRegistryChanged();" not in header:
        problems.append("GfxRenderer.h no longer declares noteFontRegistryChanged()")

    try:
        remove_body = body_of(header, "void removeFont(int fontId)")
    except AssertionError as error:
        problems.append(str(error))
    else:
        if "fontMap.erase(fontId)" not in remove_body:
            problems.append("removeFont no longer erases fontMap")
        if "noteFontRegistryChanged()" not in remove_body:
            problems.append("removeFont does not notify the cache manager")
        # Only a removal that actually shrank the face set may invalidate the
        # queue; an erase of an unknown id must not throw away a live miss.
        if "hadFamily" not in remove_body:
            problems.append("removeFont notifies unconditionally (no hadFamily guard)")

    try:
        insert_body = body_of(source, "void GfxRenderer::insertFont")
    except AssertionError as error:
        problems.append(str(error))
    else:
        if "noteFontRegistryChanged()" not in insert_body:
            problems.append("GfxRenderer::insertFont does not notify the cache manager")
        if "return;" not in insert_body:
            problems.append("insertFont notifies even for a refused duplicate")

    try:
        notify_body = body_of(source, "void GfxRenderer::noteFontRegistryChanged()")
    except AssertionError as error:
        problems.append(str(error))
    else:
        if "noteFontMapChanged()" not in notify_body:
            problems.append("noteFontRegistryChanged does not bump the epoch")
        if "fontCacheManager_" not in notify_body:
            problems.append("noteFontRegistryChanged does not reach the cache manager")

    return problems


GOOD_HEADER = """
  void removeFont(int fontId) {
    const bool hadFamily = fontMap.erase(fontId) != 0;
    if (hadFamily) noteFontRegistryChanged();
  }
  void noteFontRegistryChanged();
"""
GOOD_SOURCE = """
void GfxRenderer::noteFontRegistryChanged() {
  if (fontCacheManager_ != nullptr) fontCacheManager_->noteFontMapChanged();
}
void GfxRenderer::insertFont(const int fontId, EpdFontFamily font) {
  auto result = fontMap.insert({fontId, font});
  if (!result.second) { return; }
  noteFontRegistryChanged();
}
"""


def self_test() -> list:
    """A checker that matches nothing must not report success."""
    problems = []
    if wiring_problems(GOOD_HEADER, GOOD_SOURCE):
        problems.append("self-test: the reference wiring was rejected")

    broken_insert = GOOD_SOURCE.replace("  noteFontRegistryChanged();\n}\n", "}\n", 1)
    if not wiring_problems(GOOD_HEADER, broken_insert):
        problems.append("self-test: a silent insertFont was not detected")

    silent_remove = GOOD_HEADER.replace("    if (hadFamily) noteFontRegistryChanged();\n", "")
    if not wiring_problems(silent_remove, GOOD_SOURCE):
        problems.append("self-test: a silent removeFont was not detected")

    if not wiring_problems("", ""):
        problems.append("self-test: empty input was accepted")
    return problems


def main() -> int:
    problems = self_test()

    header_text = HEADER.read_text(encoding="utf-8")
    source_text = SOURCE.read_text(encoding="utf-8")
    # A parser that silently finds nothing makes every assertion above vacuous, so
    # require the real files to be the size they are.
    if len(strip_comments_and_strings(header_text)) < 4000:
        problems.append(f"{HEADER} looks truncated; the check would be vacuous")
    if len(strip_comments_and_strings(source_text)) < 40000:
        problems.append(f"{SOURCE} looks truncated; the check would be vacuous")

    problems.extend(wiring_problems(header_text, source_text))

    if problems:
        for problem in problems:
            print(f"FAIL: {problem}")
        return 1
    print("registry wiring: insertFont/removeFont notify, notify bumps the epoch")
    return 0


if __name__ == "__main__":
    sys.exit(main())
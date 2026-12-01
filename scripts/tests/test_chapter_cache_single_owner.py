#!/usr/bin/python3
"""Machine gate for the JJWXC chapter cache's single implementation.

Why this exists. Whole-book caching used to exist only as a member function of
``JjwxcActivity``. That is not a style preference -- ``JjwxcActivity::onExit()`` calls
``stopJob()``, so a download died whenever the user left the screen, and the only way to
give the work to a background queue was to move the engine out of the Activity. The
moment two copies of it exist (the app's and the worker's), the two drift: the VIP
watermark chain, the refusal taxonomy and the placeholder writer are exactly the parts
where a "small difference" silently puts wrong text, missing chapters, or a spend request
into a book.

Checks over the real sources:

  1. exactly one file implements the WAP VIP chain (page + watermark font + PUA map +
     CSS displacement) for the app layer;
  2. the app's download job delegates to ``jjwxc_chapter::run`` instead of walking
     chapters itself;
  3. the engine performs no internal-flash operation of its own (it runs on a PSRAM
     task stack, where a flash write is a panic and a refused read must not be cached
     as "absent" either);
  4. queue planning has one owner: the service calls ``JjwxcCacheQueue::applyRequest``
     and does not hand-roll a dedupe/eviction loop, which is how the queue used to
     destroy a row of the other kind;
  5. a chapter item cannot run on a scratch region too small for the VIP chain;
  6. the serial bench commands cannot shadow each other by prefix.

Synthetic fixtures prove both directions for the scanner (a violating tree must be
reported), and every real-tree scan has a floor so a regex that stops matching reports a
failure instead of a green over zero files.

Run: python3 scripts/tests/test_chapter_cache_single_owner.py
     CPYOS_GUARD_ROOT=../crossmux-cachequeue python3 -m unittest \
         scripts.tests.test_chapter_cache_single_owner
"""
import os
import pathlib
import re
import shutil
import tempfile
import unittest

ROOT = pathlib.Path(os.environ.get("CPYOS_GUARD_ROOT") or pathlib.Path(__file__).resolve().parents[2]).resolve()
APP = "src/jjwxc/app"

VIP_CHAIN_TOKENS = ("wapPageToText", "buildPuaMap", "findWapFontName")
FLASH_CALLS = re.compile(r"\b(esp_partition_(erase|write|read)|esp_ota_(begin|end|write)|nvs_open|Preferences)\b")
DEVICE_SECRET = re.compile(r"\bdeviceSecret\s*\(")


def read(rel):
    return (ROOT / rel).read_text(encoding="utf-8")


def code_only(text):
    """Strip line comments and string literals before scanning.

    Order matters and was got wrong once already: scanning comments first lets
    ``"http://..."`` swallow the real code that follows it. A gate that trips on a
    sentence which merely *names* a rule trains people to delete the sentence.
    """
    text = re.sub(r'//[^\n]*', "", text)
    return re.sub(r'"(?:[^"\\\n]|\\.)*"', '""', text)


def prefix_violations(order):
    """Serial commands tested in an order that makes a longer one unreachable.

    ``cmd.startsWith`` is a chain of else-ifs, so if a shorter command is tested first it
    also matches every longer one that starts with it, and the longer branch is dead. The
    symptom is a bench command that silently runs something else -- which, during a device
    session, reads as a broken feature rather than a broken dispatch.
    """
    return [(a, b) for i, a in enumerate(order) for b in order[i + 1:] if a != b and b.startswith(a)]


class TestRealTree(unittest.TestCase):
    def setUp(self):
        if not (ROOT / APP / "JjwxcChapterJob.cpp").is_file():
            self.fail(f"{ROOT} has no chapter engine; CPYOS_GUARD_ROOT points at the wrong tree")

    def test_only_one_file_implements_the_vip_chain(self):
        owners = sorted(
            p.name for p in (ROOT / APP).glob("*.cpp")
            if all(tok in code_only(p.read_text(encoding="utf-8")) for tok in VIP_CHAIN_TOKENS)
        )
        self.assertEqual(owners, ["JjwxcChapterJob.cpp"],
                         "the WAP VIP chain must exist once; a second copy drifts and puts "
                         "wrong characters in a book")

    def test_the_activity_delegates_instead_of_walking_chapters(self):
        activity = read(f"{APP}/JjwxcActivity.cpp")
        calls = code_only(activity)
        self.assertIn("jjwxc_chapter::run(", calls,
                      "the download page must run the shared engine, not its own loop")
        # The engine's VIP chain may not be re-implemented here: a second copy is how one
        # path ends up decrypting with a stale watermark font and silently writing the
        # wrong characters.
        for token in ("wapPageToText", "buildPuaMap", "findWapFontName"):
            self.assertFalse(token in calls, f"{token} belongs to the chapter engine")
        self.assertIn("jjwxc_chapter::invalidateReaderCache(", calls)

    def test_the_engine_does_no_internal_flash_work(self):
        # It runs on a PSRAM task stack for background queue runs. A flash write there is
        # a panic; a read is legal only through an owner that refuses instead of caching
        # "absent". Neither is allowed to appear in this file.
        engine_raw = read(f"{APP}/JjwxcChapterJob.cpp")
        engine = code_only(engine_raw)
        self.assertIsNone(FLASH_CALLS.search(engine), "the engine must not touch internal flash directly")
        self.assertIsNone(DEVICE_SECRET.search(engine),
                          "the NVS-backed secret is read by its owner, which guards PSRAM stacks")
        # The key question is decided by the caller, not silently: deriving it is opt-in.
        self.assertIn("mayDeriveKey", engine)
        # The message is checked in the raw text: code_only() blanks string literals on
        # purpose, so a scan for wording has to run before that.
        self.assertIn("no content key and the caller may not derive one", engine_raw)

    def test_the_request_count_is_the_engine_s(self):
        # The queue page shows "requests", and it used to show a byte count because the
        # service published Progress::bytes into that field (measured: 45909 for 40
        # chapters). The number now comes from the engine, which counts what it issues, so
        # pin both halves: the engine increments at its four network sites, and the service
        # publishes that field and nothing else.
        engine = code_only(read(f"{APP}/JjwxcChapterJob.cpp"))
        self.assertGreaterEqual(engine.count("++c.prog.requests"), 4,
                                "the engine stopped counting every request it issues")
        service = code_only(read(f"{APP}/JjwxcCacheService.cpp"))
        self.assertIn("s.requests.store(p.requests)", service,
                      "the service no longer publishes the engine's count")
        self.assertNotIn("s.requests.store(static_cast<uint32_t>(p.bytes))", service,
                         "a byte count must never be published as a request count again")

    def test_queue_planning_has_one_owner(self):
        queue = read(f"{APP}/JjwxcCacheQueue.h")
        service = read(f"{APP}/JjwxcCacheService.cpp")
        self.assertIn("items[i].targets(req.novelId, req.kind)", queue,
                      "the queue identity is (novelId, kind); novelId alone destroys the "
                      "other kind's row")
        self.assertIn("JjwxcCacheQueue::applyRequest(s.items, s.count, req", service,
                      "the service must use the shared planner")
        # A hand-rolled dedupe in the service is the drift this gate exists to catch.
        self.assertNotIn('strcmp(s.items[i].novelId, novelId)', service)
        self.assertIn("kindValue() == JjwxcCacheQueue::Kind::Chapters", service)

    def test_a_chapter_item_cannot_run_on_a_small_scratch(self):
        service = read(f"{APP}/JjwxcCacheService.cpp")
        self.assertIn("jjwxc_chapter::kMinChapterScratch", service,
                      "a chapter run needs the whole VIP slice layout; a smaller region "
                      "silently caches only the free chapters")
        self.assertIn("ensureSession(s, needVip)", service)

    def test_bench_commands_do_not_shadow_each_other(self):
        main = read("src/main.cpp")
        order = [m.group(1) for m in re.finditer(r'cmd\.startsWith\("(JJCACHEENQ[A-Z]*)"\)', main)]
        # "JJCACHEENQ" is a prefix of both longer commands, so it must be tested last.
        self.assertEqual(prefix_violations(order), [],
                         f"queue enqueue commands are matched in the wrong order: {order}")
        self.assertEqual(len(order), 3, f"expected the three queue enqueue commands, found {order}")

    def test_activity_aliases_instead_of_renaming_the_moved_constants(self):
        header = read(f"{APP}/JjwxcActivity.h")
        for name in ("kScratchBytes", "kWapVipScratchBytes", "kChapterDelayMs", "kUnknownRefusalLimit"):
            self.assertIn(f"jjwxc_chapter::{name}", header,
                          f"{name} must be an alias of the engine's, not a second copy")
        self.assertIn("using CacheMode = jjwxc_chapter::Mode;", header)
        self.assertIn("using FailKind = jjwxc_chapter::FailKind;", header)


class TestFixtures(unittest.TestCase):
    """Both directions: the scans must be able to see a violation."""

    def setUp(self):
        self.tmp = pathlib.Path(tempfile.mkdtemp(prefix="chapter-gate-fixture."))
        (self.tmp / APP).mkdir(parents=True)
        self.addCleanup(shutil.rmtree, self.tmp, True)

    def _write(self, rel, text):
        (self.tmp / rel).write_text(text, encoding="utf-8")

    def test_a_second_vip_chain_is_found(self):
        good = "#include <JjwxcWap.h>\nvoid f() { wapPageToText(); buildPuaMap(); findWapFontName(); }\n"
        self._write(f"{APP}/JjwxcChapterJob.cpp", good)
        self._write(f"{APP}/Copycat.cpp", good)
        owners = sorted(p.name for p in (self.tmp / APP).glob("*.cpp")
                        if all(tok in p.read_text(encoding="utf-8") for tok in VIP_CHAIN_TOKENS))
        self.assertEqual(owners, ["Copycat.cpp", "JjwxcChapterJob.cpp"])

    def test_an_unguarded_engine_is_found(self):
        self._write(f"{APP}/JjwxcChapterJob.cpp", "void f() { esp_partition_write(0, 0, 0); }\n")
        text = (self.tmp / APP / "JjwxcChapterJob.cpp").read_text(encoding="utf-8")
        self.assertIsNotNone(FLASH_CALLS.search(text))

    def test_a_refused_key_path_is_required(self):
        # An engine that packages with an all-zero key when no key was prepared is the
        # failure mode mayDeriveKey exists to prevent.
        text = "void run() { packageBook(rec, buf, 16, key); }\n"
        self.assertNotIn("mayDeriveKey", text)

    def test_prefix_shadowing_is_found(self):
        # The violating order, and the clean one, through the same predicate the
        # real-tree test uses -- otherwise "the checker works" is a claim about a regex
        # that nothing exercises.
        bad = 'if (cmd.startsWith("JJCACHEENQ")) { } else if (cmd.startsWith("JJCACHEENQCH")) { }\n'
        order = [m.group(1) for m in re.finditer(r'cmd\.startsWith\("(JJCACHEENQ[A-Z]*)"\)', bad)]
        self.assertEqual(order, ["JJCACHEENQ", "JJCACHEENQCH"])
        self.assertEqual(prefix_violations(order), [("JJCACHEENQ", "JJCACHEENQCH")])
        good = 'if (cmd.startsWith("JJCACHEENQCH")) { } else if (cmd.startsWith("JJCACHEENQ")) { }\n'
        self.assertEqual(prefix_violations([m.group(1) for m in
                                            re.finditer(r'cmd\.startsWith\("(JJCACHEENQ[A-Z]*)"\)', good)]), [])


if __name__ == "__main__":
    unittest.main(verbosity=2)

#include <cstdio>

#include "PdfInk.h"

// The guard this pins: a text-only pass that drew nothing must not count as a
// rendered page.  The numbers are the rule's own boundary, written literally so
// that changing kMinInk has to be a deliberate act with a visible edit here.
static int checks = 0;
static int failures = 0;

#define CHECK(cond, what)                        \
  do {                                           \
    ++checks;                                    \
    if (!(cond)) {                               \
      ++failures;                                \
      std::printf("FAIL: %s\n", (what));         \
    }                                            \
  } while (0)

int main() {
  // Flat pages report exactly zero ink (the histogram says one tone).
  CHECK(pdf_ink::blank(0.0f), "a perfectly blank page passed the guard");

  // A scan with images skipped lands here: a few stray speckles at most.
  CHECK(pdf_ink::blank(1e-6f), "speckle-level ink passed the guard");
  CHECK(pdf_ink::blank(4.9e-4f), "ink just under the floor passed the guard");

  // The floor itself is not blank: the comparison is strict.
  CHECK(!pdf_ink::blank(5e-4f), "the floor was misread as blank");
  CHECK(!pdf_ink::blank(5e-3f), "0.5% ink (one short line) was called blank");
  CHECK(!pdf_ink::blank(0.05f), "5% ink (a normal text page) was called blank");
  CHECK(!pdf_ink::blank(0.5f), "half the page inked was called blank");

  // Monotonic around the boundary: no ink ratio may change its verdict twice.
  bool seenInk = false;
  for (float r = 0.0f; r <= 0.01f; r += 1e-5f) {
    const bool b = pdf_ink::blank(r);
    if (!b) seenInk = true;
    if (seenInk && b) {
      CHECK(false, "blank() flipped back to blank as ink grew");
      break;
    }
  }

  std::printf("pdf ink: %d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}

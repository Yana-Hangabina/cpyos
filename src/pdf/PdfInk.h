#pragma once

// Did a degraded render actually put anything on the page?
//
// The fallback ladder ends with text-only passes (images skipped).  On a scan
// the images ARE the content, so that pass succeeds and writes a white sheet --
// a silent blank page, which is the one outcome the failure card exists to
// prevent.  The rule only applies to those passes: a genuinely blank page in a
// book never gets there, because the normal attempts render it fine.

namespace pdf_ink {

// Fraction of the page that differs from its paper tone, from the same
// histogram stretchContrast() already builds.  A flat page reports 0.
constexpr float kMinInk = 5e-4f;  // 0.05% of the page

inline bool blank(const float inkRatio) { return inkRatio < kMinInk; }

}  // namespace pdf_ink

#pragma once

#include <string>

#include "GfxRenderer.h"
#include "components/Rect.h"

// Paper & Ink covers from the design mock (cpply_os_ui SVG.bookCover and the
// .book-cover-frame CSS). Shared by the home hero/recent cards and the shelf
// grid so both read the same.
namespace papercover {

enum class Style : uint8_t {
  Lighthouse,
  Mountain,
  Editorial,
  Botanical,
  Arch,
  Stripe,
  Waves,
  Rings,
  Grid,
  Diagonal
};

// Stable per-book style so a cover keeps its art across pages and restarts.
// Styles are bucketed by title length (Mountain is a narrow vertical column,
// Waves/Diagonal take two lines), then hashed within the bucket.
Style styleFor(const std::string& key, const std::string& title);

// Frame only: 1 px ink border with 3/5/5/3 corner radii, the mock's detached
// shadow hairlines (65 % right / 45 % bottom, 2 css paper gap) and the 18 %
// spine crease at 5 px. Drawn over real thumbnails and over drawArt().
void drawFrame(const GfxRenderer& renderer, const Rect& bounds);

// Generative interior for a coverless book: paper ground, per-style art and
// title/author typography. Leaves the frame to drawFrame().
void drawArt(const GfxRenderer& renderer, const Rect& bounds, const std::string& title,
             const std::string& author, Style style);

}  // namespace papercover

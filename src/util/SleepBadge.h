#pragma once

#include <Icon.h>

class GfxRenderer;

// Small high-contrast capsule used to tell standby/light-sleep/deep-sleep apart
// when the user supplies custom artwork (or when a background cache keeps the
// device awake). Drawn in the renderer's current coordinate space (the sleep
// and standby activities use native panel pixels); the global dark mode
// inverts the white capsule and ink with the rest of the frame.
//
// `icon` is optional and drawn to the left of the text (black ink on the white
// capsule), so a state that has an obvious glyph (background caching) reads at
// a glance instead of only in words.
void drawSleepStateBadge(const GfxRenderer& renderer, const char* text, bool topLeft = false,
                         bool bottomLeft = false, const freeink::Icon* icon = nullptr);
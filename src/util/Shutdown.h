#pragma once

class GfxRenderer;

// One implementation of "the device is going off": the frame left on the
// bistable panel, plus the board-specific power cut. Used by the shutdown
// confirmation card and by the idle power-off (standby face timeout), so the
// picture and the PMU handshake cannot drift apart between the two entries.
namespace power_off {

// Paint the power-off screen (duck + "已关机") and push it as a full GC16.
// Takes the render lock itself.
void drawShutdownScreen(GfxRenderer& renderer);

// Draw the screen, ask the HAL to cut power, then restart if the board (or a
// USB cable) kept the host alive. Never returns.
[[noreturn]] void shutdownNow(GfxRenderer& renderer);

}  // namespace power_off
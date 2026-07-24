#pragma once
#include <TFT_eSPI.h>

// Two-band sprite rendering.
//
// The round display is 240x240, but a full 240x240x2 (115.2 KB) sprite won't
// fit the largest contiguous heap block the framework leaves (~114.7 KB). A
// half-height 16-bit sprite is only 57.6 KB and fits with wide margin, so we
// keep smooth colour and render each full-screen scene in two vertical bands.
//
// For each band we clear the buffer, shift the sprite's drawing datum by
// -band*bandH (so screen rows [band*bandH .. +bandH-1] land in the buffer via
// the viewport), invoke the scene renderer, then push the band to its panel
// row. `render` draws using normal 0..239 screen coordinates and must not call
// fillSprite()/pushSprite() itself.
//
// Kept in a header (not main.ino) because the Arduino .ino auto-prototype
// generator mangles template functions.
template <typename F>
static inline void renderBands(TFT_eSprite& spr, int16_t bandH, uint16_t bg,
                               F&& render) {
  for (int band = 0; band < 2; band++) {
    spr.resetViewport();
    spr.fillSprite(bg);                                    // fast memset clear
    spr.setViewport(0, -band * bandH, spr.width(), 2 * bandH, true);
    render();
    spr.resetViewport();
    spr.pushSprite(0, band * bandH);
  }
}

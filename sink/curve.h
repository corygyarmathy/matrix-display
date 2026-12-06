// The renderer's values are in the terms of the HUB75 Bonnet's library: an
// 8-bit value went through the CIE1931 lightness curve to light, which has a
// straight toe near black. The ColorLight card instead takes each 8-bit value
// through its own gamma (LEDVision's Gamma Value, 3.0 on rpi01), which has
// none. Sent unchanged, the art's dark colours come out many times dimmer
// than they were drawn: (4, 2, 12) is about 450× dimmer, mostly below the
// card's darkest level, and the night shifts to pure blue.
//
// The table maps a renderer value to the card value that makes the same light,
// both at 16 bits, so the rounding after it is in the card's terms. The 16
// bits matter: between the renderer's 8-bit 0 and 1 lie about 19 of the
// card's 8-bit steps.

#ifndef MATRIX_DISPLAY_SINK_CURVE_H
#define MATRIX_DISPLAY_SINK_CURVE_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sink {

// The fraction of full light the Bonnet's library made of `value` (0–65535,
// that is its 8-bit input × 257), by CIE1931.
double CieLight(uint16_t value);

// 65536 entries: for each renderer value, the 16-bit card value whose light,
// through `card_gamma`, is CieLight's. Monotonic, from 0 to 65535.
std::vector<uint16_t> CieToCardTable(double card_gamma);

// Replaces each of `n` values with table[value].
void ApplyTable(const std::vector<uint16_t> &table, uint16_t *values, size_t n);

} // namespace sink

#endif

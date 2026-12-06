#include "curve.h"

#include <algorithm>
#include <cmath>

namespace sink {

double CieLight(uint16_t value) {
  // As rpi-rgb-led-matrix's lib/framebuffer.cc: lightness L* from 0 to 100.
  const double l = value * 100.0 / 65535.0;
  if (l <= 8) {
    return l / 902.3;
  }
  const double t = (l + 16) / 116;
  return t * t * t;
}

std::vector<uint16_t> CieToCardTable(double card_gamma) {
  std::vector<uint16_t> table(65536);
  uint16_t floor = 0;
  for (size_t i = 0; i < table.size(); ++i) {
    const double light = CieLight(static_cast<uint16_t>(i));
    const double card = 65535.0 * std::pow(light, 1 / card_gamma);
    const auto v = static_cast<uint16_t>(std::lround(std::fmin(card, 65535.0)));
    // The library's toe (902.3) meets the cube about 0.1% high at L* 8, so
    // the light dips just past it: hold the level rather than step back.
    floor = std::max(floor, v);
    table[i] = floor;
  }
  return table;
}

void ApplyTable(const std::vector<uint16_t> &table, uint16_t *values,
                size_t n) {
  for (size_t i = 0; i < n; ++i) {
    values[i] = table[values[i]];
  }
}

} // namespace sink

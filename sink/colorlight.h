// The raw Ethernet packets a ColorLight receiver card (5A-75B and kin) takes.
// The protocol is undocumented; this follows the reverse-engineered one that
// FPP's ColorLight-5a-75 output sends, which works with these cards:
// https://github.com/FalconChristmas/fpp/blob/master/src/channeloutput/ColorLight-5a-75.cpp
//
// Every packet goes to 11:22:33:44:55:66 from 22:22:33:44:55:66, and its
// type is in byte 12, where an EtherType would be:
//
//   0x55  a row, or part of one: bytes 13–14 the row, 15–16 the first pixel,
//         17–18 the pixel count (all big-endian), then 0x08 0x88, then the
//         pixels, three bytes each, at most 497 a packet.
//   0x0A  brightness, 77 bytes long.
//   0x01  show the rows sent so far ("sync"), 112 bytes long.
//
// The card's own coordinates are the cabinet LEDVision configures. With one
// panel on each HUB75 port, J1 drives the top rows, J2 the next, and so on, so
// four 64 × 64 panels are a cabinet 64 wide and 256 tall. Layout maps the
// panels' strip onto that, in whatever order the panels hang.

#ifndef MATRIX_DISPLAY_SINK_COLORLIGHT_H
#define MATRIX_DISPLAY_SINK_COLORLIGHT_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sink {
namespace colorlight {

constexpr size_t kRowHeaderSize = 21;
constexpr int kMaxPixelsPerPacket = 497;
constexpr size_t kBrightnessSize = 77;
constexpr size_t kSyncSize = 112;

// The panels, side by side in a row, each on its own port.
struct Layout {
  int panel_width = 64;
  int panel_height = 64;
  int panels = 4;
  // The card's panel at each position, left to right, where 0 is J1's: what
  // the panels show, left to right, with no order given. Empty is J1, J2, …
  std::vector<int> order;

  // The strip, as the renderer sees it.
  int width() const { return panel_width * panels; }
  int height() const { return panel_height; }
  // The card's cabinet.
  int card_columns() const { return panel_width; }
  int card_rows() const { return panel_height * panels; }

  // Whether the card can address it, or else why not.
  const char *Check() const;

  // The strip's panel that the card's panel `slot` shows (both from 0).
  int PanelOnSlot(int slot) const;
};

void EncodeBrightness(uint8_t brightness, uint8_t out[kBrightnessSize]);
void EncodeSync(uint8_t brightness, uint8_t out[kSyncSize]);

// Writes the 21-byte header of a row packet carrying `count` pixels of card
// row `row`, starting at column `first`.
void EncodeRowHeader(int row, int first, int count,
                     uint8_t out[kRowHeaderSize]);

// The row packets of a whole frame, rebuilt in place for each frame.
class FrameEncoder {
public:
  explicit FrameEncoder(const Layout &layout);

  // Fills every packet's pixels from `rgb`: width × height × 3 bytes, rows top
  // to bottom, in the strip's coordinates.
  void Encode(const uint8_t *rgb);

  size_t packets() const { return offsets_.size(); }
  const uint8_t *packet(size_t i) const { return &buffer_[offsets_[i]]; }
  size_t packet_size(size_t i) const {
    return kRowHeaderSize + 3 * static_cast<size_t>(counts_[i]);
  }

private:
  const Layout layout_;
  std::vector<uint8_t> buffer_;
  // Each packet's start in buffer_, its card row, first column and count.
  std::vector<size_t> offsets_;
  std::vector<int> rows_, firsts_, counts_;
};

} // namespace colorlight
} // namespace sink

#endif

#include "colorlight.h"

#include <algorithm>
#include <cstring>

namespace sink {
namespace colorlight {
namespace {

constexpr uint8_t kDestination[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
constexpr uint8_t kSource[6] = {0x22, 0x22, 0x33, 0x44, 0x55, 0x66};

void EncodeAddresses(uint8_t *out) {
  std::memcpy(out, kDestination, 6);
  std::memcpy(out + 6, kSource, 6);
}

} // namespace

const char *Layout::Check() const {
  if (panel_width <= 0 || panel_height <= 0 || panels <= 0) {
    return "the panels' size and count must be positive";
  }
  if (!order.empty()) {
    const char *const not_permutation =
        "the panel order must name every panel once";
    if (order.size() != static_cast<size_t>(panels)) {
      return not_permutation;
    }
    std::vector<bool> seen(order.size());
    for (const int slot : order) {
      if (slot < 0 || slot >= panels || seen[static_cast<size_t>(slot)]) {
        return not_permutation;
      }
      seen[static_cast<size_t>(slot)] = true;
    }
  }
  // Rows and columns are 16 bits on the wire.
  if (card_rows() > 0xffff || card_columns() > 0xffff) {
    return "the cabinet is too big for the protocol";
  }
  return nullptr;
}

int Layout::PanelOnSlot(int slot) const {
  if (order.empty()) {
    return slot;
  }
  return static_cast<int>(std::find(order.begin(), order.end(), slot) -
                          order.begin());
}

void EncodeBrightness(uint8_t brightness, uint8_t out[kBrightnessSize]) {
  std::memset(out, 0, kBrightnessSize);
  EncodeAddresses(out);
  out[12] = 0x0a;
  out[13] = brightness;
  out[14] = brightness;
  out[15] = brightness;
  out[16] = 0xff;
}

void EncodeSync(uint8_t brightness, uint8_t out[kSyncSize]) {
  std::memset(out, 0, kSyncSize);
  EncodeAddresses(out);
  out[12] = 0x01;
  out[13] = 0x07;
  out[35] = brightness;
  out[36] = 0x05;
  out[38] = brightness;
  out[39] = brightness;
  out[40] = brightness;
}

void EncodeRowHeader(int row, int first, int count,
                     uint8_t out[kRowHeaderSize]) {
  EncodeAddresses(out);
  out[12] = 0x55;
  out[13] = static_cast<uint8_t>(row >> 8);
  out[14] = static_cast<uint8_t>(row);
  out[15] = static_cast<uint8_t>(first >> 8);
  out[16] = static_cast<uint8_t>(first);
  out[17] = static_cast<uint8_t>(count >> 8);
  out[18] = static_cast<uint8_t>(count);
  out[19] = 0x08;
  out[20] = 0x88;
}

FrameEncoder::FrameEncoder(const Layout &layout) : layout_(layout) {
  const int columns = layout_.card_columns();
  size_t size = 0;
  for (int row = 0; row < layout_.card_rows(); ++row) {
    for (int first = 0; first < columns; first += kMaxPixelsPerPacket) {
      const int count = std::min(kMaxPixelsPerPacket, columns - first);
      offsets_.push_back(size);
      rows_.push_back(row);
      firsts_.push_back(first);
      counts_.push_back(count);
      size += kRowHeaderSize + 3 * static_cast<size_t>(count);
    }
  }
  buffer_.resize(size);
  // The headers never change; Encode only writes pixels.
  for (size_t i = 0; i < offsets_.size(); ++i) {
    EncodeRowHeader(rows_[i], firsts_[i], counts_[i], &buffer_[offsets_[i]]);
  }
}

void FrameEncoder::Encode(const uint8_t *rgb) {
  const size_t width = static_cast<size_t>(layout_.width());
  for (size_t i = 0; i < offsets_.size(); ++i) {
    const int row = rows_[i];
    const int slot = row / layout_.panel_height; // J1 is 0.
    const int y = row % layout_.panel_height;
    const int panel = layout_.PanelOnSlot(slot);
    const size_t x = static_cast<size_t>(panel) * layout_.panel_width +
                     static_cast<size_t>(firsts_[i]);
    const uint8_t *from = rgb + 3 * (static_cast<size_t>(y) * width + x);
    std::memcpy(&buffer_[offsets_[i] + kRowHeaderSize], from,
                3 * static_cast<size_t>(counts_[i]));
  }
}

} // namespace colorlight
} // namespace sink

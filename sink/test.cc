// Unit tests for the sink, run by `make check`. The Go test in
// internal/sinkproto covers the other end, against matrix-display-sink-fake.

#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <random>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

#include "colorlight.h"
#include "curve.h"
#include "dither.h"
#include "fake_display.h"
#include "protocol.h"
#include "sink.h"

namespace {

int failures = 0;

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__,    \
                   #cond);                                                     \
      ++failures;                                                              \
    }                                                                          \
  } while (0)

using sink::ParseResult;

// PROTOCOL.md's example: 2 × 1, sequence 5, (65535, 0, 0) and (1, 2, 3).
const std::vector<uint8_t> kExample = {
    0x4d, 0x44, 0x53, 0x46, 0x01, 0x00, 0x00, 0x00, 0x05, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0x00, 0x00,
    0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00,
};

// PROTOCOL.md's panel message example: 256 × 64.
const std::vector<uint8_t> kPanelExample = {
    0x4d, 0x44, 0x53, 0x46, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x01, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
};

ParseResult Parse(const std::vector<uint8_t> &message, int width, int height,
                  sink::Header *header) {
  return sink::ParseFrame(message.data(), message.size(), width, height,
                          header);
}

// A whole message, as the Go writer would build it.
std::vector<uint8_t> Encode(uint64_t sequence,
                            const std::vector<uint16_t> &pixels,
                            uint32_t version = sink::kVersion) {
  std::vector<uint8_t> out(sink::kMagic, sink::kMagic + 4);
  for (int i = 0; i < 4; ++i) {
    out.push_back(static_cast<uint8_t>(version >> (8 * i)));
  }
  for (int i = 0; i < 8; ++i) {
    out.push_back(static_cast<uint8_t>(sequence >> (8 * i)));
  }
  for (uint16_t v : pixels) {
    out.push_back(static_cast<uint8_t>(v));
    out.push_back(static_cast<uint8_t>(v >> 8));
  }
  return out;
}

void TestParseGoodFrame() {
  sink::Header header{};
  CHECK(Parse(kExample, 2, 1, &header) == ParseResult::kOk);
  CHECK(header.version == 1);
  CHECK(header.sequence == 5);
  uint16_t pixels[6];
  sink::DecodePixels(kExample.data() + sink::kHeaderSize, 6, pixels);
  const uint16_t want[6] = {65535, 0, 0, 1, 2, 3};
  CHECK(std::memcmp(pixels, want, sizeof want) == 0);
  CHECK(Encode(5, {65535, 0, 0, 1, 2, 3}) == kExample);
}

void TestEncodePanel() {
  std::vector<uint8_t> panel(sink::kPanelMessageSize);
  sink::EncodePanel(256, 64, panel.data());
  CHECK(panel == kPanelExample);
}

void TestParseShortFrame() {
  sink::Header header{};
  for (size_t n : {size_t{0}, size_t{4}, sink::kHeaderSize - 1}) {
    const std::vector<uint8_t> message(kExample.begin(), kExample.begin() + n);
    CHECK(Parse(message, 2, 1, &header) == ParseResult::kShort);
  }
}

void TestParseBadMagic() {
  sink::Header header{};
  std::vector<uint8_t> message = kExample;
  message[0] = 'X';
  CHECK(Parse(message, 2, 1, &header) == ParseResult::kBadMagic);
}

void TestParseWrongVersion() {
  sink::Header header{};
  for (uint32_t version : {0u, 2u, 0x01000000u}) {
    const auto message = Encode(5, {65535, 0, 0, 1, 2, 3}, version);
    CHECK(Parse(message, 2, 1, &header) == ParseResult::kBadVersion);
    CHECK(header.version == version);
  }
}

void TestParseWrongSize() {
  sink::Header header{};
  std::vector<uint8_t> shorter(kExample.begin(), kExample.end() - 1);
  CHECK(Parse(shorter, 2, 1, &header) == ParseResult::kBadSize);
  std::vector<uint8_t> longer = kExample;
  longer.push_back(0);
  CHECK(Parse(longer, 2, 1, &header) == ParseResult::kBadSize);
  std::vector<uint8_t> header_only(kExample.begin(),
                                   kExample.begin() + sink::kHeaderSize);
  CHECK(Parse(header_only, 2, 1, &header) == ParseResult::kBadSize);
  // The right size for 1 × 2, the wrong panels.
  CHECK(Parse(kExample, 1, 1, &header) == ParseResult::kBadSize);
  CHECK(Parse(kExample, 1, 2, &header) == ParseResult::kOk);
}

// Over N refreshes, each output averages to its input within 1/N.
void TestDitherAverages() {
  std::mt19937 random(42);
  std::vector<uint16_t> in(3000);
  for (uint16_t &v : in) {
    v = static_cast<uint16_t>(random());
  }
  in[0] = 0;
  in[1] = 65535;
  in[2] = 1;
  in[3] = 256;
  for (int n : {1, 2, 7, 100, 1000}) {
    sink::Ditherer ditherer(in.size(), /*seed=*/n);
    std::vector<uint64_t> sums(in.size());
    std::vector<uint8_t> out(in.size());
    for (int step = 0; step < n; ++step) {
      ditherer.Step(in.data(), sink::kFullGain, out.data());
      for (size_t i = 0; i < in.size(); ++i) {
        sums[i] += out[i];
      }
    }
    int bad = 0;
    for (size_t i = 0; i < in.size(); ++i) {
      const double average = static_cast<double>(sums[i]) / n;
      if (std::fabs(average - in[i] / 257.0) >= 1.0 / n) {
        ++bad;
      }
    }
    CHECK(bad == 0);
  }
}

// A value that 8 bits can show exactly is shown exactly, every refresh.
void TestDitherExactValues() {
  std::vector<uint16_t> in(256 * 3);
  for (size_t i = 0; i < in.size(); ++i) {
    in[i] = static_cast<uint16_t>((i % 256) * 257);
  }
  for (uint64_t seed : {0ull, 1ull, 12345ull}) {
    sink::Ditherer ditherer(in.size(), seed);
    std::vector<uint8_t> out(in.size());
    int bad = 0;
    for (int step = 0; step < 50; ++step) {
      ditherer.Step(in.data(), sink::kFullGain, out.data());
      for (size_t i = 0; i < in.size(); ++i) {
        bad += out[i] != i % 256;
      }
    }
    CHECK(bad == 0);
  }
}

// Different pixels of the same colour don't all step on the same refresh.
void TestDitherPhasesDiffer() {
  const std::vector<uint16_t> in(300, 128); // Half of one step.
  sink::Ditherer ditherer(in.size(), /*seed=*/7);
  std::vector<uint8_t> out(in.size());
  ditherer.Step(in.data(), sink::kFullGain, out.data());
  int lit = 0;
  for (uint8_t v : out) {
    lit += v;
  }
  CHECK(lit > 50 && lit < 250);
}

void TestDitherGain() {
  const std::vector<uint16_t> in(30, 65535);
  sink::Ditherer ditherer(in.size(), /*seed=*/3);
  std::vector<uint8_t> out(in.size());
  ditherer.Step(in.data(), 0, out.data());
  CHECK(out == std::vector<uint8_t>(in.size(), 0));

  // At half gain, 65535 averages to 127.5.
  const int n = 100;
  uint64_t sum = 0;
  for (int step = 0; step < n; ++step) {
    ditherer.Step(in.data(), sink::kFullGain / 2, out.data());
    sum += out[0];
  }
  CHECK(std::fabs(static_cast<double>(sum) / n - 127.5) < 0.02);
}

void TestRound() {
  const std::vector<uint16_t> in = {0, 128, 129, 257 * 10 + 100, 65535};
  std::vector<uint8_t> out(in.size());
  for (int step = 0; step < 3; ++step) {
    sink::Round(in.data(), in.size(), sink::kFullGain, out.data());
    CHECK((out == std::vector<uint8_t>{0, 0, 1, 10, 255}));
  }
  // Half of 65535 is 32767, which is 127.5 steps less a little.
  sink::Round(in.data(), in.size(), sink::kFullGain / 2, out.data());
  CHECK(out[4] == 127);
}

// --- The curve from the renderer's terms to the card's.

void TestCieLight() {
  CHECK(sink::CieLight(0) == 0);
  CHECK(std::fabs(sink::CieLight(65535) - 1) < 1e-12);
  // The toe: an 8-bit 1 is L* 0.39, about 0.9 levels of the Bonnet's 2047.
  CHECK(std::fabs(sink::CieLight(257) * 2047 - 0.89) < 0.01);
  // Above L* 8, the cube: an 8-bit 40 is about 41.7 levels.
  CHECK(std::fabs(sink::CieLight(40 * 257) * 2047 - 41.7) < 0.1);
}

void TestCurveEnds() {
  for (double gamma : {1.0, 2.2, 3.0, 4.0}) {
    const std::vector<uint16_t> table = sink::CieToCardTable(gamma);
    CHECK(table.size() == 65536);
    CHECK(table.front() == 0);
    CHECK(table.back() == 65535);
    int falls = 0;
    for (size_t i = 1; i < table.size(); ++i) {
      falls += table[i] < table[i - 1];
    }
    CHECK(falls == 0);
  }
}

// Each value makes the same light on the card, through its gamma, as it did
// on the Bonnet.
void TestCurveKeepsLight() {
  for (double gamma : {1.0, 3.0}) {
    const std::vector<uint16_t> table = sink::CieToCardTable(gamma);
    int bad = 0;
    for (int v8 = 1; v8 <= 255; ++v8) {
      const uint16_t v = static_cast<uint16_t>(v8 * 257);
      const double exact = 65535 * std::pow(sink::CieLight(v), 1 / gamma);
      bad += std::fabs(table[v] - exact) > 0.5;
    }
    CHECK(bad == 0);
  }
}

// The night palette's darkest, (4, 2, 12), lands on real card levels at gamma
// 3, where unmapped it is below the card's darkest (an 8-bit 13).
void TestCurveNight() {
  const std::vector<uint16_t> table = sink::CieToCardTable(3.0);
  CHECK(std::fabs(table[4 * 257] / 257.0 - 30.66) < 0.05);
  CHECK(std::fabs(table[2 * 257] / 257.0 - 24.34) < 0.05);
  CHECK(std::fabs(table[12 * 257] / 257.0 - 44.22) < 0.05);
}

// --- ColorLight packets, against the bytes FPP sends.

namespace colorlight = sink::colorlight;

const std::vector<uint8_t> kAddresses = {
    0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x22, 0x22, 0x33, 0x44, 0x55, 0x66,
};

std::vector<uint8_t> WithAddresses(std::vector<uint8_t> rest) {
  std::vector<uint8_t> out = kAddresses;
  out.insert(out.end(), rest.begin(), rest.end());
  return out;
}

void TestColorLightRowHeader() {
  std::vector<uint8_t> header(colorlight::kRowHeaderSize);
  // Row 300, pixels 497 onwards, 3 of them.
  colorlight::EncodeRowHeader(300, 497, 3, header.data());
  CHECK(header ==
        WithAddresses({0x55, 0x01, 0x2c, 0x01, 0xf1, 0x00, 0x03, 0x08, 0x88}));
}

void TestColorLightBrightness() {
  std::vector<uint8_t> packet(colorlight::kBrightnessSize);
  colorlight::EncodeBrightness(0xff, packet.data());
  std::vector<uint8_t> want = WithAddresses({0x0a, 0xff, 0xff, 0xff, 0xff});
  want.resize(colorlight::kBrightnessSize);
  CHECK(packet == want);
}

void TestColorLightSync() {
  std::vector<uint8_t> packet(colorlight::kSyncSize);
  colorlight::EncodeSync(0x80, packet.data());
  std::vector<uint8_t> want(colorlight::kSyncSize);
  std::memcpy(want.data(), kAddresses.data(), kAddresses.size());
  want[12] = 0x01;
  want[13] = 0x07;
  want[35] = 0x80;
  want[36] = 0x05;
  want[38] = 0x80;
  want[39] = 0x80;
  want[40] = 0x80;
  CHECK(packet == want);
}

void TestColorLightLayoutCheck() {
  colorlight::Layout layout;
  CHECK(layout.Check() == nullptr);
  CHECK(layout.width() == 256 && layout.height() == 64);
  CHECK(layout.card_columns() == 64 && layout.card_rows() == 256);
  layout.panels = 0;
  CHECK(layout.Check() != nullptr);

  // The order is a permutation of the card's panels, one per position.
  colorlight::Layout ordered;
  ordered.order = {2, 0, 3, 1};
  CHECK(ordered.Check() == nullptr);
  ordered.order = {2, 0, 3};
  CHECK(ordered.Check() != nullptr);
  ordered.order = {2, 0, 3, 3};
  CHECK(ordered.Check() != nullptr);
  ordered.order = {2, 0, 3, 4};
  CHECK(ordered.Check() != nullptr);
}

// A strip of panels whose pixels each hold their own strip coordinates.
std::vector<uint8_t> CoordinateFrame(const colorlight::Layout &layout) {
  std::vector<uint8_t> rgb;
  for (int y = 0; y < layout.height(); ++y) {
    for (int x = 0; x < layout.width(); ++x) {
      rgb.push_back(static_cast<uint8_t>(x));
      rgb.push_back(static_cast<uint8_t>(y));
      rgb.push_back(static_cast<uint8_t>(x >> 8));
    }
  }
  return rgb;
}

int Big16(const uint8_t *p) { return p[0] << 8 | p[1]; }

// Each card row's pixels come from the strip's panel that `panel_of_slot`
// names for that row's port (J1 is slot 0).
void CheckLayout(const colorlight::Layout &layout,
                 const std::vector<int> &panel_of_slot) {
  colorlight::FrameEncoder encoder(layout);
  encoder.Encode(CoordinateFrame(layout).data());
  size_t pixels = 0;
  int bad = 0;
  for (size_t i = 0; i < encoder.packets(); ++i) {
    const uint8_t *packet = encoder.packet(i);
    bad += packet[12] != 0x55;
    const int row = Big16(packet + 13);
    const int first = Big16(packet + 15);
    const int count = Big16(packet + 17);
    bad += count > colorlight::kMaxPixelsPerPacket;
    bad += encoder.packet_size(i) !=
           colorlight::kRowHeaderSize + 3 * static_cast<size_t>(count);
    const int slot = row / layout.panel_height;
    const int panel = panel_of_slot[static_cast<size_t>(slot)];
    for (int c = 0; c < count; ++c) {
      const uint8_t *p = packet + colorlight::kRowHeaderSize + 3 * c;
      const int x = panel * layout.panel_width + first + c;
      bad += p[0] != static_cast<uint8_t>(x);
      bad += p[1] != static_cast<uint8_t>(row % layout.panel_height);
      bad += p[2] != static_cast<uint8_t>(x >> 8);
    }
    pixels += static_cast<size_t>(count);
  }
  CHECK(bad == 0);
  CHECK(pixels == static_cast<size_t>(layout.width()) * layout.height());
}

void TestColorLightLayout() {
  colorlight::Layout layout; // rpi01: 4 × 64 × 64.
  CheckLayout(layout, {0, 1, 2, 3});
  {
    colorlight::FrameEncoder encoder(layout);
    CHECK(encoder.packets() == 256);
  }
  // J1's panel rightmost.
  layout.order = {3, 2, 1, 0};
  CheckLayout(layout, {3, 2, 1, 0});
  // Left to right: J3's panel, J1's, J4's, J2's. J1 shows the strip's
  // second panel, J2 its fourth, J3 its first, J4 its third.
  layout.order = {2, 0, 3, 1};
  CheckLayout(layout, {1, 3, 0, 2});

  // Rows wider than a packet are split.
  colorlight::Layout wide;
  wide.panel_width = 600;
  wide.panel_height = 2;
  wide.panels = 2;
  CheckLayout(wide, {0, 1});
  colorlight::FrameEncoder encoder(wide);
  CHECK(encoder.packets() == 8);
  CHECK(Big16(encoder.packet(1) + 15) == 497);
  CHECK(Big16(encoder.packet(1) + 17) == 103);
}

// --- The refresh loop, over real sockets with a fake display.

using Clock = sink::Sink::Clock;
using std::chrono::milliseconds;

constexpr int kWidth = 4, kHeight = 2;

// A listening socket in the abstract namespace, so nothing touches the disk.
int Listen(sockaddr_un *address) {
  static int counter = 0;
  *address = {};
  address->sun_family = AF_UNIX;
  const std::string name = "matrix-display-sink-test-" +
                           std::to_string(getpid()) + "-" +
                           std::to_string(counter++);
  std::memcpy(address->sun_path + 1, name.data(), name.size());
  const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK, 0);
  const socklen_t length =
      static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name.size());
  if (fd < 0 || bind(fd, reinterpret_cast<sockaddr *>(address), length) != 0 ||
      listen(fd, 4) != 0) {
    std::perror("listen");
    std::exit(1);
  }
  return fd;
}

int Connect(const sockaddr_un &address) {
  const int fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
  const size_t name_length = std::strlen(address.sun_path + 1);
  const socklen_t length =
      static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name_length);
  if (fd < 0 ||
      connect(fd, reinterpret_cast<const sockaddr *>(&address), length) != 0) {
    std::perror("connect");
    std::exit(1);
  }
  return fd;
}

void Send(int fd, const std::vector<uint8_t> &message) {
  if (send(fd, message.data(), message.size(), 0) !=
      static_cast<ssize_t>(message.size())) {
    std::perror("send");
    std::exit(1);
  }
}

// A frame of one 8-bit-exact colour, so the dithered output is exact too.
std::vector<uint8_t> Solid(uint64_t sequence, uint8_t level) {
  return Encode(sequence,
                std::vector<uint16_t>(kWidth * kHeight * 3,
                                      static_cast<uint16_t>(level * 257)));
}

bool Shows(const sink::FakeDisplay &display, uint8_t level) {
  for (uint8_t v : display.shown()) {
    if (v != level) {
      return false;
    }
  }
  return true;
}

// Reads the panel message the sink sends on connecting.
std::vector<uint8_t> ReceivePanel(int fd) {
  std::vector<uint8_t> panel(sink::kPanelMessageSize + 1);
  const ssize_t n = recv(fd, panel.data(), panel.size(), MSG_DONTWAIT);
  panel.resize(n < 0 ? 0 : static_cast<size_t>(n));
  return panel;
}

// Collects what is written to stderr while it lives.
class CaptureStderr {
public:
  CaptureStderr() {
    std::fflush(stderr);
    saved_ = dup(STDERR_FILENO);
    if (pipe2(pipe_, O_NONBLOCK) != 0) {
      std::perror("pipe2");
      std::exit(1);
    }
    dup2(pipe_[1], STDERR_FILENO);
  }
  ~CaptureStderr() {
    Take();
    dup2(saved_, STDERR_FILENO);
    close(saved_);
    close(pipe_[0]);
    close(pipe_[1]);
  }
  // What was written since the last call.
  std::string Take() {
    std::fflush(stderr);
    std::string out;
    char buf[256];
    ssize_t n;
    while ((n = read(pipe_[0], buf, sizeof buf)) > 0) {
      out.append(buf, static_cast<size_t>(n));
    }
    return out;
  }

private:
  int saved_;
  int pipe_[2];
};

double MeanShown(const sink::FakeDisplay &display) {
  double sum = 0;
  for (uint8_t v : display.shown()) {
    sum += v;
  }
  return sum / display.shown().size();
}

struct Fixture {
  sockaddr_un address;
  sink::FakeDisplay display{kWidth, kHeight};
  sink::Sink sink;
  Clock::time_point t0 = Clock::now();
  std::vector<std::vector<uint8_t>> observed;

  explicit Fixture(sink::Config config = {})
      : sink(Listen(&address), &display, /*seed=*/9, std::move(config)) {
    sink.set_on_frame([this](const uint8_t *message, size_t length) {
      observed.emplace_back(message, message + length);
    });
  }
};

void TestSinkStartsBlank() {
  Fixture f;
  CHECK(!f.sink.Idle());
  f.sink.Refresh(f.t0);
  CHECK(f.display.shows() == 1);
  CHECK(Shows(f.display, 0));
  CHECK(f.sink.Idle());
  f.sink.Refresh(f.t0);
  CHECK(f.display.shows() == 1); // Nothing new to show.
}

void TestSinkSendsPanelSize() {
  Fixture f;
  const int client = Connect(f.address);
  f.sink.Refresh(f.t0);
  std::vector<uint8_t> want(sink::kPanelMessageSize);
  sink::EncodePanel(kWidth, kHeight, want.data());
  CHECK(ReceivePanel(client) == want);
  close(client);
}

void TestSinkShowsLatestFrame() {
  Fixture f;
  const int client = Connect(f.address);
  Send(client, Solid(0, 10));
  Send(client, Solid(1, 200));
  f.sink.Refresh(f.t0);
  CHECK(Shows(f.display, 200));
  CHECK(f.observed.size() == 2);
  CHECK(!f.observed.empty() && f.observed.back() == Solid(1, 200));
  // The same frame keeps showing, refresh after refresh.
  f.sink.Refresh(f.t0 + milliseconds{10});
  f.sink.Refresh(f.t0 + milliseconds{20});
  CHECK(f.display.shows() == 3);
  CHECK(Shows(f.display, 200));
  close(client);
}

void TestSinkDropsBadMessages() {
  Fixture f;
  const int client = Connect(f.address);
  Send(client, Solid(0, 50));
  f.sink.Refresh(f.t0);
  Send(client, Encode(1, std::vector<uint16_t>(kWidth * kHeight * 3, 65535),
                      /*version=*/2));
  Send(client,
       Encode(2, std::vector<uint16_t>(kWidth * kHeight * 3 + 3, 65535)));
  Send(client, std::vector<uint8_t>(8, 0xff));
  f.sink.Refresh(f.t0 + milliseconds{10});
  CHECK(Shows(f.display, 50));
  CHECK(f.observed.size() == 1);
  // An oversized message is dropped whole, not read as a truncated frame.
  std::vector<uint8_t> oversized = Solid(3, 99);
  oversized.resize(oversized.size() + 100);
  Send(client, oversized);
  f.sink.Refresh(f.t0 + milliseconds{20});
  CHECK(Shows(f.display, 50));
  // The connection survives them.
  Send(client, Solid(4, 60));
  f.sink.Refresh(f.t0 + milliseconds{30});
  CHECK(Shows(f.display, 60));
  close(client);
}

// The first bad message is logged at once, and the rest of a burst once the
// interval has passed, even when no more arrive.
void TestSinkLogsEveryDrop() {
  Fixture f;
  const int client = Connect(f.address);
  CaptureStderr captured;
  for (int i = 0; i < 3; ++i) {
    Send(client, std::vector<uint8_t>(8, 0xff));
  }
  f.sink.Refresh(f.t0);
  CHECK(captured.Take().find("dropped 3 bad message(s)") != std::string::npos);
  Send(client, std::vector<uint8_t>(8, 0xff));
  Send(client, std::vector<uint8_t>(9, 0xff));
  f.sink.Refresh(f.t0 + milliseconds{10});
  CHECK(captured.Take().find("dropped") == std::string::npos);
  f.sink.Refresh(f.t0 + std::chrono::seconds{5});
  const std::string later = captured.Take();
  CHECK(later.find("dropped 2 bad message(s)") != std::string::npos);
  CHECK(later.find("(9 bytes)") != std::string::npos);
  close(client);
}

// The curve maps each frame as it arrives; rounded, it shows the same every
// refresh.
void TestSinkMapsThroughCurve() {
  sink::Config config;
  config.curve = sink::CieToCardTable(3.0);
  config.dither = false;
  Fixture f(std::move(config));
  const int client = Connect(f.address);
  Send(client, Solid(0, 4));
  f.sink.Refresh(f.t0);
  CHECK(Shows(f.display, 31));
  f.sink.Refresh(f.t0 + milliseconds{10});
  CHECK(Shows(f.display, 31));
  Send(client, Solid(1, 255));
  f.sink.Refresh(f.t0 + milliseconds{20});
  CHECK(Shows(f.display, 255));
  Send(client, Solid(2, 0));
  f.sink.Refresh(f.t0 + milliseconds{30});
  CHECK(Shows(f.display, 0));
  close(client);
}

// Without dithering, a value between two steps rounds the same way every
// refresh; with it, both steps show.
void TestSinkRoundsWithoutDither() {
  const std::vector<uint16_t> between(kWidth * kHeight * 3, 257 * 10 + 100);
  for (bool dither : {false, true}) {
    sink::Config config;
    config.dither = dither;
    Fixture f(std::move(config));
    const int client = Connect(f.address);
    Send(client, Encode(0, between));
    bool saw[2] = {false, false};
    for (int step = 0; step < 20; ++step) {
      f.sink.Refresh(f.t0 + milliseconds{10 * step});
      for (uint8_t v : f.display.shown()) {
        CHECK(v == 10 || v == 11);
        saw[v == 11] = true;
      }
    }
    CHECK(saw[0]);
    CHECK(saw[1] == dither);
    close(client);
  }
}

void TestSinkFadesOnDisconnect() {
  sink::Config config;
  Fixture f;
  const int client = Connect(f.address);
  Send(client, Solid(0, 200));
  f.sink.Refresh(f.t0);
  close(client);
  const auto gone = f.t0 + milliseconds{100};
  f.sink.Refresh(gone);
  CHECK(Shows(f.display, 200));
  CHECK(!f.sink.Idle());

  // Halfway through the fade, about half as bright.
  f.sink.Refresh(gone + config.fade / 2);
  const double mean = MeanShown(f.display);
  CHECK(mean > 99 && mean < 101);

  f.sink.Refresh(gone + config.fade);
  CHECK(Shows(f.display, 0));
  CHECK(f.sink.Idle());
}

// The client's last frame and its disconnect arrive before the same refresh:
// the fade still starts at the disconnect, not a timeout after the frame.
void TestSinkFadesOnDisconnectAfterLastFrame() {
  sink::Config config;
  Fixture f;
  const int client = Connect(f.address);
  f.sink.Refresh(f.t0);
  CHECK(ReceivePanel(client).size() == sink::kPanelMessageSize);
  Send(client, Solid(0, 200));
  close(client);
  const auto gone = f.t0 + milliseconds{10};
  f.sink.Refresh(gone);
  CHECK(Shows(f.display, 200));
  f.sink.Refresh(gone + config.fade);
  CHECK(Shows(f.display, 0));
  CHECK(f.sink.Idle());
}

// A client that sends a frame and closes before the sink accepts it still has
// its frame shown, though the panel message can't reach it.
void TestSinkReadsClientThatAlreadyLeft() {
  Fixture f;
  const int client = Connect(f.address);
  Send(client, Solid(0, 70));
  close(client);
  f.sink.Refresh(f.t0);
  CHECK(Shows(f.display, 70));
}

void TestSinkFadesWhenClientStopsSending() {
  sink::Config config;
  Fixture f;
  const int client = Connect(f.address);
  Send(client, Solid(0, 200));
  f.sink.Refresh(f.t0);
  f.sink.Refresh(f.t0 + config.timeout);
  CHECK(Shows(f.display, 200));
  f.sink.Refresh(f.t0 + config.timeout + config.fade / 4);
  const double mean = MeanShown(f.display);
  CHECK(mean > 149 && mean < 151);

  // A new frame ends the fade.
  Send(client, Solid(1, 120));
  f.sink.Refresh(f.t0 + config.timeout + config.fade / 2);
  CHECK(Shows(f.display, 120));

  f.sink.Refresh(f.t0 + 3 * config.timeout + config.fade);
  CHECK(Shows(f.display, 0));
  CHECK(f.sink.Idle());
  close(client);
}

void TestSinkNewClientReplacesOld() {
  Fixture f;
  const int first = Connect(f.address);
  Send(first, Solid(0, 30));
  f.sink.Refresh(f.t0);
  const int second = Connect(f.address);
  f.sink.Refresh(f.t0 + milliseconds{10});

  // The sink closed the first connection, after its panel message.
  CHECK(ReceivePanel(first).size() == sink::kPanelMessageSize);
  uint8_t byte;
  CHECK(recv(first, &byte, 1, MSG_DONTWAIT) == 0);

  // The old frame stays up until the new client sends one.
  CHECK(Shows(f.display, 30));
  Send(second, Solid(0, 40));
  f.sink.Refresh(f.t0 + milliseconds{20});
  CHECK(Shows(f.display, 40));
  close(first);
  close(second);
}

} // namespace

int main() {
  TestParseGoodFrame();
  TestEncodePanel();
  TestParseShortFrame();
  TestParseBadMagic();
  TestParseWrongVersion();
  TestParseWrongSize();
  TestDitherAverages();
  TestDitherExactValues();
  TestDitherPhasesDiffer();
  TestDitherGain();
  TestRound();
  TestCieLight();
  TestCurveEnds();
  TestCurveKeepsLight();
  TestCurveNight();
  TestColorLightRowHeader();
  TestColorLightBrightness();
  TestColorLightSync();
  TestColorLightLayoutCheck();
  TestColorLightLayout();
  TestSinkStartsBlank();
  TestSinkSendsPanelSize();
  TestSinkShowsLatestFrame();
  TestSinkDropsBadMessages();
  TestSinkLogsEveryDrop();
  TestSinkMapsThroughCurve();
  TestSinkRoundsWithoutDither();
  TestSinkFadesOnDisconnect();
  TestSinkFadesOnDisconnectAfterLastFrame();
  TestSinkReadsClientThatAlreadyLeft();
  TestSinkFadesWhenClientStopsSending();
  TestSinkNewClientReplacesOld();
  if (failures > 0) {
    std::fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
  }
  std::fprintf(stderr, "all sink tests passed\n");
  return 0;
}

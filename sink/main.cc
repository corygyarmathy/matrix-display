// matrix-display-sink: the only process that touches the panels. It receives
// frames from the renderer over a unix socket that systemd passes it, and
// sends them to a ColorLight receiver card (5A-75B) over raw Ethernet.
// PROTOCOL.md describes what it receives, colorlight.h what it sends, and
// https://github.com/corygyarmathy/matrix-display/issues/5 the design.
//
// It needs CAP_NET_RAW, for the raw socket, and nothing else: systemd should
// run it as an unprivileged user with AmbientCapabilities=CAP_NET_RAW. It
// drops every capability once the socket is open. It never creates a unix
// socket.
//
//   matrix-display-sink --interface=end0 [--panel-width=64] [--panel-height=64]
//                       [--panels=4] [--panel-order=1,2,3,4]
//                       [--refresh-hz=100] [--card-gamma=3.0] [--no-curve]
//                       [--no-dither] [--stats]
//
// --card-gamma is the card's own (LEDVision's Gamma Value, CARD.md), which the
// sink maps the renderer's values onto (curve.h). --no-curve and --no-dither
// send the values unmapped, or rounded rather than dithered, to compare on the
// panels.

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <linux/capability.h>
#include <linux/if_packet.h>
#include <linux/sockios.h>
#include <net/if.h>
#include <random>
#include <string>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

#include "activation.h"
#include "colorlight.h"
#include "curve.h"
#include "signals.h"
#include "sink.h"

namespace {

using Clock = std::chrono::steady_clock;
namespace colorlight = sink::colorlight;

// Brightness is applied in the pixel values (PROTOCOL.md), so the card always
// runs at full.
constexpr uint8_t kCardBrightness = 0xff;
// FPP's defaults: let the rows leave the socket, for at most 20 ms, then wait
// half a millisecond more before telling the card to show them.
constexpr std::chrono::milliseconds kMaxDrain{20};
constexpr std::chrono::microseconds kSyncGap{500};
constexpr std::chrono::seconds kErrorLogInterval{5};

std::string ReadLine(const std::string &path) {
  std::ifstream file(path);
  std::string line;
  std::getline(file, line);
  return line;
}

// Warns about an interface the card won't hear, as far as sysfs can tell.
void CheckInterface(const char *interface) {
  const std::string dir = std::string("/sys/class/net/") + interface + "/";
  const std::string state = ReadLine(dir + "operstate");
  if (state != "up") {
    std::fprintf(stderr, "warning: %s is %s, not up: is the card connected?\n",
                 interface,
                 state.empty() ? "in an unknown state" : state.c_str());
  }
  const long speed = std::strtol(ReadLine(dir + "speed").c_str(), nullptr, 10);
  if (speed > 0 && speed < 1000) {
    std::fprintf(stderr,
                 "warning: %s links at %ld Mb/s; the card needs gigabit\n",
                 interface, speed);
  }
}

// A raw socket that sends on `interface` and receives nothing, or -1.
int OpenLink(const char *interface) {
  const unsigned index = if_nametoindex(interface);
  if (index == 0) {
    std::fprintf(stderr, "no interface %s: %s\n", interface,
                 std::strerror(errno));
    return -1;
  }
  // Protocol 0: the socket receives nothing.
  const int fd = socket(AF_PACKET, SOCK_RAW | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    std::fprintf(stderr,
                 "opening a raw socket: %s (the sink needs "
                 "CAP_NET_RAW)\n",
                 std::strerror(errno));
    return -1;
  }
  sockaddr_ll address = {};
  address.sll_family = AF_PACKET;
  address.sll_protocol = 0;
  address.sll_ifindex = static_cast<int>(index);
  if (bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof address) != 0) {
    std::fprintf(stderr, "binding to %s: %s\n", interface,
                 std::strerror(errno));
    close(fd);
    return -1;
  }
  // Room for a whole frame or more, so a frame goes out in one sendmmsg.
  // SO_SNDBUFFORCE needs CAP_NET_ADMIN; SO_SNDBUF is capped by wmem_max.
  const int buffer = 4 << 20;
  if (setsockopt(fd, SOL_SOCKET, SO_SNDBUFFORCE, &buffer, sizeof buffer) != 0) {
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buffer, sizeof buffer);
  }
  CheckInterface(interface);
  return fd;
}

// Gives up every capability, ambient ones included, for good.
bool DropCapabilities() {
  prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0);
  __user_cap_header_struct header = {_LINUX_CAPABILITY_VERSION_3, 0};
  __user_cap_data_struct data[2] = {};
  if (syscall(SYS_capset, &header, data) != 0) {
    std::fprintf(stderr, "dropping capabilities: %s\n", std::strerror(errno));
    return false;
  }
  if (geteuid() == 0) {
    std::fprintf(stderr, "warning: running as root; run as an unprivileged "
                         "user with CAP_NET_RAW instead\n");
  }
  return true;
}

// The panels, behind the card. Each Show sends a whole frame, then tells the
// card to show it, so frames never tear; there is no vsync to wait for, so
// Show paces itself to the refresh rate instead.
class ColorLightDisplay : public sink::Display {
public:
  ColorLightDisplay(int fd, const colorlight::Layout &layout,
                    Clock::duration period, bool stats)
      : fd_(fd), layout_(layout), period_(period), stats_(stats),
        encoder_(layout), messages_(encoder_.packets() + 1),
        iovecs_(messages_.size()), next_(Clock::now()) {
    colorlight::EncodeBrightness(kCardBrightness, brightness_);
    colorlight::EncodeSync(kCardBrightness, sync_);
    // The brightness first, then the rows; the encoder's packets never move.
    iovecs_[0] = {brightness_, sizeof brightness_};
    for (size_t i = 0; i < encoder_.packets(); ++i) {
      iovecs_[i + 1] = {const_cast<uint8_t *>(encoder_.packet(i)),
                        encoder_.packet_size(i)};
    }
    for (size_t i = 0; i < messages_.size(); ++i) {
      messages_[i] = {};
      messages_[i].msg_hdr.msg_iov = &iovecs_[i];
      messages_[i].msg_hdr.msg_iovlen = 1;
    }
  }
  ~ColorLightDisplay() override { close(fd_); }

  int width() const override { return layout_.width(); }
  int height() const override { return layout_.height(); }

  void Show(const uint8_t *rgb) override {
    encoder_.Encode(rgb);
    std::this_thread::sleep_until(next_);
    const auto start = Clock::now();
    if (SendRows()) {
      const auto sent = Clock::now();
      WaitForQueue();
      const auto drained = Clock::now();
      std::this_thread::sleep_for(kSyncGap);
      if (send(fd_, sync_, sizeof sync_, 0) < 0) {
        LogError("sending the sync packet");
      }
      if (stats_) {
        Count(start, sent, drained);
      }
    }
    next_ = std::max(next_ + period_, Clock::now());
  }

private:
  bool SendRows() {
    size_t sent = 0;
    while (sent < messages_.size()) {
      const int n = sendmmsg(fd_, &messages_[sent],
                             static_cast<unsigned>(messages_.size() - sent), 0);
      if (n < 0) {
        if (errno == EINTR) {
          continue;
        }
        LogError("sending a frame");
        return false;
      }
      sent += static_cast<size_t>(n);
    }
    return true;
  }

  // With --stats, every few seconds: how many frames went out, and where each
  // one's time went.
  void Count(Clock::time_point start, Clock::time_point sent,
             Clock::time_point drained) {
    using std::chrono::duration;
    const double send_ms = duration<double, std::milli>(sent - start).count();
    const double drain_ms =
        duration<double, std::milli>(drained - sent).count();
    ++stat_frames_;
    stat_send_max_ = std::max(stat_send_max_, send_ms);
    stat_drain_max_ = std::max(stat_drain_max_, drain_ms);
    stat_drain_total_ += drain_ms;
    if (drained - sent >= kMaxDrain) {
      ++stat_drain_timeouts_;
      int queued = 0;
      ioctl(fd_, SIOCOUTQ, &queued);
      stat_queued_ = queued;
    }
    const auto now = Clock::now();
    if (stat_since_ == Clock::time_point{}) {
      stat_since_ = now;
      return;
    }
    const double seconds = duration<double>(now - stat_since_).count();
    if (seconds < 5) {
      return;
    }
    std::fprintf(stderr,
                 "stats: %.1f frames/s; send max %.2f ms; drain mean %.2f "
                 "max %.2f ms, timed out %zu times (last left %d bytes)\n",
                 stat_frames_ / seconds, stat_send_max_,
                 stat_drain_total_ / stat_frames_, stat_drain_max_,
                 stat_drain_timeouts_, stat_queued_);
    stat_since_ = now;
    stat_frames_ = stat_drain_timeouts_ = 0;
    stat_send_max_ = stat_drain_max_ = stat_drain_total_ = 0;
    stat_queued_ = 0;
  }

  // Until the rows have left the socket, or kMaxDrain passes.
  void WaitForQueue() const {
    const auto deadline = Clock::now() + kMaxDrain;
    int queued = 0;
    while (ioctl(fd_, SIOCOUTQ, &queued) == 0 && queued > 0 &&
           Clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::microseconds{100});
    }
  }

  // A cable pulled mid-frame fails every refresh: log at most every few
  // seconds.
  void LogError(const char *what) {
    const int error = errno;
    ++errors_;
    const auto now = Clock::now();
    if (now < next_error_log_) {
      return;
    }
    std::fprintf(stderr, "%s: %s (%zu error(s) since the last log)\n", what,
                 std::strerror(error), errors_);
    errors_ = 0;
    next_error_log_ = now + kErrorLogInterval;
  }

  const int fd_;
  const colorlight::Layout layout_;
  const Clock::duration period_;
  const bool stats_;
  Clock::time_point stat_since_;
  size_t stat_frames_ = 0, stat_drain_timeouts_ = 0;
  double stat_send_max_ = 0, stat_drain_max_ = 0, stat_drain_total_ = 0;
  int stat_queued_ = 0;
  colorlight::FrameEncoder encoder_;
  uint8_t brightness_[colorlight::kBrightnessSize];
  uint8_t sync_[colorlight::kSyncSize];
  std::vector<mmsghdr> messages_;
  std::vector<iovec> iovecs_;
  Clock::time_point next_;
  size_t errors_ = 0;
  Clock::time_point next_error_log_;
};

struct Flags {
  const char *interface = nullptr;
  colorlight::Layout layout;
  int refresh_hz = 100;
  double card_gamma = 3.0;
  bool curve = true;
  bool dither = true;
  bool stats = false;
};

// Matches --name=value, and points *value at the value.
bool Flag(const char *arg, const char *name, const char **value) {
  const size_t n = std::strlen(name);
  if (std::strncmp(arg, name, n) != 0 || arg[n] != '=') {
    return false;
  }
  *value = arg + n + 1;
  return true;
}

bool PositiveInt(const char *s, int *out) {
  char *end;
  errno = 0;
  const long v = std::strtol(s, &end, 10);
  if (errno != 0 || *s == '\0' || *end != '\0' || v <= 0 || v > 1 << 16) {
    return false;
  }
  *out = static_cast<int>(v);
  return true;
}

// LEDVision offers gammas from 1 to 4; allow a little either side.
bool Gamma(const char *s, double *out) {
  char *end;
  errno = 0;
  const double v = std::strtod(s, &end);
  if (errno != 0 || *s == '\0' || *end != '\0' || !(v >= 0.5 && v <= 5)) {
    return false;
  }
  *out = v;
  return true;
}

// "3,1,4,2", the card's ports from J1 = 1, into {2, 0, 3, 1}. Layout::Check
// does the rest.
bool PanelOrder(const char *s, std::vector<int> *out) {
  out->clear();
  while (true) {
    char *end = nullptr;
    errno = 0;
    const long v = std::strtol(s, &end, 10);
    if (end == s || errno != 0 || v < 1 || v > 0xffff) {
      return false;
    }
    out->push_back(static_cast<int>(v - 1));
    if (*end == '\0') {
      return true;
    }
    if (*end != ',') {
      return false;
    }
    s = end + 1;
  }
}

bool ParseFlags(int argc, char *argv[], Flags *flags) {
  for (int i = 1; i < argc; ++i) {
    const char *arg = argv[i];
    const char *value = nullptr;
    bool ok = false;
    if (Flag(arg, "--interface", &value)) {
      flags->interface = value;
      ok = *value != '\0';
    } else if (Flag(arg, "--panel-width", &value)) {
      ok = PositiveInt(value, &flags->layout.panel_width);
    } else if (Flag(arg, "--panel-height", &value)) {
      ok = PositiveInt(value, &flags->layout.panel_height);
    } else if (Flag(arg, "--panels", &value)) {
      ok = PositiveInt(value, &flags->layout.panels);
    } else if (std::strcmp(arg, "--stats") == 0) {
      flags->stats = ok = true;
    } else if (std::strcmp(arg, "--no-curve") == 0) {
      flags->curve = false;
      ok = true;
    } else if (std::strcmp(arg, "--no-dither") == 0) {
      flags->dither = false;
      ok = true;
    } else if (Flag(arg, "--card-gamma", &value)) {
      ok = Gamma(value, &flags->card_gamma);
    } else if (Flag(arg, "--panel-order", &value)) {
      ok = PanelOrder(value, &flags->layout.order);
    } else if (Flag(arg, "--refresh-hz", &value)) {
      ok = PositiveInt(value, &flags->refresh_hz) && flags->refresh_hz <= 1000;
    } else {
      std::fprintf(stderr, "unknown argument %s\n", arg);
      return false;
    }
    if (!ok) {
      std::fprintf(stderr, "bad value in %s\n", arg);
      return false;
    }
  }
  if (flags->interface == nullptr) {
    std::fprintf(stderr, "--interface is required\n");
    return false;
  }
  if (const char *why = flags->layout.Check()) {
    std::fprintf(stderr, "%s\n", why);
    return false;
  }
  return true;
}

int Usage(const char *program) {
  std::fprintf(stderr,
               "usage: %s --interface=IF [--panel-width=64] "
               "[--panel-height=64] [--panels=4] [--panel-order=1,2,3,4] "
               "[--refresh-hz=100] [--card-gamma=3.0] [--no-curve] "
               "[--no-dither] [--stats]\n",
               program);
  return 2;
}

} // namespace

int main(int argc, char *argv[]) {
  Flags flags;
  if (!ParseFlags(argc, argv, &flags)) {
    return Usage(argv[0]);
  }

  const int listen_fd = sink::ListenFd();
  if (listen_fd < 0) {
    return 1;
  }
  const int link_fd = OpenLink(flags.interface);
  if (link_fd < 0) {
    return 1;
  }
  if (!DropCapabilities()) {
    return 1;
  }

  const volatile std::sig_atomic_t *stop = sink::StopOnSignals();

  const auto period =
      std::chrono::duration_cast<Clock::duration>(std::chrono::seconds{1}) /
      flags.refresh_hz;
  ColorLightDisplay display(link_fd, flags.layout, period, flags.stats);
  {
    std::random_device random;
    const uint64_t seed = uint64_t{random()} << 32 | random();
    sink::Config config;
    if (flags.curve) {
      config.curve = sink::CieToCardTable(flags.card_gamma);
    }
    config.dither = flags.dither;
    sink::Sink sink(listen_fd, &display, seed, std::move(config));
    char curve[48] = "unmapped";
    if (flags.curve) {
      std::snprintf(curve, sizeof curve, "mapped to the card's gamma %.2f",
                    flags.card_gamma);
    }
    std::fprintf(stderr,
                 "showing frames on %dx%d pixels through %s, as a %dx%d "
                 "cabinet, at %d Hz, %s, %s\n",
                 display.width(), display.height(), flags.interface,
                 flags.layout.card_columns(), flags.layout.card_rows(),
                 flags.refresh_hz, curve,
                 flags.dither ? "dithered" : "rounded");
    sink.Run(stop);
  }

  // Leave the panels black rather than on the last frame, whatever the card's
  // no-signal setting.
  const std::vector<uint8_t> black(
      static_cast<size_t>(display.width()) * display.height() * 3, 0);
  display.Show(black.data());
  return 0;
}

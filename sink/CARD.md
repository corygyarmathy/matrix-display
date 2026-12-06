# The receiver card's settings

The ColorLight 5A-75B keeps its own settings, which LEDVision writes to it
from a PC ("Save to Receivers"). Nothing in this repository writes them, so
this is the only record of them. These are rpi01's card, as set on
2026-12-06:

![LEDVision's Receiver Parameters tab](ledvision-receiver-parameters.png)

## Module

| Setting       | Value          |
| ------------- | -------------- |
| Module size   | 64 W × 32 H    |
| Scan mode     | 32 scan        |
| Driver IC     | Normal chip    |
| Decode IC     | 138 decoding   |
| Data polarity | Positive phase |
| OE polarity   | Low valid      |

A 64 × 64 panel is two 64 × 32 modules to the card, one on each of its HUB75
port's two data groups.

## Cabinet

| Setting     | Value              |
| ----------- | ------------------ |
| Width       | 64                 |
| Height      | 256                |
| Cascade     | From right to left |
| Split style | No split           |
| Data group  | Normal 16 groups   |

One panel on each of J1–J4: J1 drives the top 64 rows of the cabinet, J2 the
next, and so on. The sink lays the strip onto that (`--panel-order`, in
[colorlight.h](colorlight.h)).

## Performance

| Setting          | Value             |
| ---------------- | ----------------- |
| Refresh rate     | 1920 Hz           |
| Multiple         | Refresh × 32      |
| Gray level       | 8192              |
| Gray mode        | Balanced low gray |
| DCLK             | 15.6 MHz          |
| Display mode     | Gray-level first  |
| Blanking value   | 0 × 100 ns        |
| Brightness level | 8 (88%)           |
| Minimum OE       | 111.6 ns          |

The refresh rate is how often the card scans its frame buffer out to the
LEDs. It is not how many frames a second the card takes from the Pi, which is
much lower (see below).

## Advanced

| Setting          | Value               |
| ---------------- | ------------------- |
| Calibration mode | Disable             |
| Calibration      | From receivers      |
| No signal action | Keep the last frame |
| Input bit depth  | 8/10/12 bit         |
| Enable gradual   | Disable             |
| Gamma value      | 3.0                 |

## What the settings mean for the sink

- **No signal action** should be a black screen, so that a Pi that dies
  mid-frame doesn't leave a frame up. The sink sends black when it stops
  cleanly, but a crash or a pulled cable leaves the last frame.
- **Gamma 3.0 into 8192 grey levels.** The card maps each 8-bit input `v`
  to about `8191 × (v / 255)³` grey levels: an input of 10 is half a level, 13
  is one, 20 is four and 30 is thirteen. So inputs below about 13 are
  sub-level, and the card's "balanced low gray" mode has to fake them, while
  above that each 8-bit step is a big jump in light: 16% at an input of 20, 10% at
  30, 5% at 60.
- **The sink maps onto that gamma** (`--card-gamma`, 3.0 by default, which
  must match this setting). The renderer's values are in the Bonnet's terms,
  CIE1931 with a straight toe near black ([curve.h](curve.h)). Sent unmapped
  (`--no-curve`), the night field's darkest, (4, 2, 12), is about 450× dimmer
  than drawn and below the card's darkest level, and the night turns pure
  blue. Mapped, it is (31, 24, 44), on real levels. For the same light, each
  8-bit step near black is then about 3× finer than the Bonnet's (12% against
  44% at 0.1% of full), and about the same above 1%.
- **No dithering.** Mapped and rounded, the night art and the test pattern's
  3% gradient showed no banding on rpi01 (2026-12-06). Dithered, at the frame
  rate the card takes (see below), half the Bonnet's, they sparkled. So the
  sink rounds; `--dither` dithers instead, to try again at a higher frame
  rate.
- **Frame rate.** Frames start being skipped above about 50 a second, against
  the 98 the Bonnet was dithered at. A write-up of the protocol saw the same
  at about 60 ([hkubota, 2022](https://hkubota.wordpress.com/2022/01/31/winter-project-colorlight-5a-75b-protocol/)).
  Whether the limit is the card or the sink is open: `--stats` logs where
  each frame's time goes.
- **Input bit depth 8/10/12 bit** suggests the card can take more than 8 bits
  a channel, which would make each step finer still. The known packet
  format carries 8, and two header bytes in each row packet (`0x08 0x88`)
  are unexplained; whether either selects the depth is untested.

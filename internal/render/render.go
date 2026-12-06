// Package render computes the display's frames. Render is pure: the same
// time and State always give the same Frame, so the preview, tests and the
// live loop all see the same picture.
package render

import (
	"image"
	"maps"
	"time"

	"github.com/corygyarmathy/matrix-display/internal/sun"
)

// Frame is one picture for the sink, in the protocol's layout (see
// sinkproto.AppendFrame): rows top to bottom, each pixel red, green, blue,
// with 65535 as full brightness.
type Frame struct {
	Width, Height int
	Pix           []uint16
}

// At returns the pixel at (x, y).
func (f Frame) At(x, y int) [3]uint16 {
	p := f.Pix[3*(y*f.Width+x):]
	return [3]uint16{p[0], p[1], p[2]}
}

// RGBA64 returns the frame as an opaque image, at its full 16 bits.
func (f Frame) RGBA64() *image.RGBA64 {
	img := image.NewRGBA64(image.Rect(0, 0, f.Width, f.Height))
	for i := range f.Width * f.Height {
		o, p := img.Pix[8*i:8*i+8], f.Pix[3*i:3*i+3]
		o[0], o[1] = byte(p[0]>>8), byte(p[0])
		o[2], o[3] = byte(p[1]>>8), byte(p[1])
		o[4], o[5] = byte(p[2]>>8), byte(p[2])
		o[6], o[7] = 0xff, 0xff
	}
	return img
}

// State is what the sources know, as the renderer sees it for one frame.
// Sources replace its fields rather than change what they hold, so a copy
// made by Clone is a snapshot the render goroutine can read while the sources
// carry on.
//
// A field that holds memory (a map, a slice, a pointer, or a struct with one
// inside) must be copied in Clone, or the snapshot shares it with the sources
// and a source changing it in place races the renderer.
// TestStateCloneSharesNothing fails until Clone copies it.
type State struct {
	// Sources is each source's health, by name.
	Sources map[string]Health
}

// Clone returns a copy that shares no memory with s.
func (s State) Clone() State {
	s.Sources = maps.Clone(s.Sources)
	return s
}

// Health is how up to date one source is.
type Health struct {
	// LastOK is when the source last fetched successfully, or when it
	// started, if it never has.
	LastOK time.Time
	// StaleAfter is how long the source can go without a successful fetch
	// before the display says so.
	StaleAfter time.Duration
}

// Stale reports whether, at t, the source has gone too long without a
// successful fetch.
func (h Health) Stale(t time.Time) bool {
	return t.Sub(h.LastOK) > h.StaleAfter
}

// Renderer draws frames of one size, for one place, with one art.
type Renderer struct {
	Width, Height int
	Location      sun.Location
	// Art is how the art layer looks and moves: the zero Art is
	// DefaultArt, and a zero Ceiling or Reshape is DefaultArt's.
	Art Art
}

// scene is what every layer sees for one frame.
type scene struct {
	t     time.Time
	sun   sun.Position
	state State
}

// layer draws onto the canvas, over the layers before it.
type layer func(c *canvas, sc scene)

// Render draws the frame for time t and state s.
func (r Renderer) Render(t time.Time, s State) Frame {
	f := Frame{Width: r.Width, Height: r.Height, Pix: make([]uint16, r.Width*r.Height*3)}
	r.Live().RenderInto(f.Pix, t, s)
	return f
}

// Live draws frame after frame for a live loop, reusing its memory: where
// Render allocates two frames' worth on every call, Live allocates nothing
// after the first. It draws what Render draws. It is not safe for concurrent
// use.
type Live struct {
	r      Renderer
	c      *canvas
	layers []layer
}

// Live returns a Live that draws r's frames.
func (r Renderer) Live() *Live {
	return &Live{
		r: r,
		c: newCanvas(r.Width, r.Height),
		// The layers in the order they compose. The sun's position is
		// worked out first, into the scene. The presence fade (#8) will
		// come last, after the overlays.
		layers: []layer{
			newArtLayer(r.Art, r.Width, r.Height).draw,
			staleMarker,
		},
	}
}

// RenderInto draws the frame for time t and state s into pix, which holds
// Width × Height pixels in Frame's layout.
func (l *Live) RenderInto(pix []uint16, t time.Time, s State) {
	clear(l.c.pix)
	sc := scene{t: t, sun: sun.At(t, l.r.Location), state: s}
	for _, layer := range l.layers {
		layer(l.c, sc)
	}
	l.c.round(pix)
}

// canvas is a frame in floating point, from 0 to 1 per channel. Layers work
// here and never round to 8 bits: the sink maps them onto the card's curve
// from the full precision, and rounds after.
type canvas struct {
	width, height int
	pix           []float32
}

func newCanvas(width, height int) *canvas {
	return &canvas{width: width, height: height, pix: make([]float32, width*height*3)}
}

func (c *canvas) set(x, y int, rgb [3]float32) {
	copy(c.pix[3*(y*c.width+x):][:3], rgb[:])
}

// round writes the canvas into pix at 16 bits, clamping to [0, 1].
func (c *canvas) round(pix []uint16) {
	for i, v := range c.pix {
		switch {
		case v <= 0:
			pix[i] = 0
		case v >= 1:
			pix[i] = 65535
		default:
			// Adding a half and truncating rounds, for values from 0 up.
			pix[i] = uint16(v*65535 + 0.5)
		}
	}
}

// eightBit is a colour given in the library's 8-bit terms, as the spike's
// findings are.
func eightBit(r, g, b float32) [3]float32 {
	return [3]float32{r / 255, g / 255, b / 255}
}

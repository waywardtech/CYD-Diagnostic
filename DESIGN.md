# The panel

The interface is modelled on the Discovery's instrument displays in *2001: A
Space Odyssey* — flat saturated colour on pure black, labels knocked out of
solid blocks, and wide squared-off capitals. This document is the contract: if
you edit `firmware/src/ui.cpp`, these are the rules it is written to, and
`simulator/index.html` mirrors them primitive for primitive.

## Why this style suits a 320 × 240 panel

It is not only a quotation. The film's graphics were designed to be legible on
rear-projected film at a glance, which is close to the problem a 2.8-inch panel
on a shelf actually has:

- **Flat colour needs no resolution.** A 5/6/5 display renders a solid block
  perfectly and a gradient badly.
- **Reverse video is the strongest contrast available.** Black on a saturated
  hue beats coloured text on black at small sizes, and it doubles as the touch
  target.
- **Colour carries state.** A panel that turns solid orange is readable across
  a room; a thin amber outline is not.
- **Letter spacing buys legibility.** The 6 × 8 bitmap font is cramped. Two
  extra pixels between glyphs costs a third of the line width and is worth it
  for labels.

## The five primitives

Everything on screen is built from these. They exist in both `ui.cpp` and the
simulator with the same names and the same geometry.

| Primitive | What it draws | Used for |
| --- | --- | --- |
| `tracked()` | Text drawn glyph by glyph with a wider advance | Every label, code, verdict and button |
| `slab()` | A filled block of hue with the label punched out in black | Headers, nav, menu rows, status chips, section headings |
| `window()` | A black cut-out inset into a bar of colour | The link state, so green/amber/red survives on a coloured header |
| `brackets()` | Corner ticks instead of a drawn rectangle | Bounded readouts and empty-state notices |
| `segments()` | Discrete meter cells, unlit ones shaded from their own hue | Every meter and the boot progress bar |

There is no rounded rectangle anywhere, and no drawn box where corner ticks
will do.

## Rules

**1. Tracking is for labels; data is untracked.** `TRACK_ADV` is 8 px against
the font's 6. That is right for `USB DEVICES` and wrong for
`Samsung PSSD T7 / 04e8:4001 5000Mb mass storage`, which has to fit 40
characters across the panel. Device names, bus details, check details and
byte counts use `printClipped()` at the font's own advance.

**2. The gap is constant, the advance is not.** `trackAdvance(size) = 6 × size
+ 2`. Scaling the whole advance with the type pushed a seven-character reading
past the edge of its tile; only the gap between glyphs is fixed.

**3. No grey draws structure.** Inactive meter cells are `shade(hue, 1, 5)` —
a dark mix of their own hue, so an empty meter still says which instrument it
belongs to. Rules between list rows are `shade(accent, 1, 4)`. The three muted
tones in the palette (`COL_MUTED`, `COL_GRID`, `COL_DIM`) are for text that is
genuinely secondary, a device that is genuinely off, and a row that is
genuinely disabled.

**4. Every slab colour must be legible with black text.** Black knocked out of
a hue is the house style, so each hue clears a contrast bar against black. The
first version of `COL_BLUE` measured 3.3:1 and the section headings on the
SELF screen were unreadable; it was lightened to 5.5:1.

| Hue | RGB565 | sRGB | Contrast vs black |
| --- | --- | --- | --- |
| `COL_AMBER` | `0xFBC0` | `#FF7900` | 8.0 : 1 |
| `COL_CYAN` | `0x06BF` | `#00D7FF` | 12.2 : 1 |
| `COL_BLUE` | `0x4BDF` | `#4A79FF` | 5.5 : 1 |
| `COL_MAGENTA` | `0xF890` | `#FF1084` | 5.7 : 1 |
| `COL_GREEN` | `0x0680` | `#00D200` | 10.2 : 1 |
| `COL_RED` | `0xF800` | `#FF0000` | 5.3 : 1 |
| `COL_YELLOW` | `0xFE80` | `#FFD200` | 14.5 : 1 |
| `COL_PALE` | `0xD6B8` | `#D6D7C5` | 14.4 : 1 |

The sRGB column is what the panel actually emits after 5/6/5 quantisation, not
the colour it was picked from. The simulator uses the quantised values, so the
preview cannot flatter the hardware.

**5. Every screen owns a hue and a three-letter code.** The header bar is that
hue; the code sits in its own cell at the left, separated by a vertical rule.
`SYS`, `DEV`, `DGN`, `CYD`, `LOG`, `CMD`, `EVT`, `COM`, `PRB` — and on the
detail screen, the metric's own mnemonic, because the code in the corner of an
instrument should say which instrument it is.

The port probe is the one screen whose verdict bar does *not* take the screen
hue: it takes the strength of the finding, so a port that turns out to be a
host looks different at a glance from one that stayed quiet. Yellow is the
screen; green, amber and red are the answer.

**6. A tile's colour is its status, not its identity.** The six dashboard
tiles take their hue from `meterColour()`: green nominal, orange caution, red
critical, slate for no reading. Identity is carried by the mnemonic, which is
legible in black on all four. A panel going solid red *is* the alarm.

**7. Unmeasurable is not zero.** A metric the host cannot read draws `---` in
`COL_GRID` with a slate slab, never a green zero. This predates the restyle and
survives it.

## Geometry

Fixed bands, declared once in `firmware/src/config.h` and read by both the
renderer and the touch router so they cannot drift apart.

```
  0 ─ 20   header bar, solid accent
 24 ─ 34   subtitle: one line of prose, page counter right-aligned
 36 ─ 210  data field
214 ─ 238  nav: four flat colour blocks, 78 px wide on an 80 px stride
```

The diagnostics screen spends the first 16 px of the data field on its verdict
bar; `uiListTop()` is the single source of truth for where a list starts, and
`main.cpp` calls it rather than recomputing the offset.

Dashboard tiles are 104 × 78 at x `{2, 108, 214}`, y `{36, 118}`, with the
summary bar at y 200. Inside a tile: code slab 11 px, reading 19 px, segment
meter 8 px, column chart 32 px.

## Traces are column charts

The history plot draws solid 2-px columns rising from the baseline with a
bright cap, not a polyline. Two reasons: a 1-px diagonal line disappears
against black at this size, and columns belong to the same family of shapes as
the segment meters. The newest sample is right-aligned, so a part-filled
history hugs the right edge rather than the left.

## Checking a change

`simulator/index.html` is the real layout driven by the real protocol. Serve it
and look at all ten screens before flashing anything:

```bash
python -m http.server 8777 --directory simulator
```

Both of the legibility bugs listed above were found this way and not on
hardware.

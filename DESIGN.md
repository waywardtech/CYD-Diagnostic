# The panel

The interface is modelled on the Discovery's instrument displays in *2001: A
Space Odyssey* — solid saturated cards on pure black, white ink on every one,
and wide squared-off capitals. This document is the contract: if
you edit `firmware/src/ui.cpp`, these are the rules it is written to, and
`simulator/index.html` mirrors them primitive for primitive.

## Why this style suits a 320 × 240 panel

It is not only a quotation. The film's graphics were designed to be legible on
rear-projected film at a glance, which is close to the problem a 2.8-inch panel
on a shelf actually has:

- **Flat colour needs no resolution.** A 5/6/5 display renders a solid block
  perfectly and a gradient badly.
- **White on a saturated field is legible at a glance.** Every card clears
  4.5:1 against its ink, and a card doubles as the touch target.
- **Colour carries state.** A card that goes from blue to amber to brick is
  readable across a room; a thin outline is not.
- **Letter spacing buys legibility.** The 6 × 8 bitmap font is cramped. Two
  extra pixels between glyphs costs a third of the line width and is worth it
  for labels.

## What it was calibrated against

Two images and three linked pages, read in that order. What each actually gave
is recorded here, because two of the five gave less than hoped.

**The pod's backlight films (ParaGrafix) and the HAL 9000 Rainmeter theme**
are two images, and they are the primary evidence. They agree:

- Every panel is a solid field of one saturated colour — royal blue, violet,
  brick red — with white ink and nothing else. No gradient, no coloured line
  on black.
- The content is white linework: wireframes, curves over a grid, small tables
  used as texture.
- The panel's name is the content: one large tracked word (ATM, NUC, DMG, COM,
  MEM) with a tiny code in the corner.
- Black gutters between panels, and in the theme a short caption underneath.
- Green appears once, on a radar; magenta once, on a notifier. The core is
  three colours, and they follow the kind of panel rather than decoration.

**Maloney, *Film as database* (EVA 2008, a paper)** is about mapping red
through the film rather than about its screens, but it says what colour was
for: white, black and red dominate, and red arrives at moments of tension,
peril or disaster, set against the white of the ship. That is the reasoning
behind rule 4 — a warm colour only means something when nothing around it is
warm.

**Miller, *Designing a functional futuristic user interface* (Domo UX)** is
about dashboards, and mostly cautionary: balance boredom against anxiety and
consistency against novelty, and keep asking whether an element serves the
goal. It also notes in passing that 2001 is an exception to the glowing-blue
look of later films, which is the look this panel is *not* after.

**ilikeinterfaces, *Navigation UI – 2001*** is thirteen unlabelled stills with
no commentary; it added nothing the two images did not.

What none of them says is which colour belongs to which panel. Blue for a
measured load and purple for flow and structure is an inference from the
images, and it is the part of this design most open to being wrong.

## The five primitives

Everything on screen is built from these. They exist in both `ui.cpp` and the
simulator with the same names and the same geometry.

| Primitive | What it draws | Used for |
| --- | --- | --- |
| `tracked()` | Text drawn glyph by glyph with a wider advance | Every label, code, verdict and button |
| `slab()` | A filled block of hue with the label in whichever ink reads on it | Menu rows, status chips, section headings, a verdict that is asserting something |
| header code cell | A slab sized to exactly one mnemonic, in the compact face | The one thing the chrome fills |
| `brackets()` | Corner ticks instead of a drawn rectangle | Bounded readouts and empty-state notices |
| `segments()` | Discrete meter cells, unlit ones shaded from their own hue | Every meter and the boot progress bar |

Ink is chosen, never hard-coded. `inkOn(fill)` returns white on a dark card
and black on the light amber, by luma; `lift()`, `quietOn()` and `glow()`
derive the secondary marks from the card they sit on.

There is no rounded rectangle anywhere, and no drawn box where corner ticks
will do. `window()` — a black cut-out inset into a bar of colour — was removed
when the header stopped being a bar of colour; there was nothing left for a
status hue to survive on.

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

**4. Cards, ink, and one warm colour.** The first version of this panel ran
five saturated hues at once and read as decoration. The second cut it to one
hue on black, which fixed the clutter but threw away what the references do:
they fill. An instrument here is a card — a solid field with white ink — and
the palette is small enough that a screen of them stays calm.

| Card | RGB565 | sRGB as emitted | White on it | What it means |
| --- | --- | --- | --- | --- |
| `COL_BLUE` | `0x1B7A` | `#196DD6` | 5.0 : 1 | a measured load: CPU, memory, storage, temperature, and most screens |
| `COL_PURPLE` | `0x4951` | `#4A288C` | 10.6 : 1 | flow (network, I/O), the schematic, and screens you act on |
| `COL_BRICK` | `0xB1C5` | `#B53929` | 5.9 : 1 | a card at critical, or a failed check |

A dark card is too dim to draw with: purple against black is 2.0 : 1 and blue
is 4.2 : 1, fine as a field and useless for a one-pixel rule or a line of
type. So each has a brighter twin for ink on black, and `glow()` maps one to
the other.

| Ink on black | RGB565 | sRGB as emitted | On black | What it means |
| --- | --- | --- | --- | --- |
| `COL_SKY` | `0x4CDF` | `#4A9AFF` | 7.4 : 1 | blue as a line or a label |
| `COL_LILAC` | `0x9BDF` | `#9C79FF` | 6.6 : 1 | purple as a line or a label |
| `COL_GREEN` | `0x2E48` | `#29CA42` | 9.6 : 1 | the port probe alone |
| `COL_AMBER` | `0xFBC0` | `#FF7900` | 8.0 : 1 | caution, and nothing else |
| `COL_RED` | `0xF800` | `#FF0000` | 5.3 : 1 | a fault as ink |
| `COL_PALE` | `0xD6B8` | `#D6D7C5` | 14.4 : 1 | prose |

The sRGB column is what the panel actually emits after 5/6/5 quantisation, so
the simulator cannot flatter the hardware.

Amber and red are the only warm colours on the panel, and they mean caution
and fault. Nothing else is warm, which is the whole reason they read when they
arrive. Green is not a decoration either: the probe is a different instrument
doing a different job — listening rather than reporting — and the pod films
give a listening instrument a green radar on black. The one amber thing on
the probe screen is the **POKE** button, because POKE is the only control that
writes bytes.

**5. Status is the card's colour; fill is for faults.** Cool means all is
well, and a change of hue means it is not:

| State | How it is drawn |
| --- | --- |
| fine | the card's role colour, white ink |
| wants attention | an amber card with black ink; in a list or a summary bar, amber *ink* with a rule — it does not fill |
| failed | a brick card with white ink; a tile at critical also takes a one-pixel white frame |
| unmeasurable | a `COL_DIM` card with `---` in `COL_GRID`, never a confident zero |

A warning that filled the whole bottom edge of the dashboard was the loudest
object on it, so only a fault fills a bar. Healthy rows in a list are white
text with a tab in the screen's own hue; nothing lights up to say that nothing
is happening.

**6. A card in trouble changes colour.** Every tile is filled at rest, so the
old rule — solid means trouble — can no longer tell anything apart; the
escalation is by hue instead. At `LEVEL_CAUTION` (0.78) the card turns amber
with black ink, and at `LEVEL_CRITICAL` (0.90) it turns brick with a white
frame. The thresholds are unchanged from when the alarm was a fill, for the
same reason: the originals called 60% memory a caution and lit most of the
dashboard on a perfectly healthy machine.

**7. Every screen owns a three-letter code.** The code sits in its own cell at
the left of the header: `SYS`, `DEV`, `DGN`, `CYD`, `LOG`, `CMD`, `EVT`,
`COM`, `PRB` — and on the detail screen, the metric's own mnemonic, because
the code in the corner of an instrument should say which instrument it is.

**The header is a caption, not a title bar.** It used to be 26 px of 16 px type
saying "SYSTEM" above a screen whose code cell already said `SYS`. With the
readings bigger, that band was the most expensive text on the panel for the
least information, so it is now 14 px in the compact face: a code cell, the
screen's name as a caption beside it, and the link state at the right. The 12 px
that came back went to the tiles (68 to 74 px tall), the detail trace (52 to
64 px) and one more row in every list. The film's own panels do the same thing:
the name sits in a narrow band along the edge, and the content is the panel.

**8. Filling a region is a statement, so the chrome barely fills at all.**
The second version cut the panel to one hue on black and it was still too loud, because the
problem was never how many colours there were. It was how much of the screen
was a solid block of one. Measured off the bundled capture by luminance — what
the panel actually emits, which is what the eye reads — the furniture held
more light than the data:

| Band | Share of the panel's light, before | After |
| --- | --- | --- |
| the tiles, which hold every reading | 43.7% | 64.1% |
| the nav strip | 24.9% | 1.3% |
| the header bar | 19.3% | 6.8% |
| the summary bar | 10.3% | 23.7% |

Mean luminance across the whole panel fell from 54.4 to 23.6, and the pixels
bright enough to read as lit from 35.5% to 13.2%. Nothing was removed and no
colour changed: four solid nav blocks became bracketed cells, six solid tile
bands and the header bar became a code cell and a hairline, and the summary
bar now fills only when it is asserting something — which it is in that
capture, with four checks warning, which is why it rose to a quarter of a much
smaller total. On a healthy machine it goes dark.

The film's panels are mostly black. The bright parts are bright because the
dark parts are dark, and a 2.8-inch panel has no room to spend a third of
itself on labels.

That measurement was taken when the tiles were black with amber lines. With
the tiles as filled cards the same capture measures differently:

| Band | Share of the panel's light |
| --- | --- |
| the tiles | 88.4% |
| the header | 4.6% |
| the subtitle | 4.0% |
| the summary bar | 1.7% |
| the nav strip | 1.3% |

The chrome is quieter than ever, but the panel as a whole is much brighter:
mean luminance 64 against 24 for amber lines on black (and 54 for the original
solid-chrome version), with 48% of pixels lit. A card is a lot of lit area.
The backlight is fixed at 220 of 255 and the light sensor on GPIO 34 is not
read, so if that is too much in a dark room, auto-dimming from the LDR is the
obvious next step.

**9. One step up, and the layout follows.** `TEXT` in `config.h` is the size
every label, row and reading draws at. It is 2, so a line of body type is
12 x 16 rather than 6 x 8: the 1:1 font is about 1.6 mm tall on this panel,
legible held close and not from across a desk, which is where a diagnostic
panel is read from. Nothing hard-codes a glyph height any more — bands are
`TEXT_H` plus padding, and character budgets divide by `trackAdvance(TEXT)`.

A 320 px band holds 22 characters at that size, and three things gave way to
it rather than the type shrinking back:

| What gave | Why |
| --- | --- |
| long labels | `SYSTEM INSPECTOR` became `SYSTEM`, `RESCAN` became `SCAN`, `LOOKUP` became `INFO`, and the summary bar dropped its pass count |
| the tiles' segment meter | band, reading and trace fill the height; the meter said what the reading and the trace already said, and it survives on the detail screen |
| rows per page | device and check rows went 26 px to 36 px, so those lists show three or four a page instead of six; the name is body size and the detail under it is compact |

Readings pick the largest size that still fits their field, so `22%` is drawn
bigger than `0.3MB/s`.

**The compact face is how a dense screen holds its content.** `printSmall()`
draws at the font's own 6 x 8, and it is for text that is read rather than
glanced at: the prose on the network screen, the byte stream and evidence
lines on the probe, the detail line under a list row, and the whole body of
the CYD screen, whose eighteen lines of reference dump would need three pages
of scrolling at body size. Labels, readings and anything you tap stay at
`TEXT`. Getting this wrong is easy and visible: a 16 px line placed on a
10 px pitch prints over the line below it, and the device list, diagnostics,
probe, settings and events screens all did exactly that until they were
rendered one by one.

**10. Unmeasurable is not zero.** A metric the host cannot read draws `---` in
`COL_GRID` with a slate slab, never a green zero. This predates the restyle and
survives it.

## Geometry

Fixed bands, declared once in `firmware/src/config.h` and read by both the
renderer and the touch router so they cannot drift apart.

```
  0 ─ 14   header band: code cell, title and link state, all in the compact
           face, rule at 12
 16 ─ 36   subtitle: one line of prose, pager or page counter right-aligned
 38 ─ 212  data field
216 ─ 238  nav: four bracketed cells, 78 px wide on an 80 px stride
```

The diagnostics screen spends the first 16 px of the data field on its verdict
bar; `uiListTop()` is the single source of truth for where a list starts, and
`main.cpp` calls it rather than recomputing the offset.

Dashboard tiles are 157 × 74 at x `{2, 161}`, y `{38, 116}`, with the summary
bar below them. Inside a tile: code band 20 px, reading up to 24 px, column
chart the rest.

## Four to a page, seven panels

Six tiles to a page forced the type small. Four fit the same field at 157 ×
74, which is room for a reading three times the height of the body text — and
seven panels across two pages means the schematic displaces nothing. Every
metric still has a panel of its own.

Page 1 is `SCH CPU MEM STO`, page 2 is `NET THM I/O` and one empty slot; a
short page leaves its last slot black rather than padding it with something
to look at. `panelAt(slot)` is the only place that maps a position on screen
to the instrument in it, and `uiTileHit()` returns the panel, not the slot,
because callers care which instrument was touched.

The pager is a filled `1/2` cell at the right of the subtitle row, not a nav
button. All four nav slots are destinations, and a dashboard that cannot
reach the device list in order to show a second page is a bad trade.

## The schematic

Panel 01 does not show a meter. It shows a slowly turning orthographic
wireframe of the machine the panel is plugged into, in white lines on a purple
card — the same treatment as the wireframes on the pod's backlight films — which
is the other thing the Discovery's displays actually do: several of them are
plain wireframe schematics of the ship and the pods, rotating.

It is close to free. A model is a list of signed bytes — vertices in a
-100..100 box and index pairs for the edges — so the board model is 24
vertices and 36 edges, about 150 bytes in flash. Projection is orthographic
on purpose: the film's displays have no perspective, and it saves a divide
per vertex.

| Model | Chosen when the host says | Edges |
| --- | --- | --- |
| `BOARD` | frite, raspberry, libre, odroid, rock, orange pi, banana, jetson, beagle | 36 |
| `TOWER` | desktop, tower, workstation, optiplex, poweredge, precision, server | 16 |
| `PORTABLE` | laptop, notebook, macbook, thinkpad, latitude, xps, ideapad | 16 |
| `HOST` | anything else | 12 |

The match reads `model`, `vendor`, `chassis`, `name` and `platform` together,
lower-cased. An unrecognised machine gets a featureless box labelled `HOST`
rather than a guess that looks like knowledge.

A model is drawn to fit its box, not to a fixed divisor: the widest radius
the rotation sweeps out and the height the tilt projects are both invariant
as it turns, so it fills the frame without pulsing. A fixed divisor assumed
every model filled a square box, and a board is six times wider than it is
tall, so in a wide tile it came out at a fifth of the room it had.

It turns on its own 90 ms clock, independent of the 250 ms reading refresh,
at 0.0275 radians a frame — twenty seconds a revolution. The step is what
sets the speed, never the tick: at this rate the widest vertex moves under a
pixel a frame, and ticking half as often would turn that drift into a visible
stutter. It redraws only its own tile, and only while its page is on screen.

**Tapping it opens it, large.** A tap on a chart opens that chart, so a tap on
the schematic opens the schematic: a 200 × 100 field with the make, model and
chassis beneath it, one fact to a line at full width. Stacked beside the model
instead, a value got nine characters before the tilde, which is no use on the
one screen whose job is to say what the machine is.

That field is composed off-screen in the shared 40 KB strip buffer (see
*Nothing may flicker*) and sent in one write. An earlier version had no room
for a sprite of its own and erased the previous frame edge by edge on the
glass; that was exact, but it put both frames on screen for a moment, which
read as flicker.

## Nothing may flicker

The panel used to wipe itself black and redraw on every arriving record, and
later, with the wipes gone, still cleared each moving region to black before
drawing over it. Whatever is cleared is seen for a few milliseconds, and at
4 Hz that is flicker. The rule that fixed it is that **nothing visible is
cleared and then drawn**: it is composed elsewhere and replaced in one write,
or rewritten over itself, or left alone because it has not changed. None of it
is a full-screen buffer — 320 x 240 x 2 is 150 KB and the ESP32 on this board
has no PSRAM.

1. **Tiles compose off-screen.** One 157 x 68 sprite, 21 KB, reused for all
   four on the page. A tile appears in a single write instead of a wipe
   followed by a redraw. If `createSprite` fails the renderer falls back to
   drawing directly, so a memory-starved board still works.
2. **Repaints clear the data field, not the screen.** `uiRepaint()` clears
   `CONTENT_Y`..`CONTENT_BOTTOM` only. The header, subtitle and nav all fill
   their own backgrounds, so they overdraw themselves with no residue and
   without flashing. `uiRender()`, which does wipe, is for view changes.
3. **Bursts coalesce.** A record no longer repaints the panel; it sets a flag,
   and `loop()` repaints at most every `LIST_REDRAW_MIN_MS` (400 ms). Ten
   inventory records arriving together now cost one repaint.

4. **Moving regions compose in a shared strip.** One 20000-pixel (40 KB)
   buffer, wrapped by `composeRegion()` at whatever size a region needs: a
   320 x 56 strip, a 312 x 52 trace, the 200 x 100 schematic. The region is
   drawn at its own origin and pushed in one write. The detail screen is three
   such regions (reading and meter, trace, verdict and extra line); the
   schematic screen is one. If the buffer cannot be allocated the region is
   cleared and drawn in place: wrong only in that it flickers.
5. **Bands that rarely change are drawn only when they do.** The dashboard's
   subtitle, page counter, summary bar and the header's link state each keep a
   hash of what they last drew and skip the clear-and-redraw when it matches.
   A band redrawn with identical text still shows the clear.
6. **The probe rewrites lines in place.** Its text is drawn opaque and padded
   to full width, so a new line replaces the old without a clear. The data
   field is wiped only when the layout changes shape (a guess appears, the
   host resets), and a capture that shrinks clears just the lines it left.

Every primitive draws through a `gfx` pointer rather than at `lcd` directly,
which is what lets the same code render into a sprite or a strip.

**A sprite blit must not run inside an outer write transaction.**
`pushSprite()` opens its own transaction and sets its own address window on
the controller. Nested inside a `startWrite()` we opened, the blit inherits
whatever window was set last, and the pixels land somewhere else -- the
schematic was drawn over its neighbour. So `viewBlitsSprites()` decides:
views that blit (the dashboard, the detail screen and the schematic) get no
outer transaction, views that draw none keep the
batching, where it still pays. `drawWireframe()` additionally sets a clip
rect, so even on the no-sprite fallback a model cannot leave its slot.

## A ceiling, or the peak

`metricMaximum()` is a real ceiling for CPU, memory, storage and temperature:
a percentage of something finite. Throughput has none. A link has no "full",
and the 20 MB/s once guessed for one drew every network and disk-I/O trace as
a flat line along the bottom of its tile on any machine not saturating its
interface — which is every machine, nearly all the time.

`metricHasCeiling()` splits the two, and `metricScale()` gives the second kind
the tallest sample in its own window instead, floored at 256 KB/s so an idle
link does not amplify its own noise into a mountain range. Two consequences
follow, and both are deliberate:

- **The scale a trace is drawn against is not the ratio that raises an alarm.**
  They are the same number for the four metrics with a ceiling, and must not
  be for the other two: a link near its own recent peak is busy, not in
  trouble. Throughput tiles stay `Level::CALM` and keep the instrument's amber.
- **Throughput prints in bytes.** The detail screen's `LOW / AVG / HIGH` line
  was formatting raw bytes per second, so it read `LOW 104857.6`. It uses the
  same units as the reading above it now.

## Traces are column charts

The history plot draws solid 2-px columns rising from the baseline with a
bright cap, not a polyline. Two reasons: a 1-px diagonal line disappears
against black at this size, and columns belong to the same family of shapes as
the segment meters. The newest sample is right-aligned, so a part-filled
history hugs the right edge rather than the left.

## Checking the balance

Colour histograms are the wrong instrument for this: text is antialiased in
the simulator and almost no glyph pixel lands on the exact hue, so counting
`#FF7900` pixels counts fills and misses every reading. Measure luminance per
band instead, over the canvas, with the bundled capture loaded:

```js
const d = document.querySelector('canvas').getContext('2d')
  .getImageData(0, 0, 320, 240).data;
let total = 0, tiles = 0;
for (let y = 0; y < 240; y++) for (let x = 0; x < 320; x++) {
  const i = (y * 320 + x) * 4;
  const L = 0.2126*d[i] + 0.7152*d[i+1] + 0.0722*d[i+2];
  total += L;
  if (y >= 36 && y < 200) tiles += L;
}
console.log('tiles hold', (100 * tiles / total).toFixed(1), '% of the light');
```

The tiles should hold the majority of it. The simulator needs serving over
http for the bundled capture to load — `python -m http.server` from the repo
root, then open `/simulator/`.

## Checking a change

`simulator/index.html` is the real layout driven by the real protocol. Serve it
and look at all ten screens before flashing anything:

```bash
python -m http.server 8777 --directory simulator
```

Both of the legibility bugs listed above were found this way and not on
hardware.

# micro-tuna style guide

This describes how micro-tuna should look and feel. It is a direction, not a pixel spec.

The reference is a dark, vintage design from the CSS Zen Garden. We aren't copying it; we borrow its mood. The screenshot is not stored in this repository. This document stands in for it.

## Mood in one sentence

**An old music-room cabinet at night:** worn dark wood and paper, warm lamplight in one corner, brass and amber details, and handwritten-looking headings.

The overall impression should be warm, calm and a little antique. Avoid neon, cold "tech" blues or flat material-design colors.

## What the reference does (and what we take from it)

| In the reference | What it means for micro-tuna |
|---|---|
| Near-black background with a brownish, grungy texture (stains, mottling, soft noise) | Procedural texture drawn by raylib: a stretched Perlin-noise "cloud" in brown plus fine film grain. No image files needed |
| One warm light source: a sepia photo of dried flowers in the top-left corner, glowing amber | A soft radial glow from the top left. The tuner gauge is the "lit" object in the scene |
| Dark edges, as if seen by candlelight | A vignette on all four sides |
| Headings in ornate, italic, script-like lettering, burnt orange | Panel titles and short labels in a display serif, burnt orange |
| Big, distressed serif titles ("Designs", "Archives") in a pale parchment color | The app title "micro-tuna" in gold/parchment with a faint glow |
| Body text in small, light beige serif on dark | Readouts and help text in parchment, secondary text in muted brown |
| Thin ornamental flourishes between sections | A centered divider: tapered gold lines, a small diamond, and curls |
| Small decorative bullets in the sidebar lists | Small diamonds at panel corners and as list markers |
| Two-column layout: content left, narrow navigation right | Landscape: tuner on top, scope and spectrum side by side. Portrait: everything stacked |

## Palette

All colors are warm. Values are sRGB hex.

| Role | Name | Hex | Use |
|---|---|---|---|
| Background | Ink | `#0c0805` | Clear color, deepest shadows |
| Background glow | Umber | `#2a1a0c` | Center of the top-left radial glow |
| Texture tint | Sepia | `#96602d` | Tint of the noise texture (low alpha) |
| Primary accent | Brass | `#e0a848` | Title, gauge ticks, needle hub, waveform |
| Secondary accent | Ember | `#d6702a` | Headings, spectrum fill |
| Text | Parchment | `#decaa8` | Main readouts and body text |
| Secondary text | Walnut | `#8c7050` | Labels, axis text, hints |
| Lines | Rule | `#60462c` | Panel borders, grid, gauge arc |

Tuning-state colors, also warm and slightly muted:

| State | Name | Hex | Meaning |
|---|---|---|---|
| In tune (within ±5 cents) | Sage | `#9cbe5a` | Needle, zone on the gauge, tuned strings |
| Close (5–15 cents) | Amber | `#e2aa3c` | Needle while getting close |
| Off (more than 15 cents) | Rust | `#c44e2e` | Needle when far off |

Never rely on color alone. The state is always also written out ("in tune", "tune up", "tune down") and shown by the needle position.

## Typography

The reference uses an ornate script for headings and a classic serif for text. For micro-tuna:

- **Display font** (title, note name, panel headings): an old-style serif with character. Good open-licensed (SIL OFL) candidates: **IM Fell English**, **Cormorant Garamond** (italic for headings), **Playfair Display**.
- **Body font** (numbers, hints): a readable serif with clear figures, such as **EB Garamond** or **Cormorant Garamond**.
- Fonts are optional files at `assets/fonts/display.ttf` and `assets/fonts/body.ttf`. If they are missing, the app falls back to raylib's built-in font. It still works but looks plainer.
- Use only ASCII in UI strings for now: `#` for sharp, and "cents" written out. That keeps the font atlas small.
- Hierarchy:
  - Note name: the largest text on screen.
  - App title: the second largest.
  - Panel headings: medium, in Ember.
  - Everything else: small.

## Texture and light

Draw these in order, back to front:

1. Clear to **Ink**.
2. A large radial glow of **Umber** from the top-left corner. This is the lamp.
3. A stretched Perlin-noise texture tinted **Sepia** at about 15% alpha, for stains and mottling.
4. Fine white-noise grain, tiled, at about 4% alpha.
5. A vignette: dark gradients on all four edges.

Keep the textures subtle. The text and gauge must always stay crisp and readable.

## Ornaments

- **Flourish divider:** a horizontal line that fades out towards both ends, a small diamond in the middle, and small rings either side. It goes under the title on both screens.
- **Panel frame:** a thin Rule-colored border, a second, fainter inner border 4 px inside it, and small Brass diamonds on the corners. The panel fill is black at about 28% alpha, so the texture shows through.
- **Glow:** important elements (title, needle, active string) get a soft halo, made by drawing a wider, low-alpha copy behind them.

## Components

### Tuner gauge

- An arc like an old VU or tuning meter, ±50 cents, with the pivot (hub) below the arc.
- Ticks every 5 cents. Longer ticks every 10 cents. The longest ticks, in Brass, at 0 and ±25 and ±50, with labels.
- A Sage band marks the in-tune zone (±5 cents).
- "flat" and "sharp" are written at the two ends of the arc.
- The needle is colored by state and eases smoothly to its target. When no note is heard it falls back to the center, dimmed.
- Below the hub: the target string's note in big display type, then frequency and cents, then the hint ("tune up", "tune down", "in tune").

### String medallions

- Six round medallions in a row, from the low E on the left to the high E on the right, with the string number under each.
- The string currently heard has a Brass ring and a glow.
- While a string holds in tune, a Sage progress ring fills around it. When it completes, the medallion turns Sage and stays that way.

### Oscilloscope

- A Brass waveform line with a soft glow on a faint grid. The trigger is a rising zero crossing, so the picture stands still on a steady note.
- Automatic gain, so quiet strings are still visible.

### Spectrum

- A logarithmic frequency axis from about 50 Hz to 2 kHz, with dB on the vertical axis.
- An Ember fill that fades downwards, with a Brass outline.
- Faint vertical guides at the six string frequencies, labelled. A line in the state color at the detected pitch.

### Start screen

- A large title with a glow, the tagline in Ember, and a flourish.
- One pulsing line: "Tap anywhere to start listening".
- Faint concentric rings behind the title that slowly breathe, like sound spreading out.
- Errors (for example, microphone blocked) in plain words, with what to do next.

## Motion

- Slow and calm. Nothing blinks or flashes.
- The needle eases with a short time constant (about 70 ms) while a note sounds, and a longer one when the sound stops.
- Pulsing elements use a sine wave with a period of 2–3 seconds.

## Layout

- The canvas fills the whole browser window and adapts to it.
- Outer margins scale with the screen: about 2.5% of the shorter side.
- **Landscape:** header → gauge → string medallions → oscilloscope and spectrum side by side.
- **Portrait (phone):** header → gauge → medallions → oscilloscope → spectrum, all stacked.
- Everything scales with a single factor derived from the shorter side of the window.

## Don'ts

- No pure white text. Parchment is the brightest text color.
- No saturated blue, purple or cyan.
- No hard drop shadows and no glossy gradients.
- No more than two typefaces.

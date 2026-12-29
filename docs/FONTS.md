# Fonts & text rendering

Real text for UI/HUD (`src/ui/font.h` / `font.cpp`, own code, no
third-party deps), replacing the 5×7 ASCII bitmap font as the primary
path. The bitmap font remains as the no-font fallback.

## Pipeline

1. **TTF parser** — glyf TrueType (incl. `.ttc`): table directory,
   `cmap` formats 4/6/12, `glyf` simple + composite glyphs (scale /
   2×2 / xy-offset / point-matching), `hmtx` advances, `kern`
   format 0, `head`/`hhea`/`maxp`/`name`/`OS/2` metrics. All reads
   bounds-checked; CFF `.otf` and WOFF are rejected with a clear
   error. GPOS kerning is not parsed (kern table only).
2. **Rasterizer** — quadratic outlines flattened adaptively;
   coverage raster (nonzero winding, analytic-x / supersampled-y)
   and a **signed distance field** raster (true distance to the
   flattened outline, sign from winding, spatial-grid accelerated).
3. **Glyph atlas** — one R8 SDF texture (1024², grows to 4096²),
   shelf-packed, glyphs baked on demand at 48 px/em with 6 px spread,
   version counter so the renderer re-uploads only on change.
   ASCII + Latin-1 + Arabic presentation forms are prebaked at
   startup.
4. **Layout** — UTF-8 in, shaped/visual-order glyph quads out:
   kerning, word wrap, alignment, letter spacing, ellipsis fitting,
   font fallback chain (shaped form in any font → base codepoint in
   any font → `.notdef`).
5. **Draw** — `DrawListToQuads(list, w, h, &textRenderer)` emits SDF
   quads (`Quad.sdf` + atlas uv) for Text commands; the DX11 UI pass
   batches by texture+shader and draws them with `uiSdfHlsl`
   (`smoothstep(0.5∓fwidth, dist)`), so one bake stays crisp from
   small HUD text to lobby titles. Rects/images keep the plain UI
   shader. `ui::Node::measure` uses real advances via
   `ui::setTextMeasurer` once fonts load.

## Arabic / Urdu shaping

Own shaping basics (not HarfBuzz): joining-type analysis
(dual/right/non-joining, transparent vowel marks, ZWJ/ZWNJ, tatweel),
isolated/final/initial/medial **presentation-form** substitution for
the Arabic block plus Urdu letters (ٹ ڈ ڑ ھ ہ ی ے پ چ ژ گ ک ں ؃),
lam-alef ligatures, and simplified bidi run reordering (strong
LTR/RTL runs, embedded numbers read LTR, bracket mirroring).
`کھیلیں` and `سلام` render as connected script; mixed
`PLAY کھیلیں 100` keeps each run in the right place.

Limits: no GSUB/GPOS, so the font must carry presentation-form
codepoints in its cmap. DejaVu Sans, Noto Naskh Arabic, Tahoma and
Segoe UI do; Noto Nastaliq Urdu does not (its glyphs fall back to
base codepoints — readable, disconnected). Nastaliq's diagonal
joining genuinely needs GSUB; that is future work if a Nastaliq look
is wanted. Full UAX#9 bidi (explicit embeddings, weak-type rules
beyond numbers/neutrals) is also out of scope.

## Which font is used

`FontStack::LoadSystemFonts`, in order:

1. Any `fonts/*.ttf` next to the working directory (ship our own
   font with the game this way — beats system fonts).
2. System fonts: Windows `segoeui.ttf` + `tahoma.ttf` (Arabic
   forms) + `arial.ttf`; Linux DejaVu Sans / Liberation Sans /
   Noto Sans + Noto Naskh Arabic; macOS Arial (+ Arial Unicode).

Up to 4 fonts form the fallback chain. The startup log prints what
loaded (`text: SDF font rendering on ...`), or the bitmap-fallback
notice when nothing was found.

## Tests

`test_core`: `TestArabicShaping` (joining, forms, lam-alef, ZWJ/ZWNJ,
marks, bidi, numbers) and `TestFontRendering` (synthetic in-test TTF
for parser/composite/kern/raster/SDF/atlas/layout determinism, plus
real-font Urdu layout + software SDF render + draw-list integration
when system fonts exist).

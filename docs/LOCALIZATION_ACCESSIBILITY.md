# Localization & accessibility

Code: `src/core/localization.h`, `src/app/accessibility.h`, and the host
glue `src/app/a11y_wiring.h` (header-only, portable; covered by
`TestLocalizationAccessibility` + `TestA11yWiring` in
`tests/test_core.cpp`). Wired into `lobby_app` / `map_app` — see
"Host wiring" below.

## Localization (en / ur / es / ar)

- `ne::loc::Localizer` + `StringId`: ~140 strings covering lobby menus,
  modes, HUD, settings/accessibility, remappable action names, and every
  sound-event subtitle cue with direction/distance words.
- `Get(id)` falls back language → English → key; `Format(id, args)`
  fills `{0}`, `{1}` placeholders (arity is validated across languages
  by `ValidateTables()`).
- Translators can override without a rebuild: `LoadTable(lang, text)`
  reads `key = value` lines; `ExportTable(lang)` dumps a starting file.
- Persisted as `ui.language` (`en|ur|es|ar`) via
  `AccessibilitySettings::Store/Load`.

### RTL note (Urdu, Arabic)

Strings are UTF-8 in **logical order**. Never reverse bytes: letter
joining/shaping and bidi reordering belong to the text renderer
(DirectWrite on Windows; HarfBuzz + FriBidi elsewhere). Until the UI
renderer shapes text, ur/ar will draw as disconnected glyphs — the data
is already correct for a shaping renderer, and a font with Arabic-script
coverage must ship with it.

Layout is this module's job: `IsRtl`, `StartAlign/EndAlign`,
`MirrorRectX`, `MirrorAnchor` flip menu columns and text alignment for
RTL. The lobby host mirrors the menu column / top bar / logo / sheets
in place (toggled idempotently, since the retained tree is cached). Do **not** mirror the minimap, compass, damage-direction indicator,
or subtitle direction words — those describe the world, not the page.
Numbers and `{0}` arguments stay LTR inside RTL sentences (bidi handles
this when shaping is on).

## Accessibility

- **Colorblind** (`ColorblindMode`: protanopia / deuteranopia /
  tritanopia / achromatopsia): `SimulateColorblind` (preview),
  `CorrectColorblind` (daltonize), `HudPaletteFor` (semantic marker
  colours that stay distinct per mode — enemy/teammate/zone/danger/
  loot), and `ColorblindHlsl()` + `ColorblindMatrix()` for the post
  pass (apply after tonemap, before gamma). Config: `a11y.colorblind`,
  `a11y.colorblindStrength`.
- **Subtitles for sound events**: `SubtitleQueue` turns drained
  `SoundEvent`s (cue order mirrors `SoundEventType`) into merged,
  prioritised lines like `[gunshot · right, far]`, localized, with
  direction (8-way bearing) and distance band; own routine noises are
  off by default. Config: `a11y.subtitles`, `a11y.soundCaptions`,
  `a11y.subtitleScale`, etc.
- **Remappable keys**: `RemapState` mirrors every `platform/input.h`
  default action as string codes (`W`, `MouseLeft`, `Pad:A`, `Pad:RT`);
  capture flow with Swap/Steal/Reject conflict policies, Escape cancels
  (except binding Menu itself), essential-action warnings, and
  `bind.<action>=primary|secondary` persistence. `BuildRemapScreen()`
  and `BuildAccessibilityScreen()` return `ui::Node` trees; the host
  feeds the next pressed code to `Capture()` and rebuilds.
- **Aim assist (gamepad only)**: `ComputeAimAssist` — ADS-press snap
  (partial, never a hard lock), rotational magnetism only while pushing
  toward the target, friction slowdown inside the cone, optional
  projectile lead; mouse/keyboard, teammates, and occluded targets get
  nothing. Config: `a11y.aimAssist`, `a11y.aimAssistStrength`.

## Host wiring (done)

`src/app/a11y_wiring.h` is the portable glue; the Win32 halves only
translate plain specs into `platform::Input` bindings / post constants.

- **Owner**: `lobby_app` holds one `A11yHost` (settings + localizer +
  remap + subtitle queue), loads `ui.language` / `a11y.*` / `bind.*`
  from Config at startup, and mirrors it into `MapSession`
  (`ApplyAccessibility`, preserving the live subtitle queue).
- **Language → lobby**: after every `lobby.buildUi()`,
  `LocalizeLobbyTree()` re-localizes the retained tree in place
  (node-id mapping for menus/titles/mode cards/results/settings,
  exact-English mapping for generic labels; counts, fractions, levels
  and the search clock are preserved) and toggles RTL anchor mirroring.
  Changing language in Settings forces a tree rebuild so generic
  labels re-emit in English first. Headless fallback does the same.
- **Language → HUD**: squad panel, low-health, ammo, zone/alive/kills,
  reload/revive/loot prompts (with the *remapped* key label), downed,
  spectating, theater and inventory titles read `session.Loc()`.
- **Bitmap-font limit**: lobby (5x7) and HUD (3x5) text is ASCII.
  `FoldForBitmapFont()` folds Spanish accents to base letters and
  normalises punctuation, so es renders readably; ur/ar strings are
  applied in full UTF-8 but draw as `?` per codepoint until a shaping
  renderer + Arabic-script font lands. Never blank, never mojibake.
- **Colorblind**: `MakePostColorblind()` linearises daltonize into a
  correction matrix (`I + E - E*S`); `lobby_app` writes its rows +
  strength into `renderer.post()` every frame and `render/post.h`
  applies it after ACES/saturation, before vignette/gamma (strength 0
  = identity no-op). Lobby UI quads draw after post, so they are
  daltonized on the CPU with the same settings. In the map HUD,
  semantic markers (bot health bars, domination pillars/points, zone
  wall/circle, damage numbers, low-health/outside-zone warnings,
  revive/loot prompts, minimap markers/pings) take `HudPaletteFor`
  hues when a mode is on; off keeps authored colours exactly.
- **Subtitles**: `Impl::PlaySoundEvents()` captions the same drained
  `SoundEvent` batch it plays (`MapSession::CaptionSoundEvents`,
  listener = camera eye/yaw); `MapSession::Tick` advances expiry in
  every state; the HUD draws `SubtitleLines()` bottom-centre above
  the health cluster, scaled/backed per `a11y.subtitleScale` /
  `a11y.subtitleBg`.
- **Remap screen**: Settings → ACCESSIBILITY button opens the
  accessibility overlay; its remap row opens the remap overlay
  (Back/Close button on the dim backdrop). Capture polls pressed
  keys/mouse, pad buttons, and trigger/stick crossings
  (`CaptureCodeFromSnapshot`; Escape cancels, F1-F3/T hotkeys are
  suppressed while capturing). Applied/reset bindings are translated
  via `RemapSpecs()` (ordinals mirror `platform::Key`/`PadButton`,
  static-asserted on Windows), cleared + rebound on `platform::Input`,
  and stored to Config. Prone/lean/slide are not in the remap table
  and keep fixed C/Q/E/X.
- **Pad aim assist**: inside `MapSession::Tick` look handling, gamepad
  only and never on a mouse-look frame. Snap on the pad ADS-press
  edge, friction scales stick look, magnetism adds yaw/pitch deltas.
  Targets: hostile, alive, non-downed bots/remotes with line of sight
  to the chest; squadmates, arcade teammates and LAN squadmates are
  excluded; projectile lead only for non-hitscan weapons. Suppressed
  while driving/boating/dropping, in inventory/editor/post-match/
  spectate/theater, or downed/dead. `MapInput.usingGamepad` /
  `padAds` are fed from `platform::Input` (pad connected, LT > 0.5).

Not yet: shaping text renderer (ur/ar glyphs), training-range targets
in aim assist, remappable prone/lean/slide, colorblind-strength row on
the accessibility screen (config-only).

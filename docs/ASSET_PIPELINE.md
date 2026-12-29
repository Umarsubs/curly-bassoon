# Asset pipeline: cooker, .nepack, BC1/BC7, model viewer

Source assets are cooked offline into one binary pack the game
loads directly — no `.map` text parsing, fastfile walking or
texture conversion at runtime.

## Cooker CLI (`ne_cooker`)

```
ne_cooker cook -o game.nepack [options] <files-or-dirs...>
ne_cooker list    game.nepack
ne_cooker verify  game.nepack          # CRC-check every entry
ne_cooker info    game.nepack [entry]  # decoded per-entry summary
ne_cooker extract game.nepack <entry> <out-file>
```

Cook options: `--bc7` (default) / `--bc1` / `--no-compress`,
`--no-mips`, `--units <f>` (.map units→metres, default 0.0254),
`--obj-yup`, `--no-raw`, `--terrain-seed/-size/-res`, `--biome`.
Directories cook recursively (sorted, hidden files skipped); entry
names keep the relative path (`tex/gradient`), fastfile assets
become `<stem>/<asset>`.

| Input | Entry | Notes |
|---|---|---|
| `.map` | map | collision brushes + render mesh + spawns/lights |
| `.terrain` | terrain | `key=value`: seed, size, resolution, maxHeight, waterLevel, biome, octaves, … |
| `.pgm`, `.r32` | terrain | heightfield image / raw float32 grid |
| `.ff` | model/anim/material/texture + raw manifest | every decodable zone asset; the rest listed in `<stem>/manifest.txt` |
| `.obj` | model | usemtl/o/g → surfaces, computed normals if absent |
| `.tga`, `.ppm` | texture | BC7/BC1 + mip chain |
| `.iwi`, `.dds` | texture | recompressed if RGBA, passthrough if already BC |
| anything else | raw | verbatim (scripts/configs), `--no-raw` to forbid |

## Pack format (`.nepack`, v1)

Header + entry table (name, type, offset, size, CRC32) + 16-byte
aligned payloads. Payloads are versioned sub-formats: `NMAP`,
`NTER`, `NMOD`, `NANM`, `NTEX`, `NMAT`. Builds are deterministic
(entries sorted by name) and re-adding a name+type replaces it, so
re-cooking is idempotent. Reader (`assets/pack.h`) bounds-checks
everything and verifies CRC on `Get`; typed loaders
(`LoadMap/LoadModel/LoadTerrain/LoadTexture/…`) return engine
structs ready for collision/render/upload. Terrain heights feed
`game::Terrain::SetHeights` directly.

## Texture compression (`assets/texture_compress.h`)

Software encoders, no DirectXTex/GPU dependency; output uploads
verbatim as `DXGI_FORMAT_BC1_UNORM[_SRGB]` / `BC7_UNORM[_SRGB]`.

- **BC1**: RGB565 endpoints + 2-bit indices; punch-through alpha
  when any texel has alpha < 128.
- **BC7 mode 6**: one subset, RGBA endpoints at 7 bits/channel +
  shared p-bit, 4-bit indices (16 interpolation steps). The
  decoder handles mode 6 (everything the encoder emits) and
  reports other modes. Multi-subset modes would win on blocks
  with two unrelated colour clusters; not implemented.
- Endpoint fitting: PCA colour line → iterate index assignment +
  least-squares endpoint refit, keep best SSE after quantisation.
  Deterministic. Mips are box-filtered in linear light.
- Measured: 64×64 gradient PSNR BC7 40.5 dB / BC1 38.8 dB;
  128×128 gradient BC7 45.4 dB (cooker prints PSNR per texture).

## Model viewer mode

```
NewEngine --viewer <asset.obj|.map|.terrain|.nepack|.ff>
          [--entry name] [--out frame.ppm|.bmp] [--frames N]
          [--yaw deg] [--pitch deg] [--dist m]
          [--wireframe] [--bones] [--lod n] [--surface n]
          [--width px] [--height px] [--no-grid]
```

Prints bounds/verts/tris/surfaces/materials and renders an orbit
preview (CPU rasteriser: z-buffer, flat shading, per-surface
colours, ground grid, skeleton overlay). `--frames N` writes a
turntable sequence. Source formats are routed through the cooker
first, so the preview shows exactly what the game would load.
The same `ModelViewer` orbit state (`Frame/Orbit/Zoom`) is what a
windowed front-end would drive with mouse input.

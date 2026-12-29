# NewEngine / CoD4 Real Assets — Engineering Handoff and Implementation Specification

**Status:** handoff / work order, written 2026-12-29.  
**Audience:** the next AI or engineer continuing the NewEngine Call of Duty 4 asset work.  
**Workspace:** `C:\Users\Umar\Downloads\NewEngine` (no git repository; nothing has been committed).  
**Reference retail install used for validation:** `D:\Games\Call of Duty 4`  
**Ground-truth decoder source:** `C:\Users\Umar\Downloads\unlinker_pc-main` (built binary at `out\unlinker_cod4.exe`)

This document is intentionally self-contained. It explains the product goal, the retail
CoD4 fastfile format and loader semantics, the exact state of the current source tree,
the observed defects with real retail files, the target architecture, and a phased
implementation and validation plan. Read it completely before editing code.

Do not assume that partially implemented code is correct just because it exists or
compiles. Several fixes described below are already present in partial or approximate
form in this workspace (and in the reference copy at
`D:\Games\Call of Duty 4\NewEngine`). They must be audited against the retail/unlinker
semantics and against real `.ff` files, then corrected or completed. In particular, the
current `src/assets/fastfile.cpp` stream walker is still approximate and does not match
the retail block simulation.

---

## Table of Contents

1. [Mission and non-negotiable requirements](#1-mission-and-non-negotiable-requirements)
2. [Repository map, build and run commands](#2-repository-map-build-and-run-commands)
3. [Current state of the workspace](#3-current-state-of-the-workspace)
4. [How retail CoD4 `.ff` files and the loader really work](#4-how-retail-cod4-ff-files-and-the-loader-really-work)
5. [Exact per-asset loader semantics needed by the walker and decoders](#5-exact-per-asset-loader-semantics-needed-by-the-walker-and-decoders)
6. [The root-cause chain](#6-the-root-cause-chain)
7. [Target architecture](#7-target-architecture)
8. [Phased implementation plan](#8-phased-implementation-plan)
9. [Decoder wiring details](#9-decoder-wiring-details)
10. [Character, skeleton, skinning and animation](#10-character-skeleton-skinning-and-animation)
11. [Map materials and map zones](#11-map-materials-and-map-zones)
12. [Weapon viewmodels](#12-weapon-viewmodels)
13. [Diagnostics and logging](#13-diagnostics-and-logging)
14. [Tests to add and keep green](#14-tests-to-add-and-keep-green)
15. [Validation against retail CoD4 files](#15-validation-against-retail-cod4-files)
16. [Acceptance criteria](#16-acceptance-criteria)
17. [Pitfalls, anti-patterns and do-not-do list](#17-pitfalls-anti-patterns-and-do-not-do-list)
18. [File-by-file work checklist](#18-file-by-file-work-checklist)
19. [Glossary and reference index](#19-glossary-and-reference-index)

---

## 1. Mission and non-negotiable requirements

### 1.1 Product goal

NewEngine is a C++17 / DX11 game at `C:\Users\Umar\Downloads\NewEngine`. The lobby and
the in-game map must render and animate **real Call of Duty 4 content** instead of
procedural, cartoon, placeholder or keyword-guessed fallbacks:

- **Lobby character:** real CoD4 body and head `XModel` assets (`body_mp_usmc_assault`
  and the selected head, default `head_mp_usmc_tactical_mich`), with the real skeleton,
  bind pose, vertex skinning (bone indices/weights), real idle animation from `XAnim`,
  and the real materials/textures on every LOD0 surface.
- **Materials/textures:** real CoD4 `Material` assets, technique sets, `GfxImage`
  assets, embedded `GfxImageLoadDef` pixel data and/or external `.iwi` textures found in
  the retail install or `.iwd` archives. No grey/default material should be used when a
  retail material exists and can be decoded.
- **In-game map:** real map geometry and real world materials for map surfaces, loaded
  from the actual per-map zone (`mp_<mapname>.ff`) in addition to shared zones. Material
  selection must use the map's real `GfxWorld`/material references and aliases, not a
  keyword search that picks decals, bullet impacts, debris or grass.
- **Weapons / viewmodels:** real CoD4 viewmodel `XModel` assets (for example
  `viewmodel_desert_eagle`, `viewmodel_beretta_mp`, `viewmodel_usp_mp`,
  `viewmodel_base_viewhands`, `viewmodel_knife`, and the weapon matching the HUD
  catalog entry) with their real materials, not a procedural gun.
- **Gameplay:** keep existing gameplay logic wired to real decoded data wherever it is
  already wired. Do not regress movement, shooting, HUD, bots, zone, audio, networking,
  mods, tests or the cooker.

### 1.2 Hard constraints

1. **Use the real assets.** Do not "fix" visuals by improving procedural fallbacks,
   drawing fake textures, recoloring placeholder geometry, or substituting unrelated
   materials. Fallbacks may remain as last-resort safety paths, but they must not be
   reached for supported retail assets.
2. **Fix root causes in the asset layer.** When an asset fails to decode, repair the
   fastfile walker/alias resolution/decoder. Do not hide the failure by guessing an asset
   by name, searching heuristically across the stream, or skipping broken fields silently
   when those fields are needed for rendering.
3. **Match retail loader behavior.** The walker must simulate the actual retail
   `DB_*` stream/block/pointer rules. Use `unlinker_pc` as the reference implementation
   of those rules and of each `Load_*` function.
4. **Keep the engine self-contained.** `fastfile.cpp` uses an injected inflater and
   should keep working with the built-in inflater when zlib is not linked (MinGW).
5. **Preserve bounds checks and malformed-input safety.** Every read from an inflated
   zone must stay bounds-checked; implausible counts must not cause huge allocations or
   infinite loops. New exact simulation must still reject corrupt data gracefully.
6. **No git assumptions.** There is no repository. Do not rely on `git diff`, branches
   or commits. Make backups or keep changes focused.
7. **Build with the provided MinGW toolchain.** `build.bat` uses
   `cmake --build build -j4 --target NewEngine` with `D:/mingw64/bin/c++.exe`. Avoid
   excessive parallel compilation; the source files are very large.

### 1.3 Definition of success (short version)

A successful handoff result has all of the following on a machine with retail CoD4 at
`D:\Games\Call of Duty 4` (or `game.cod4Path` configured):

- `lobby_assets.ff` walks completely with simulated block end positions exactly equal
  to the header block sizes: `temp=368`, `virtual=2245493`, `vertex=9199648`,
  `index=1914092`.
- Alias fixups `0x4000fc45`, `0x40017fd9`, `0x40017fe1` resolve to real materials, and
  the body/head surfaces are assigned those materials (not 3/12 surfaces assigned).
- The lobby character logs a plausible skeleton (matching far more than 9/56 bones),
  plausible idle pose, and renders with real textures; the head is not substituted with
  an unrelated asset unless the configured head genuinely cannot be found.
- Map loading opens the actual map zone and walks it without stopping at
  `callvote.menu` or `vehicle_80s_sedan1_silv_destructible_mp`; map materials are real
  `mc/...` world materials, not decals/impacts/grass.
- Weapon viewmodel lookup finds and decodes the real `viewmodel_*` xmodel and its
  materials, and the HUD/game renders that instead of the procedural viewmodel.
- `build/test_core.exe` passes, including the existing block-alias regression test and
  new tests for exact block end positions, pointer handlers, alias type checks and the
  real-zone diagnostics where test data is available.

---

## 2. Repository map, build and run commands

### 2.1 Important directories and files

| Path | Purpose |
| --- | --- |
| `src/assets/fastfile.h` | Public fastfile API: header types, asset types, `Zone`, alias resolution, `SkipAssetStream`, zone cache. |
| `src/assets/fastfile.cpp` | Inflate, header parse, approximate stream walker, per-type skip/load modelling, `Zone::Open`, alias map, zone cache. **Main file to rewrite.** |
| `src/assets/xmodel_decode.cpp` | `DecodeXModel`, `DecodeXAnim`, `XModel`/`XSurface`/`XAnimParts` readers, material-handle alias lookup. |
| `src/assets/material_decode.cpp` | `DecodeMaterial`, `DecodeImage`, `GfxImageLoadDef`/`.iwi`/`.iwd` texture loading, technique-set parsing, material warnings. |
| `src/assets/xmodel_decode.h`, `material_decode.h` | Decoder structs (`ModelData`, `AnimData`, `DecodedMaterial`, `TextureData`, image roots, etc.). |
| `src/app/character_loader.cpp` | Character load pipeline: model/anim decode, skeleton conversion, skinning ranges, material assignment, anim pose plausibility. |
| `src/app/map_app.h` | Map app declarations plus helpers for viewmodel candidate names/keywords/ranking and map-material fallback ranking. |
| `src/app/map_app.cpp` | Large runtime/game file (~696 KB): map zone loading, material loading, viewmodel selection, rendering and gameplay. |
| `src/app/lobby_app.cpp` | Lobby and main app loop / DX11 presentation. |
| `tests/test_core.cpp` | Unit/regression tests (~638 KB), including `TestBlockAliasResolution`, material and anim tests. |
| `config.cfg` | Runtime settings (`lobby.assets`, `lobby.body`, `lobby.head`, `lobby.idle`, `game.map`, `game.startInMap`, `game.cod4Path` when present). |
| `CMakeLists.txt` | Targets `NewEngine`, `test_core`, `ne_cooker`, shared `NE_SOURCES`. |
| `build.bat` | Configures MinGW Makefiles and builds `NewEngine` with `-j4`. |
| `docs/*.md` | Existing architecture/pipeline/mod/roadmap docs; this file is `docs/COD4_REAL_ASSETS_HANDOFF.md`. |

Reference material outside the workspace:

| Path | Purpose |
| --- | --- |
| `C:\Users\Umar\Downloads\unlinker_pc-main\src\core\zone_stream.cpp/.h` | Exact `DB_ReadZone`, `DB_AllocStreamPos`, `DB_PushStreamPos`/`Pop`, `DB_LoadString`, `DB_InsertPointer`, alias slot registry, `DB_ConvertOffsetToAlias`. |
| `C:\Users\Umar\Downloads\unlinker_pc-main\src\core\zone_file.cpp/.h` | `.ff` magic, zlib inflate, header parsing, data layout. |
| `C:\Users\Umar\Downloads\unlinker_pc-main\src\cod4\load\` | Exact `Load_*` functions per asset type, loader order, field offsets, alignment, pointer-handler protocol. |
| `C:\Users\Umar\Downloads\unlinker_pc-main\out\unlinker_cod4.exe` | Working retail unlinker for cross-checking assets/offsets/names. |
| `D:\Games\Call of Duty 4\NewEngine` | Advanced copy/reference. Matches the current workspace for source files except `src/assets/fastfile.cpp`, where the `C:` copy is newer/larger (107162 bytes, 2429 lines, modified 10:57 PM vs D: 103113 bytes, 2345 lines, 3:14 PM) and is an approximate alias-walker variant. Do not blindly copy either version; verify against semantics. |
| `D:\Games\Call of Duty 4\zone\english\*.ff` | Retail zones for live validation: `lobby_assets.ff`, `common_mp.ff`, `mp_lobby.ff`, `mp_backlot.ff`, etc. |

### 2.2 Build commands

```powershell
cd C:\Users\Umar\Downloads\NewEngine
cmd /c build.bat
```

`build.bat` only builds `NewEngine`. To build tests and the cooker explicitly:

```powershell
cmake -S . -B build -G "MinGW Makefiles"
cmake --build build -j4 --target test_core
cmake --build build -j4 --target ne_cooker
```

Run tests:

```powershell
.\build\test_core.exe
```

Run the game from the retail folder (or configure `game.cod4Path` / place the exe so
`zone\english\lobby_assets.ff` resolves). Runtime logging can be captured to a file via
the `NE_LOG_FILE` environment variable. Config values can be overridden on the command
line with `-set <name> <value>`, for example:

```powershell
.\build\NewEngine.exe -set game.startInMap 1 -set game.map map_source/mp_lobby.map
```

### 2.3 Quick standalone diagnostic compile pattern

The workspace has used small scratch programs to test `fastfile.cpp` and decoders
without the full game/DX11 link. Example pattern:

```powershell
D:\mingw64\bin\g++.exe -std=c++17 -O1 -I src -o "$env:TEMP\opencode\diag1.exe" `
  "$env:TEMP\opencode\diag1.cpp" `
  src\assets\fastfile.cpp src\assets\xmodel_decode.cpp `
  src\assets\material_decode.cpp src\assets\texture_compress.cpp
```

In scratch code, `platform::FileData` is `ne::platform::FileData`; call
`zone.Open(file, ff::DefaultInflate(), error)` or `ff::OpenZoneCached(path, error)`.
Use this for fast iteration on walker/alias diagnostics before rebuilding the whole
game.

---

## 3. Current state of the workspace

This section records what exists now so the next engineer does not duplicate work or
misdiagnose the remaining failures. Re-verify after any changes.

### 3.1 Already present (verified in source)

- `src/assets/fastfile.h` has the newer alias API:
  - `Zone::ResolveAlias(uint32_t fixup, AssetType type)`;
  - `Zone::ResolvePtr(uint32_t fixup, uint32_t& offset)`;
  - `Zone::AliasSlotCount()`;
  - `Zone::BlockPosition(int block)`;
  - members `m_aliasSlots` (`std::map<uint32_t, ZoneAsset>`) and `m_blockPos[kBlockCount]`;
  - `BlockAliasFixup` / `DecodeBlockAlias` helpers;
  - `ZoneAsset::aliasFixup`.
- `src/assets/xmodel_decode.cpp` has:
  - material-handle alias resolution through `zone.ResolveAlias`/`ResolvePtr`;
  - the xmodel bone translation stride fix: `trans + 12 * j` (three floats per non-root
    bone, even though the streamed `trans` array allocates `16 * (numBones - numRoot)`
    bytes);
  - packed vertex decoding, surface/tri indices, bone weights/indices, collision tree
    skipping and anim decoding.
- `src/assets/material_decode.cpp` has:
  - block-alias resolution for technique sets/images via `ResolvePtr` and explicit
    block-alias warnings;
  - material name lookup, texture table, technique set, state bits, `GfxImage` load-def
    and external `.iwi` / `.iwd` loading.
- `src/app/character_loader.cpp` has:
  - character load and merged skeleton/surface ranges;
  - bind-offset animation conversion (anim translation is an offset added to bind
    translation, animation quat replaces bind quat);
  - `AnimPosePlausible` and pose validation logging;
  - per-surface material assignment and detailed `character: surface ...` logging.
- `src/app/map_app.h` has:
  - `CodViewModelCandidates`, `CodViewModelKeywords`, `RankCodViewModelNames`;
  - `CodMapMaterialFallbackCandidates` filtering/ranking.
- `tests/test_core.cpp` has `TestBlockAliasResolution` and material/anim tests.

### 3.2 Still approximate or broken (critical)

`src/assets/fastfile.cpp` is still an **approximate** walker, not the exact retail
loader simulation. Observed on `lobby_assets.ff` with the current `C:` copy:

| Diagnostic | Current value | Expected |
| --- | --- | --- |
| temp block end position | `28684` | `368` |
| virtual block end position | `2244949` | `2245493` |
| block 4 vs expected | 44 bytes short | exact |
| `0x40017fd9` / `0x40017fe1` aliases | unresolved | resolve to materials |
| `0x4000fc45` | resolves to `mc/mtl_usmc_body_mp` at `425844` (in this run) | real material |
| `0x40000b39` | resolves to techset `,mc_l_sm_r0c0n0s2`-style target at `5140` | real techset |
| alias slots recorded | `293` | every reachable VIRTUAL follow/inserted slot |
| lobby assets | `267`, walked `116` | all assets walked, no stop |

Current walker code issues to remove or reconcile:

- `struct Walker` is aggregate-initialized as `Walker w{zone, offset, true}` and has a
  `bool structTemp` hack. `Skip()` rewinds temp by a special case instead of the exact
  `PushStreamPos(TEMP)` / `Alloc` / `Load_Stream` / `PopStreamPos` model.
- `Array` skips data without simulating Push/Pop/Alloc precisely.
- `PtrAsset` only handles some follow/temp cases and does not consistently register
  alias slots, validate alias types, or handle inserted (`-2`) pointers in the same way
  as retail.
- Many loaders test `w.U32(field) == kPtrFollow` only, whereas retail pointer handlers
  handle `kPtrFollow`, `kPtrTemp` (inserted) and other nonzero alias values.
- `XString` checks `v == kPtrFollow`; verify it also handles temp/inserted where retail
  does.
- `SkipAssetStream` and `Zone::Open` rely on the old walker shape; if `Walker` gains
  fields/methods, update all construction sites.
- Loaders use approximate offsets and ad-hoc skips (for example reading nested names at
  `header + headerSize`) rather than the exact stream order from `unlinker_pc`.

### 3.3 Known retail failures to fix

1. **Character material assignment:** runtime log shows
   `3 materials decoded (3 with color texture), 3/12 surfaces assigned`, technique-set
   block-alias warnings, only `9/56` bones matched, head substitution
   `head_mp_usmc_tactical_mich` → `head_mp_usmc_tactical_mich_stripes_nomex`, and neck
   attach `bindWorldPos -8.4 0.0 131.5 cm`. The body/head surface materials are aliases
   `0x4000fc45`, `0x40017fd9`, `0x40017fe1`; if aliases are unresolved or resolved to the
   wrong material/offset, surfaces lose names/materials and the renderer falls back.
   Bone matching, bind offsets and anim translation offsets also depend on correct
   xmodel/xanim decoding.
2. **Map materials:** the fallback keyword ranking previously selected decals, impact,
   debris and small-grass materials. `CodMapMaterialFallbackCandidates` now filters
   `gfx_`, `bullethit`, `impact`, penalizes character materials and prefers `mc/`, but
   the loaded zones are currently only `lobby/common/code_post/ui/mp_lobby` rather than
   the per-map `mp_<map>.ff`. The map zone walk currently stops at:
   - `common_mp.ff`: `menufile` asset 2 `ui_mp/scriptmenus/callvote.menu`, reason
     `menu statement count implausible`;
   - `mp_backlot.ff`: xmodel `vehicle_80s_sedan1_silv_destructible_mp`, reason
     `xmodel counts implausible`.
3. **Viewmodels:** the log reports `264 viewmodel xmodels in zones`, including
   `viewmodel_desert_eagle`, `viewmodel_beretta_mp`, `viewmodel_usp_mp`,
   `viewmodel_base_viewhands`, `viewmodel_knife`, yet candidate selection previously
   failed with `no viewmodel xmodel found in zones; procedural viewmodel`.
   `CodViewModelCandidates`/`RankCodViewModelNames` now exist; verify why lookup still
   fails (name prefix handling, zone set not including the right map zone, case, or
   decode failure) and decode the real viewmodel plus nested materials.
4. **HUD/catalog mismatch:** the HUD/catalog gun shows `AR-416 + RED DOT`; ensure the
   viewmodel selected for that catalog entry corresponds to the actual weapon asset and
   is not silently a different gun due to keyword fallback ordering.

### 3.4 Verified derived layout for `lobby_assets.ff`

These numbers were derived from the retail zone and are extremely useful for debugging.
They assume exact block simulation from the beginning of the stream walk.

- Expected final header block sizes:
  - `temp = 368`
  - `virtual = 2245493`
  - `vertex = 9199648`
  - `index = 1914092`
- VIRTUAL layout:
  - script strings: `0 .. 2804`
  - `XAsset` array: `2804 .. 4100`
  - top-level XAsset header slots: `2804 + 8*i + 4` for asset index `i`
  - asset 8 technique-set slot: `2872`, containing `0x40000b39`
  - body/head material-handle targets in VIRTUAL: `64580` (`0xfc44`), `98264`
    (`0x17fd8`), `98272` (`0x17fe0`)
  - alias fixups to resolve: `0x4000fc45`, `0x40017fd9`, `0x40017fe1`
- Lobby character:
  - body asset `body_mp_usmc_assault` asset index 37, stream offset `1272263`:
    51 bones, LOD0 5 surfaces, all alias `0x4000fc45`;
  - head LOD0 7 surfaces with aliases `0x40017fd9`, `0x40017fe1`, `0x4000fc45`;
  - raw unlinked body material: `mc/mtl_usmc_body_mp`;
  - head materials include `mc/mtl_usmc_tactical_mich_stripes_nomex`,
    `mc/mtl_accessories_mp`, `mc/mtl_accessories_alpha_mp`, `mc/mtl_usmc_body_mp`.

If your walker produces different block end positions, stop and debug the first asset
where `positions[block]` diverges from the retail loader; do not patch decoders around
the drift.

---

## 4. How retail CoD4 `.ff` files and the loader really work

This is the single most important section. Every remaining bug is ultimately a mismatch
between the engine's walker and the rules below. The authoritative implementation is
`unlinker_pc-main\src\core\zone_stream.cpp` and `src\cod4\load\*.cpp`; the summary here is
a specification of what those files do, not a guess.

### 4.1 File container

A CoD4 `.ff` file is **not a block memory image and not an archive of independent
files**. It is a serialized database loaded by a single deterministic stream walk.

- First 8 bytes are ASCII magic:
  - `IWffu100` — unsigned zone (no RSA block); the engine reads this format.
  - `IWffs100` — signed zone; an RSA signature block follows and is not supported for
    decoding here (the engine can recognize it via `WasSigned()`).
- Remaining bytes are one zlib stream. Inflating it yields the **loader read stream**:
  1. `XFileHeader` (44 bytes on disk: `size`, `externalSize`, then `blockSize[9]`),
  2. serialized data for the top-level `XAssetList` and every asset, in loader order.
- `XFileHeader::size` is the total inflated size (bounded by `kMaxInflatedZone`, 512 MiB).
- `blockSize[9]` are the final simulated sizes of the nine zone blocks after the walk:
  - block 0 `TEMP`
  - block 1 `RUNTIME`
  - block 2 `LARGE_RUNTIME`
  - block 3 `PHYSICAL_RUNTIME`
  - block 4 `VIRTUAL`
  - block 5 `LARGE`
  - block 6 `PHYSICAL`
  - block 7 `VERTEX`
  - block 8 `INDEX`
- Blocks 2 and 3 queue runtime bytes that are consumed **after** the asset walk, in the
  order they were queued. Block 1 (`RUNTIME`) consumes no stream bytes at all.
- At the very end, `CheckEnd` requires:
  - the read cursor equals the inflated data size (no leftover bytes),
  - `positions[TEMP]` set to `tempPeak` equals `header.blockSize[TEMP]`,
  - `positions[b] == header.blockSize[b]` for every block `b`.
  These final checks are the strongest diagnostic available: if the walker is exact, all
  nine positions match the header exactly on every valid zone.

### 4.2 Pointer encoding and fixups

All pointers in the inflated stream are 32-bit values saved by the linker:

| Value | Meaning |
| --- | --- |
| `0xFFFFFFFF` | **FOLLOW**: data is stored inline immediately after the containing struct (or in stream order when the field is being streamed); there are stream bytes for it. |
| `0xFFFFFFFE` | **INSERTED** (also called TEMP/inserted pointer): data is inline next, and a 4-byte pointer slot is allocated in the `VIRTUAL` block with `DB_InsertPointer()`; the slot points at the object. |
| `0` | null pointer; no stream bytes and no alias lookup. |
| any other nonzero value `saved` | **Block alias**: `block = (saved - 1) >> 28`, `pos = (saved - 1) & 0x0FFFFFFF`. It points at a 4-byte **slot** in that block (normally block 4 `VIRTUAL`) through which the same asset/object was first loaded. No stream bytes are consumed. |

Critical details:

- `DB_IsFollowingPtr(p)` and `DB_IsInsertedPtr(p)` are **strict equality** checks
  against `0xFFFFFFFF` and `0xFFFFFFFE`. Any other nonzero value goes down the alias path.
- `BlockAliasFixup(block, pos)` in `fastfile.h` is `((block << 28) | (pos & 0x0FFFFFFF)) + 1`;
  `DecodeBlockAlias` reverses it. Examples from `lobby_assets.ff`:
  - `0x4000fc45` → block 4, position `0xfc44` = 64580.
  - `0x40017fd9` → block 4, position `0x17fd8` = 98264.
  - `0x40017fe1` → block 4, position `0x17fe0` = 98272.
- A block alias does **not** point directly at the object or at stream bytes. It points
  at a **pointer slot** that was registered when the object was first loaded through a
  pointer handler (either a follow-pointer field slot in `VIRTUAL`, or a slot allocated
  by `DB_InsertPointer` in `VIRTUAL`).
- `FindSavedPointer` rejects:
  - block `0` (`TEMP`) — temporary objects are never aliasable,
  - block `>= 9`,
  - `position + size > positions[block]` — the target must already have been loaded by
    the time the alias is resolved.
- `DB_ConvertOffsetToAlias` additionally requires that the target slot is registered in
  `aliasSlots` with the **exact same type tag** (for example `"Material"` or
  `"MaterialTechniqueSet"`). A slot with a different tag is an error, not a fuzzy match.
- Because alias targets must already exist, alias resolution is naturally forward-only in
  stream order. If an alias is unresolved during the walk, either its slot was never
  registered (the loading path for the original object was skipped or mis-modelled) or
  the alias's slot position is wrong because block positions drifted earlier.

### 4.3 The nine-block simulation and exact `DB_*` primitives

The walker should model the state of `unlinker_pc`'s `StreamState` exactly, minus actual
memory allocation:

- `positions[9]`: the current allocation/load position in each block.
- `tempPeak`: the high-water mark of `positions[TEMP]`; never decreases when a TEMP push
  is popped.
- `tempMemoryPosition`: the next object address inside TEMP. This is separate from
  `positions[TEMP]` because popping a TEMP stream position rewinds `positions[TEMP]` but
  **not** `tempMemoryPosition`.
- `block`: the currently open block (starts at `TEMP = 0`).
- a stack of open blocks `{oldBlock, positions[block]}` for `DB_PushStreamPos`.
- `dataPos`: current read cursor in the inflated image (starts at 44, just after the
  `XFileHeader`).
- `runtimeQueues` for blocks 2 and 3 (optional for walker correctness if we only need
  stream advancement; see below).

Exact primitives (translate these one-to-one into `Walker` methods):

```text
Align(pos, mask) = (pos + mask) & ~mask

MoveTo(newPos):
    assert newPos <= blockSize[currentBlock]     // or record error
    positions[currentBlock] = newPos
    if currentBlock == TEMP:
        tempPeak = max(tempPeak, newPos)

NextObject():
    if currentBlock == TEMP: return tempMemoryPosition
    else:                    return positions[currentBlock]

DB_PushStreamPos(b):
    push { oldBlock: currentBlock, oldPos: positions[b] }
    currentBlock = b

DB_PopStreamPos():
    saved = pop()
    if currentBlock == TEMP:
        positions[TEMP] = saved.oldPos       // rewind stream cursor, not temp memory
    currentBlock = saved.oldBlock

DB_AllocStreamPos(mask):
    MoveTo(Align(positions[currentBlock], mask))
    if currentBlock == TEMP:
        tempMemoryPosition = Align(tempMemoryPosition, mask)
    return NextObject()                       // address only; size NOT advanced here

Load_Stream(atStreamStart, size):
    if !atStreamStart or size == 0: return
    // retail also asserts ptr == NextObject(); our walker can omit addresses
    MoveTo(positions[currentBlock] + size)
    if currentBlock == TEMP:
        tempMemoryPosition += size
    if currentBlock is 1 (RUNTIME):
        // consumes no stream bytes at all
    else if currentBlock is 2 or 3 (LARGE_RUNTIME / PHYSICAL_RUNTIME):
        // no stream bytes now; queue size bytes to be read after the walk
    else:
        dataPos += size                       // bytes are read from inflated image

DB_InsertPointer():
    DB_PushStreamPos(VIRTUAL)
    slotPos = DB_AllocStreamPos(3)            // align 4
    MoveTo(positions[VIRTUAL] + 4)
    DB_PopStreamPos()
    return slotPos                            // VIRTUAL slot; caller registers type tag

DB_LoadString():
    find NUL terminator at dataPos in inflated image
    lenPlusOne = distance to NUL inclusive
    // allocation in the *current* block, alignment 0:
    MoveTo(Align(positions[currentBlock], 0))
    if currentBlock == TEMP:
        tempMemoryPosition = Align(tempMemoryPosition, 0)
    // then stream lenPlusOne bytes in current block:
    MoveTo(positions[currentBlock] + lenPlusOne)
    if currentBlock == TEMP:
        tempMemoryPosition += lenPlusOne
    dataPos += lenPlusOne
    register pointer target as "string"
```

Consequences that commonly trip up approximate walkers:

1. **`Alloc` does not advance the load position; the following `Load_Stream(true, n)`
   does.** For example `AllocLoad_XModel()` allocates a 220-byte struct in TEMP at an
   aligned address, then `Load_Stream(true, 220)` reads 220 bytes and advances TEMP.
2. **TEMP allocation is two counters.** `positions[TEMP]` controls where stream bytes
   go and is saved/restored by push/pop. `tempMemoryPosition` controls the address of the
   next object in TEMP and is **never** restored. `tempPeak` tracks the maximum of
   `positions[TEMP]` and is what `CheckEnd` compares with `blockSize[TEMP]`.
   A naive walker that uses one counter will either end with the wrong TEMP position
   (observed 28684 instead of 368) or overwrite/misalign subsequent temp objects.
3. **VIRTUAL, VERTEX and INDEX positions are never restored by Pop.** Only TEMP is
   rewound by `DB_PopStreamPos`. Pushing VIRTUAL and popping back simply resumes the
   previous block at its own position; VIRTUAL allocations persist.
4. **`DB_InsertPointer` allocates the slot before the nested struct is streamed.**
   The slot's position is the VIRTUAL position at that moment; its contents (the
   pointer to the object) become valid once the object is loaded. A later alias to that
   slot resolves to the object.
5. **Runtime blocks 2/3 still need their `positions` advanced?** In `unlinker_pc`,
   `Load_Stream` queues `{memory, size, block}` for blocks 2/3 and does **not** call
   `MoveTo`; `positions[2/3]` are not advanced during the asset walk (in the unlinker,
   `blocks[block].Grow(blockSize)` was pre-grown and runtime arrays are read after the
   walk). Check the exact unlinker behavior before deciding whether to advance
   `positions[2/3]`; what matters most is that no inflated stream bytes are consumed for
   blocks 1/2/3 during the walk and that `dataPos` remains exact. At `CheckEnd` the
   unlinker compares `positions[b]` to `blockSize[b]`; for blocks 2/3 those positions are
   whatever the loader advanced them to (in the reference, runtime `Load_Stream` queues
   and does not move positions, so they remain 0 while `header.blockSize[2/3]` are
   normally 0 for CoD4 zones; handle nonzero runtime sizes carefully and mirror the
   reference code rather than guessing).
6. **`Load_Stream(atStreamStart=false)` reads nothing and advances nothing.** Many
   loader functions load a struct once with `true`, then recurse into fields with
   `false` to walk nested pointers. The nested pointer handlers read the 4-byte pointer
   field from the already-loaded memory (not from `dataPos`); only follow data consumes
   new stream bytes.

### 4.4 Pointer-handler protocol (the heart of alias registration)

Retail loaders for pointer fields follow a consistent pattern. For an asset pointer
type `T` (for example `MaterialHandle`, `MaterialTechniqueSetPtr`, `GfxImagePtr`,
`XModelPtr`, `XAnimPartsPtr`, `RawFilePtr`, `PhysPresetPtr`, `GfxLightDefPtr`,
`LocalizeEntryPtr`):

```text
Load_TPtr(atStreamStart):
    Load_Stream(atStreamStart, &field, 4)      // when streaming the containing struct
    if field == 0: return                       // null; no bytes, no slot
    DB_PushStreamPos(TEMP)
    if field == FOLLOW (0xFFFFFFFF):
        object = AllocLoad_T()                  // align as specified, in TEMP
        DB_RegisterPointerTarget(object, "T")
        DB_RegisterAliasSlot(&field, "T")       // only meaningful if &field is in VIRTUAL
        Load_T(true)
    else if field == INSERTED (0xFFFFFFFE):
        slot = DB_InsertPointer()               // allocates 4 bytes in VIRTUAL
        DB_RegisterAliasSlot(slot, "T")
        field = slot                            // the saved field now points to the slot
        object = AllocLoad_T()                  // in TEMP
        DB_RegisterPointerTarget(object, "T")
        Load_T(true)
    else:
        DB_ConvertOffsetToAlias(&field, "T")    // NO stream bytes
        // resolves alias slot -> object pointer, validates type tag
    DB_PopStreamPos()
```

Important nuances:

- The pointer field itself is streamed when the containing struct is streamed. For
  nested handlers called with `false`, the field was already read as part of the parent
  struct's `Load_Stream`.
- **Follow**: `AllocLoad_T` allocates the struct in the **current block**, which is TEMP
  because the handler pushed TEMP. The follow data is streamed in TEMP. The pointer field
  slot (`&field`) is registered as an alias slot **only if the field lives in VIRTUAL**
  (or another aliasable block); `DB_RegisterAliasSlot` records the slot's address and
  type tag. In practice, aliasable follow slots are fields inside VIRTUAL objects such as
  `Material::techniqueSet`, `XModel::materialHandles[i]`, `GfxImage::texture.loadDef`,
  and top-level `XAsset::header` slots inside the VIRTUAL `XAsset` array.
- **Inserted (`0xFFFFFFFE`)**: `DB_InsertPointer()` allocates a 4-byte slot in VIRTUAL,
  advances VIRTUAL by 4, and the slot becomes the pointer field's target. The inserted
  slot is registered with the type tag. Then the object is allocated/streamed in TEMP
  (because the handler pushed TEMP). Later aliases to the inserted slot resolve to the
  object. Example from the lobby: `XModel::materialHandles` fields can be
  `0xFFFFFFFE` when the material is loaded inline through the model; the inserted slot
  then sits in VIRTUAL and may be aliased by later models.
- **Alias**: `DB_ConvertOffsetToAlias` validates the slot exists, is within an
  already-loaded block region, and has the same type tag. It consumes **no** stream
  bytes. The target object was already loaded earlier (usually via a top-level asset
  entry or another model's inline material).
- A follow pointer inside a TEMP object registers a TEMP slot, which can never be the
  target of a block alias because `FindSavedPointer` rejects block 0. Such a slot is
  effectively not reusable by later aliases. Only VIRTUAL (block 4) slots are reachable.
- For a follow pointer, the containing field's 4-byte slot must be in VIRTUAL at the
  moment the handler runs. A top-level `XAsset` entry is in the VIRTUAL `XAsset` array;
  its `header` field slot is `XAssetArrayBase + 8*i + 4`. That is why asset 8's
  technique-set slot is VIRTUAL position `2872` (`2804 + 8*8 + 4 = 2872`).
- Some loaders register a follow pointer target even when the field is in a non-VIRTUAL
  block; the important part for our alias map is to register the slot only when its
  absolute block/offset is known and aliasable (VIRTUAL), and to always register the
  object type so type validation can catch mismatches.

### 4.5 Top-level `XAssetList` walk (must be modelled exactly)

`unlinker_pc` `DB_ReadZone`:

1. Reserve TEMP (extra headroom) and grow blocks 1..8 to `header.blockSize[b]`.
2. `varXAssetList = AllocLoad_XAssetList()` → `DB_AllocStreamPos(3)` in TEMP (align 4).
3. `Load_XAssetList(true)`:
   - `Load_Stream(true, sizeof(XAssetList)=16)` in TEMP → `positions[TEMP]=16`,
     `tempMemoryPosition=16`, `dataPos` advances from 44 to 60.
   - `DB_PushStreamPos(VIRTUAL)` — save current VIRTUAL position (initially 0); current
     block becomes VIRTUAL.
   - `DB_PushStreamPos(TEMP)` — save current TEMP position (16); current block TEMP.
   - `Load_ScriptStringList(false)`:
     - the `ScriptStringList` (8 bytes: `count`, `strings` pointer) is part of the
       already-loaded `XAssetList`; no `Load_Stream` bytes are consumed here;
     - `DB_PushStreamPos(VIRTUAL)`;
     - if `strings` is a follow pointer:
       - `AllocLoad_TempString()` → `DB_AllocStreamPos(3)` in VIRTUAL (align 4) — this is
         the start of the VIRTUAL script-string array (position `0` in the derived
         layout);
       - `Load_TempStringArray(true, count)` → `Load_Stream(true, 4*count)` in VIRTUAL,
         then for each entry:
         - read its 4-byte pointer value from the array slot; if follow →
           `DB_LoadString()` in **VIRTUAL** (alloc align 0, stream `len+1` bytes,
           register `"string"`), if alias → resolve/validate `"string"`, if null → null.
       - The first derived lobby layout says script strings occupy VIRTUAL
         `0 .. 2804` (strings + pointer array + inline text; the exact split depends on
         order, but the end position 2804 is the anchor).
     - `DB_PopStreamPos()` (VIRTUAL) restores previous block (TEMP), does not rewind
       VIRTUAL.
   - `DB_PopStreamPos()` (TEMP) restores previous block (VIRTUAL) **and because the
     current block was TEMP, rewinds `positions[TEMP]` to the saved 16**. Note
     `tempMemoryPosition` stays after the script strings and is not rewound.
   - `assetCount` is read from the already-loaded `XAssetList` memory (`Load_int(false)`,
     no stream bytes).
   - If `assets` is a follow pointer:
     - `AllocLoad_XAsset()` → `DB_AllocStreamPos(3)` in VIRTUAL (align 4). In the derived
       lobby layout the `XAsset` array begins at VIRTUAL 2804.
     - `Load_XAssetArray(true, assetCount)`:
       - `Load_Stream(true, 8*assetCount)` in VIRTUAL → the whole `XAsset[]` array
         (`type`, `header` pointer per entry) is streamed contiguously in VIRTUAL. In the
         derived lobby layout the `XAsset` array runs from VIRTUAL 2804 to 4100, i.e.
         1296 bytes = 162 top-level entries (`8*162 = 1296`). (A diagnostic that printed
         `267` "lobby assets" was counting `Zone::Assets()`, which may also contain
         nested assets recorded by the walk; `m_assetCount` is the top-level count from
         the `XAssetList`. Verify both numbers against the zone when debugging.)
       - The top-level asset header slots follow `2804 + 8*i + 4`; asset 8's slot is
         `2804 + 8*8 + 4 = 2872`, which matches the derived `0x40000b39` technique-set
         slot.
       - Then for each asset entry `i` in order: `Load_XAsset(false)` reads the
         already-streamed `type` and `header` fields, and calls `Load_XAssetHeader(false)`.
       - `Load_XAssetHeader` dispatches on `type` to the matching pointer handler (for
         example `Load_XModelPtr` for `XModel`, `Load_MaterialHandle` for `Material`,
         `Load_MaterialTechniqueSetPtr` for `TechniqueSet`, `Load_GfxImagePtr` for
         `Image`, etc.).
       - For a top-level `XAsset` entry, the `header` field lives at VIRTUAL
         `XAssetArrayBase + 8*i + 4`. If `header` is a follow pointer, its follow slot is
         registered as an alias slot with that VIRTUAL address. If `header` is an
         inserted pointer (`-2`), `DB_InsertPointer()` allocates a new VIRTUAL slot after
         the array; the asset entry's header points at it, and that inserted slot is
         registered. If `header` is an alias, it resolves to a previously loaded asset
         slot.
   - `DB_PopStreamPos()` (VIRTUAL) restores previous block (TEMP).
4. After the asset list walk, read queued runtime arrays for blocks 2/3 (if any).
5. `CheckEnd()`: set `positions[TEMP] = tempPeak`; verify `dataPos == inflated size` and
   every `positions[b] == header.blockSize[b]`.

Note on top-level asset enumeration: in the current engine `Zone::Open` reads the
`XAssetList` header at offset 44 directly and enumerates asset type/header pairs, then
walks the stream from the first asset. That can remain for the public `Assets()` list,
but the **simulation** must start at the same place and with the same initial VIRTUAL
state as the retail loader: the script strings and the whole `XAsset` array are streamed
in VIRTUAL before the first asset's header payload. A walker that starts asset payloads at
VIRTUAL 0 or skips script-string/array allocation will have every VIRTUAL alias slot
offset wrong by a constant and will never resolve `0x4000fc45` etc.

### 4.6 TEMP vs VIRTUAL: why the lobby block numbers look the way they do

In `lobby_assets.ff`:

- TEMP is used for asset header structs and nested follow data. `CheckEnd` reports
  `tempPeak = 368`, not the current `positions[TEMP]` (which may be smaller after
  rewinds). The huge observed `28684` in the current walker means temp allocation was
  being advanced by whole nested payloads in the wrong block or without Pop rewind.
- VIRTUAL is used for:
  - the script string pointer array and string characters (top-level strings),
  - the top-level `XAsset[]` array (fixed 8 bytes per entry),
  - every inserted pointer slot,
  - follow-pointer slots inside VIRTUAL objects (top-level header fields, material
    texture/image pointers, xmodel material-handle fields, technique-set pointers,
    image load-def slots, etc.),
  - VIRTUAL-streamed payloads such as material texture tables, xmodel bone names /
    parent lists / quats / base matrices / material handles, xanim name arrays, etc.
- VERTEX and INDEX receive large arrays (`verts0` in VERTEX, `triIndices` in INDEX).
  Their positions are never rewound; alignment (15 for vertex data, 15 for tri indices
  etc.) matters for exact end positions.

---

## 5. Exact per-asset loader semantics needed by the walker and decoders

The walker does not need to understand every gameplay field, but it **must** advance
`dataPos`, block positions, `tempMemoryPosition`, `tempPeak` and register alias slots
exactly as the corresponding `Load_*` functions do. Decoders (`xmodel_decode.cpp`,
`material_decode.cpp`, `character_loader.cpp`, `map_app.cpp`) also read fields using
hard-coded struct offsets; those offsets must agree with the `unlinker_pc` structs and
loader order.

General rules that apply to every loader below:

- `Load_X(bool atStreamStart)` where `X` is a struct does
  `Load_Stream(atStreamStart, sizeof(X))` and then walks each field with `false`.
- `Load_XArray(true, count)` streams `count * sizeof(X)` bytes at once in the current
  block, then loops `Load_X(false)` for each element. Follow-pointer data for element
  `i` is therefore placed **after the whole array**, in element order, not immediately
  after element `i`'s struct.
- A pointer array (`Load_YPtrArray`) streams `count * 4` pointer bytes at once, then
  loops the pointer handler for each element. If all entries are follow pointers, the
  nested payloads appear after the pointer array, one after another.
- `DB_RegisterAliasSlot(&field, tag)` is only useful for our alias map when `&field`
  lives in a known aliasable block (VIRTUAL). The walker should know the VIRTUAL offset
  of the field being loaded and register `(BlockAliasFixup(4, offset) -> target info,
  tag)`. For fields in TEMP, registration is irrelevant to block-alias resolution
  (though it can be tracked for type checks/diagnostics).
- For a follow pointer `field` in VIRTUAL, the slot contains the target object's
  simulated TEMP address; the alias map should record what object was loaded there
  (type tag, stream offset/header offset, name if known). For an inserted pointer, the
  slot is allocated by `DB_InsertPointer()` in VIRTUAL and points at the object streamed
  in TEMP.
- `DB_RegisterPointerTarget` records object addresses and tags; `DB_ConvertOffsetToAlias`
  uses tags to reject mismatches. Our alias map should carry at least a type tag and
  the target asset header stream offset so `Zone::ResolveAlias(fixup, expectedType)` can
  validate the type and return the right `ZoneAsset`.
- Names: `XString`/`TempString` pointer fields are 4 bytes. If follow, `DB_LoadString()`
  reads an inline NUL-terminated string in the **current block** (alignment 0, length
  including NUL). If alias, the pointer references a string already loaded in an
  earlier block; no bytes. If null, nothing.

### 5.1 Top-level `XAssetList` and `XAsset`

Already detailed in section 4.5. Summary of exact stream order after the 44-byte
`XFileHeader`:

1. TEMP: `XAssetList` 16 bytes (alloc align 4 at TEMP 0; stream 16).
2. VIRTUAL: script-string pointer array `4*count` (alloc align 4; strings inline in
   VIRTUAL after the array), each follow string adds `len+1` VIRTUAL bytes.
3. VIRTUAL: `XAsset[assetCount]` array `8*assetCount` bytes (alloc align 4). This is
   the base `2804` in the lobby layout.
4. For each asset `i` in order: the asset header pointer field at VIRTUAL
   `base + 8*i + 4` is either:
   - follow `0xFFFFFFFF`: register follow alias slot at that VIRTUAL offset, push TEMP,
     allocate/stream the asset header struct in TEMP, then walk nested data;
   - inserted `0xFFFFFFFE`: allocate a 4-byte VIRTUAL slot via `DB_InsertPointer()`,
     register it with the asset's type tag, point the entry at it, then allocate/stream
     the header in TEMP;
   - alias: resolve to a previously loaded slot of the same tag, consume no bytes;
   - null: nothing (unusual for top-level assets).
5. Pop VIRTUAL back to TEMP. At the end, `positions[TEMP] = tempPeak` and all block
   positions must equal `header.blockSize`.

Asset type tags used by `unlinker_pc` (important for exact alias type checks):
`"PhysPreset"`, `"XAnimParts"`, `"XModel"`, `"Material"`, `"MaterialTechniqueSet"`,
`"GfxImage"`, `"MaterialTechnique"`, `"MaterialPass"`, `"MaterialVertexDeclaration"`,
`"MaterialVertexShader"`, `"MaterialPixelShader"`, `"MaterialShaderArgument"`,
`"MaterialTextureDef"`, `"MaterialConstantDef"`, `"GfxStateBits"`, `"XSurface"`,
`"XModelCollSurf"`, `"PhysGeomList"`, `"RawFile"`, `"GfxLightDef"`, `"LocalizeEntry"`,
etc. The exact string matters only for internal type checking; our public
`AssetType` mapping is enough for decoders as long as alias slots record the right
`AssetType`.

### 5.2 `Material` / `MaterialHandle` and `MaterialTechniqueSet`

Files: `unlinker_pc/src/cod4/load/load_r_material.cpp`; engine decoders:
`src/assets/material_decode.cpp`.

`Load_MaterialHandle(atStreamStart)` is the pointer handler for `Material *` (top-level
`XAssetHeader::material`, `XModel::materialHandles[i]`):

- Read the 4-byte pointer field when streaming the containing struct.
- `DB_PushStreamPos(TEMP)` always, even for null/alias (so TEMP cursor is saved/restored).
- If nonzero and follow or inserted:
  - `AllocLoad_Material()` → `DB_AllocStreamPos(3)` in TEMP (align 4);
  - if inserted: allocate VIRTUAL slot via `DB_InsertPointer()`, register `"Material"`;
    else register follow slot `&field` with `"Material"` (only aliasable if field is in
    VIRTUAL, e.g. `XModel::materialHandles[i]` or top-level `XAsset.header`);
  - `Load_Material(true)`.
- If other nonzero: `DB_ConvertOffsetToAliasT(field, "Material")`; no stream bytes.
- `DB_PopStreamPos()`.

`Load_Material(true)`:

1. `Load_Stream(true, sizeof(Material) = 80)` in TEMP (alloc align 4 by caller).
2. `DB_PushStreamPos(VIRTUAL)`.
3. `Load_MaterialInfo(false)` — `MaterialInfo` is inside the 80-byte struct; no extra
   stream bytes unless it contains pointers (it does not in CoD4).
4. `Load_MaterialTechniqueSetPtr(false)` on `techniqueSet` field:
   - push TEMP;
   - follow: allocate `MaterialTechniqueSet` in TEMP (align 4; size 148 bytes per
     loader), register follow slot at `&material->techniqueSet` (field is in TEMP if
     the material itself was loaded inline in TEMP; but if the material struct lives in
     VIRTUAL? Normally material is in TEMP, so this slot is TEMP. However top-level
     `XAsset.header` and `XModel.materialHandles` slots are VIRTUAL);
   - inserted: `DB_InsertPointer()` VIRTUAL slot, register `"MaterialTechniqueSet"`;
   - alias: resolve existing slot, no bytes;
   - `Load_MaterialTechniqueSet(true)`:
     - stream `sizeof(MaterialTechniqueSet)` (148) in TEMP;
     - push VIRTUAL;
     - `name` XString (follow → inline string in VIRTUAL; alias → resolve);
     - `techniques[34]` pointer array (`34*4 = 136` bytes) in VIRTUAL, then each
       non-null follow `MaterialTechnique` is allocated in TEMP (align 4) and loaded:
       - stream 8 bytes (`passArray` pointer + flags/passCount area; exact struct
         layout is in `load_common.h`);
       - `Load_MaterialPassArray(true, passCount)` streams `passCount * sizeof(MaterialPass)`
         in TEMP immediately after the 8 bytes;
       - `flags`, `passCount`, `name` XString are read from the 8-byte header memory;
         `name` follow string is inline in TEMP after passes (because current block is
         TEMP when `Load_MaterialTechnique` runs);
       - each `MaterialPass` contains pointers (vertexDecl, vertexShader, pixelShader,
       args) that are follow pointers with nested data; these are TEMP and consume
       stream bytes. `MaterialPass` is relatively large; port its loader exactly or the
       stream will desync inside any material that follows an unlinked technique set.
     - pop VIRTUAL.
   - pop TEMP.
5. `textureTable`: if nonzero:
   - follow only? `Load_Material` checks `DB_IsFollowingPtr`; alias goes to
     `DB_ConvertOffsetToPointerT` (no bytes). No inserted branch here in this loader.
   - follow: `AllocLoad_MaterialTextureDef()` → `DB_AllocStreamPos(3)` in **VIRTUAL**
     (current block is VIRTUAL), register target `"MaterialTextureDef"`;
   - `Load_MaterialTextureDefArray(true, textureCount)` streams
     `12 * textureCount` bytes in VIRTUAL, then loops entries:
     - each entry's `u.image` pointer at entry offset +8 (for `semantic != 11`) is a
       `GfxImagePtr` handler: push TEMP; follow/inserted allocates `GfxImage` in TEMP
       (align 4, 36 bytes), registers follow slot at the texture-table entry field
       (`VIRTUAL entry+8`, tag `"GfxImage"`) or an inserted VIRTUAL slot, streams image
       data; alias resolves to a prior image slot; null does nothing;
     - for `semantic == 11` the union is `water`: a follow `water_t` allocated/streamed
       in TEMP; the image pointer inside `water_t` is at `water+64` (verify against
       `load_r_water.cpp` before relying on this offset);
   - note: because `textureTable` lives in VIRTUAL, each `entry+8` image pointer slot is
     an aliasable VIRTUAL slot. This is how materials reference shared images.
6. `constantTable`: follow allocates `MaterialConstantDef` in VIRTUAL with
   `DB_AllocStreamPos(15)` → **16-byte alignment** (mask 15), then streams
   `32 * constantCount` bytes (nameHash u32 @0, inline `name[12]` @4, literal vec4 @16
   = 32 bytes each), no nested pointers.
7. `stateBitsTable`: follow allocates `GfxStateBits` in VIRTUAL align 4, streams
   `8 * stateBitsCount` bytes (two u32 load bits), no nested pointers.
8. `DB_PopStreamPos()`.

`MaterialHandle` slot placement (critical for lobby aliases):

- Top-level materials: the `XAsset` entry's header slot in VIRTUAL (follow) or inserted
  slot after the array. If asset index `k` is a material loaded inline, its header slot
  `XAssetBase + 8*k + 4` is a `"Material"` alias slot.
- `XModel::materialHandles[i]`: the handles array is allocated/streamed in VIRTUAL
  (`4 * numsurfs` bytes); each entry is a 4-byte `"Material"` alias slot. Follow entries
  register the entry slot; inserted entries allocate a new VIRTUAL slot (after the
  handles array and any other VIRTUAL allocations up to that point) and register it.
- In `lobby_assets.ff`, body surfaces alias `0x4000fc45` → VIRTUAL `0xfc44` = 64580;
  head surfaces alias `0x40017fd9` → 98264 and `0x40017fe1` → 98272. These must be
  recorded with tag `"Material"` and resolve to the right material assets. If your
  walker records slots with a constant offset error, these numbers are your oracle:
  every recorded slot should land exactly on the derived layout numbers.

### 5.3 `GfxImage` and `GfxTextureLoad` / `GfxImageLoadDef`

File: `load_r_image.cpp`.

`Load_GfxImagePtr` (pointer handler):

- Read 4-byte pointer; push TEMP.
- Follow/inserted: allocate `GfxImage` (36 bytes, align 4) in TEMP; inserted allocates
  VIRTUAL slot/register `"GfxImage"`, follow registers field slot if aliasable; call
  `Load_GfxImage(true)`.
- Alias: resolve/validate `"GfxImage"`; no bytes.
- Pop TEMP.

`Load_GfxImage(true)`:

1. Stream 36 bytes TEMP (allocated by caller).
2. Push VIRTUAL.
3. `name` XString (follow inline in VIRTUAL).
4. `mapType` (1 byte? loader `Load_MapType`), `cardMemory` (4 bytes?), `width`,
   `height`, `depth` (u16 each) — all inside the 36-byte header, no extra stream bytes.
5. `texture` (`GfxTextureLoad`, embedded) → `Load_GfxTextureLoad(false)`:
   - `loadDef` pointer field (inside the 36-byte struct):
     - null: nothing;
     - follow or inserted: `AllocLoad_GfxImageLoadDef()` in **TEMP** (align 4) — note
       the handler pushes TEMP inside `Load_GfxTextureLoad`; inserted allocates a
       VIRTUAL slot and registers `"GfxImageLoadDef"`; follow registers the field slot
       only if it is in VIRTUAL (it is inside the GfxImage in TEMP, so effectively not
       aliasable, but the field location may matter for diagnostics);
     - then `Load_GfxImageLoadDef(true)`: stream 16 bytes in TEMP (dimensions[3] shorts
       + format int + resourceSize int), then `Load_byteArray(true, resourceSize)` in
       TEMP (pixel/compressed data). This is why TEMP can grow and why exact tempPeak
       matters.
     - alias: resolve `"GfxImageLoadDef"` to a previously loaded slot; no bytes.
6. Pop VIRTUAL.

Decoders must handle both embedded `GfxImageLoadDef` pixel data and external `.iwi`
loading via image roots / `.iwd` archives. In the inflated stream, the `GfxImage` header
is in TEMP at a known stream offset (asset header offset + nested follow placement), and
`loadDef` data follows it in TEMP; the decoder reads by offsets computed from the
struct, so if the walker's alias resolution maps an image alias to the original
`GfxImage` header stream offset, `DecodeImageAt` can read its `loadDef`.

### 5.4 `XModel`

File: `load_xmodel.cpp`. Engine decoder: `src/assets/xmodel_decode.cpp`.

`Load_XModelPtr`:

- Read 4-byte pointer; push TEMP.
- Follow/inserted: allocate `XModel` (220 bytes, align 4) in TEMP; inserted allocates
  VIRTUAL slot/register `"XModel"`; follow registers `&field` if in VIRTUAL (top-level
  asset header slot; model pointers in VIRTUAL arrays); `Load_XModel(true)`.
- Alias: resolve/validate `"XModel"`, no bytes.
- Pop TEMP.

`Load_XModel(true)` exact order:

1. Stream `sizeof(XModel) = 220` bytes in TEMP.
2. Push **VIRTUAL** (all nested xmodel arrays below stream in VIRTUAL unless noted).
3. `name` XString: follow → inline string in VIRTUAL.
4. `boneNames`: if nonzero follow:
   - alloc `ScriptString` array in VIRTUAL align 4? `AllocLoad_ScriptString()` is
     `DB_AllocStreamPos(3)` (summary says align1 for `2*numBones`? Verify: in
     `load_xmodel.cpp`, `AllocLoad_ScriptString` probably align 1? Let's check
     `AllocLoad_ScriptString` definition: likely `DB_AllocStreamPos(1)` or `(3)`? The
     summary states "boneNames follow-only align1 VERTUAL 2*numBones". Always verify
     exact `AllocLoad_*` alignment in `load_common.cpp`/type file before coding. The
     authoritative source is `AllocLoad_ScriptString()`.)
   - `Load_ScriptStringArray(true, numBones)` streams `2*numBones` bytes VIRTUAL.
   - non-follow alias → `DB_ConvertOffsetToPointerT` no bytes.
5. `parentList`: follow only, `numBones - numRootBones` bytes in VIRTUAL (alignment
   per `AllocLoad_byte`).
6. `quats`: follow only, `(numBones - numRootBones) * 4` shorts = `8 * (numBones -
   numRootBones)` bytes VIRTUAL.
7. `trans`: follow only, `(numBones - numRootBones) * 4` floats =
   `16 * (numBones - numRootBones)` bytes VIRTUAL. **Decode stride is 12 bytes**
   (`3 floats` per non-root bone) even though 16 bytes per bone are streamed. This
   discrepancy is real retail layout/padding; `xmodel_decode.cpp` uses `trans + 12*j`.
   The walker must advance the full `16 * n` streamed bytes.
8. `partClassification`: follow only, `numBones` bytes VIRTUAL.
9. `baseMat`: follow only, `numBones * sizeof(DObjAnimMat)` bytes VIRTUAL (summary
   says 32 bytes per bone: quat[4] + trans[3] + transWeight = 32 bytes).
10. `surfs`: if nonzero:
    - follow: allocate `XSurface` array in VIRTUAL (`AllocLoad_XSurface()` align 4),
      `Load_XSurfaceArray(true, numsurfs)`:
      - streams `56 * numsurfs` bytes in VIRTUAL (XSurface struct size 56),
      - loops each surface `Load_XSurface(false)`:
        - fields `vertCount` (u16), `triCount` (u16), `vertInfo` (embedded
          `XSurfaceVertexInfo`), `vertListCount` (u32);
        - push VERTEX;
          - `verts0`: follow only, alloc `GfxPackedVertex0` in VERTEX with align 15
            (16-byte alignment), stream `32 * vertCount` bytes VERTEX (GfxPackedVertex0
            is 32 bytes); alias → resolve no bytes;
        - pop VERTEX (VERTEX position persists);
        - `vertList`: follow only, alloc `XRigidVertList` array in VIRTUAL, stream
          `12 * vertListCount` bytes VIRTUAL plus collision tree follow data (nodes
          align 15, leafs align 1; see `load_r_xsurface.cpp` / `Load_XRigidVertList`);
        - push INDEX;
          - `triIndices`: follow only, alloc `r_index16_t` in INDEX align 15 (16-byte
            alignment), stream `6 * triCount` bytes INDEX (`3 * u16` per tri); alias →
            resolve no bytes;
        - pop INDEX;
        - `partBits` inside the 56-byte struct.
    - alias → resolve existing surfaces, no bytes.
11. `materialHandles`: if nonzero:
    - follow: allocate `MaterialHandle` array in VIRTUAL (align 4), stream
      `4 * numsurfs` bytes VIRTUAL (`Load_MaterialHandleArray(true, numsurfs)`), then
      loop each entry with `Load_MaterialHandle(false)` (pointer handler described in
      5.2). Follow material entries register the entry slot `handlesBase + 4*i` as
      `"Material"` and stream the material inline in TEMP; inserted entries allocate a
      new VIRTUAL slot and stream the material; alias entries resolve (no bytes).
    - alias → `DB_ConvertOffsetToPointerT` no bytes.
12. `lodInfo[4]` embedded in the 220-byte header; no extra stream bytes.
13. `numCollSurfs` field (inside header).
14. `collSurfs`: if nonzero:
    - follow: allocate `XModelCollSurf` in VIRTUAL, `Load_XModelCollSurfArray(true,
      numCollSurfs)`: stream `44 * numCollSurfs` bytes VIRTUAL; each has `collTris`
      follow pointer (allocated in VIRTUAL, streamed `XModelCollTri` count; see
      `Load_XModelCollTri`), plus mins/maxs/boneIdx/contents/surfFlags in struct;
    - alias → resolve.
15. `contents` field.
16. `boneInfo`: if nonzero:
    - follow: allocate `XBoneInfo` array in VIRTUAL, stream `40 * numBones` bytes;
    - alias → resolve.
17. `radius`, `mins`, `maxs`, `numLods`, `collLod`, `memUsage` fields.
18. `physPreset` pointer handler (`Load_PhysPresetPtr`): read 4-byte field; push TEMP;
    follow/inserted allocates/streams `PhysPreset` in TEMP; alias resolves.
19. `physGeoms`: if nonzero:
    - follow: allocate `PhysGeomList` in TEMP (align 4), `Load_PhysGeomList(true)`:
      stream struct, then `geoms` follow array in TEMP (`PhysGeomInfo` 68 bytes each),
      each with `brush` follow `BrushWrapper` (nested sides/planes arrays in TEMP), plus
      mass; exact tree in `load_xmodel.cpp`/`load_r_bsp.cpp`. If the walker skips these
      bytes or misplaces them, TEMP drifts.
    - alias → resolve.
20. Pop VIRTUAL.

Engine decoder notes (`xmodel_decode.cpp`):

- It reads the xmodel header and arrays at computed offsets. The `trans` decode stride
  must stay `12 * j` (not 16).
- `materialHandles[i]` value handling:
  - `0xFFFFFFFF` / `0xFFFFFFFE` means the material data follows inline in the stream;
    the decoder should compute the material header offset by walking the nested stream
    (using `SkipAssetStream` or equivalent exact placement) or locate the inline
    material header recorded by the walker;
  - other nonzero alias → `zone.ResolveAlias(handle, AssetType::Material)` to get the
    material's header offset/name; `zone.ResolvePtr` can also map to a stream offset.
  - `DecodeXModel` currently uses `ResolveAlias` at lines around 353–365; verify it
  uses the resolved asset's `headerOffset` to decode the material and that it does not
  discard the material name when the resolved material is inline/TEMP.
- Surfaces: verify LOD0 surface selection (`lodInfo[0].surfIndex/numsurfs`), vertex
  layout `GfxPackedVertex` (32 bytes: pos/vec3, blend weights/indices, normal, texcoord,
  etc. — see decoder), bone index/weight decoding, triangle index bounds, and
  collision-tree skipping.
- Bone decoding: `boneNames` are script-string indices into `zone.ScriptStrings()`;
  `parentList` has `numBones - numRootBones` entries; root bones precede non-roots.
  `quats` are packed `short[4]` per non-root bone; `trans` are `3 floats` per non-root
  bone at stride 12. `baseMat` provides bind transforms (quat + trans); verify which
  source (`baseMat` vs `quats`/`trans`) `DecodeXModel` uses for bind pose and that it
  is consistent with `character_loader.cpp`. Matching only 9/56 bones strongly suggests
  either names are wrong (script string alias/offset) or parent indices are wrong from
  stream drift.

### 5.5 `XAnimParts`

File: `load_xanim.cpp`; engine decoder: `xmodel_decode.cpp`.

`Load_XAnimPartsPtr`: read pointer; push TEMP; follow/inserted alloc `XAnimParts` in
TEMP (align 4; sizeof 88 bytes per summary), register alias slot (`"XAnimParts"`), call
`Load_XAnimParts(true)`; alias resolves; pop TEMP.

`Load_XAnimParts(true)`:

1. Stream 88 bytes TEMP.
2. Push VIRTUAL.
3. `name` XString (follow inline VIRTUAL).
4. Embedded counts: `dataByteCount`, `dataShortCount`, `dataIntCount`,
   `randomDataByteCount`, `randomDataIntCount`, `numframes`, `randomDataShortCount`,
   `indexCount`, `framerate`, `frequency` — all inside the 88-byte struct.
5. `names`: if nonzero follow: script-string array in VIRTUAL, `2 * boneCount[9]` bytes
   (`boneCount[9]` is total bone count); alias → resolve.
6. `notify`: if nonzero follow: `XAnimNotifyInfo` array in VIRTUAL (`sizeof * count`,
   likely 8 bytes each; verify), nested `name` XString per entry; alias → resolve.
7. `deltaPart`: if nonzero follow: `XAnimDeltaPart` in VIRTUAL; it has `trans` and
   `quat` follow pointers:
   - `XAnimPartTrans` in VIRTUAL; nested `data` may be static frame0 or frames with
     byte/short indices; stream order in `Load_XAnimPartTrans`;
   - `XAnimDeltaPartQuat` in VIRTUAL; nested `data` (frame0 XQuat2 or frames with
     indices + frames array) per `Load_XAnimDeltaPartQuat`; `numframes < 256` selects
     byte indices, otherwise u16.
   - Alias pointers resolve with no bytes.
8. `dataByte`: follow only, `dataByteCount` bytes VIRTUAL.
9. `dataShort`: follow only, `dataShortCount * 2` bytes VIRTUAL.
10. `dataInt`: follow only, `dataIntCount * 4` bytes VIRTUAL.
11. `randomDataShort`: follow only, `randomDataShortCount * 2` bytes VIRTUAL.
12. `randomDataByte`: follow only, `randomDataByteCount` bytes VIRTUAL.
13. `randomDataInt`: follow only, `randomDataIntCount * 4` bytes VIRTUAL.
14. `indices`: embedded union pointer in the struct:
    - `numframes < 256`: `_1` (byte pointer), follow → `indexCount` bytes VIRTUAL;
    - else `_2` (u16 pointer), follow → `indexCount * 2` bytes VIRTUAL;
    - alias → resolve.
15. Pop VIRTUAL.

Decoder notes:

- `DecodeXAnim` must parse tracks in the same order and handle track types 0..8
  (identity, animated quat z/w or xyzw, static quat, animated trans byte/short keys,
  static trans, no translation). It currently emits warnings for indices overrun and
  boneCount category mismatches.
- In `character_loader.cpp`, animation translation is an **offset** added to the model
  bind translation (quat replaces bind quat). This is retail `CalcSkelNonRootBones`
  behavior. If animation pose is implausible, `AnimPosePlausible` logs bone positions
  and the loader may fall back to procedural sway; that fallback must not be reached
  once decode is correct.

### 5.6 Other asset types the walker may encounter

`Load_XAssetHeader` dispatches every top-level asset type. If the walker does not model
a type's loader exactly, it cannot continue to later assets (and cannot compute later
alias slots). For the lobby/map/viewmodel work, the minimum complete set is:

- `Material` (4), `TechniqueSet` (5), `Image` (6) — via 5.2/5.3.
- `XModel` (3), `XAnim` (2) — via 5.4/5.5.
- `PhysPreset` (1) — referenced by `XModel::physPreset`; handler `Load_PhysPresetPtr`:
  read pointer; push TEMP; follow/inserted alloc `PhysPreset` in TEMP and stream struct
  plus inline `sndAliasPrefix` string and any nested follow data (see
  `load_physpreset.cpp`); alias resolves.
- `RawFile` (31) — `Load_RawFilePtr`: read pointer; push TEMP; follow/inserted alloc
  `RawFile` in TEMP (likely 8 bytes: name XString + size + buffer pointer); name follow
  string in TEMP, buffer follow bytes in TEMP; alias resolves. (Check
  `load_rawfile.cpp` for exact order/size.)
- `GfxLightDef` (17) — `Load_GfxLightDefPtr`: pointer handler; follow/inserted alloc
  `GfxLightDef` in TEMP; likely `name` XString + attenuation/image pointers; check
  `load_r_light.cpp`.
- `LocalizeEntry` (22) — `Load_LocalizeEntryPtr`: pointer handler; `value` XString then
  `name` XString (see `load_stringed.cpp`), both inline in TEMP when follow.
- `StringTable` (32), `Fx` (25), `ImpactFx` (26), `Weapon` (23), `Menu`/`MenuList`
  (20/21), `Font` (19), `SndCurve` (8), `LoadedSound` (9), `Sound` (7), `ClipMap`/
  `ClipMapPvs` (10/11), `ComWorld` (12), `GameWorldSp`/`Mp` (13/14), `MapEnts` (15),
  `GfxWorld` (16), `UiMap` (18), `SndDriverGlobals` (24), `AiType` (27), `MpType`
  (28), `Character` (29), `XModelAlias` (30): some are needed to walk map zones and
  `common_mp.ff` (menus, weapons, fx, map ents, gfx world). The current walk stops in
  `common_mp.ff` on a `Menu` asset (`callvote.menu`, `menu statement count
  implausible`) and in `mp_backlot.ff` on an `XModel` (`vehicle_80s_sedan1_silv_
  destructible_mp`, `xmodel counts implausible`). Those stops mean the walker's
  modelled layout for those assets (or earlier drift) is wrong; fix the loader model
  rather than skipping the asset. In the worst case, port the exact `Load_*` function
  from `unlinker_pc` for every type present in the target zones, or make the walker
  drive a generic port of `Load_XAssetHeader`.
- `XModelPieces` (0): `Load_XModelPieces` (name, numpieces, pieces follow array; each
  piece has `model` XModelPtr + offset). Simple to port.
- `SndDriverGlobals` (24): `DB_LoadUnsavedAsset` creates a static singleton and marks
  the header undefined; consumes no stream bytes for the asset header. If encountered,
  skip with no stream bytes and record it.
- Unknown/unsupported types: do not silently consume zero bytes and continue; stop the
  walk with a precise reason (asset index/type/name/offset), because continuing with
  unknown layout guarantees drift. `Zone::WalkStopReason()` exists for this.

### 5.7 Structural offsets quick reference (CoD4 32-bit)

These are the sizes/offsets repeatedly needed; always verify against
`unlinker_pc/src/cod4/load/load_common.h` (the struct definitions come from the game's
headers) before changing decoder offsets.

| Struct | Size | Notes |
| --- | --- | --- |
| `XFileHeader` | 44 | 4 + 4 + 9*4 |
| `XAssetList` | 16 | stringList.count, strings ptr, assetCount, assets ptr |
| `XAsset` | 8 | type u32, header ptr u32 |
| `Material` | 80 | streamed in TEMP; nested data in VIRTUAL/TEMP |
| `MaterialTechniqueSet` | 148 | name + 34 technique pointers; nested techniques in TEMP |
| `MaterialTextureDef` | 12 | image/water pointer at entry+8 |
| `MaterialConstantDef` | 32 | nameHash@0, name[12]@4, vec4 literal@16; table align 16 |
| `GfxStateBits` | 8 | two u32 loadBits |
| `GfxImage` | 36 | name, mapType, cardMemory, dims, embedded GfxTextureLoad |
| `GfxImageLoadDef` | 16 + resourceSize | dimensions[3], format, resourceSize, data[] |
| `XModel` | 220 | streamed in TEMP; arrays in VIRTUAL/VERTEX/INDEX |
| `XSurface` | 56 | streamed in VIRTUAL (inside XModel surfs array) |
| `GfxPackedVertex0` | 32 | streamed in VERTEX, align 16 |
| `XModelCollSurf` | 44 | collTris follow pointer |
| `XBoneInfo` | 40 | array in VIRTUAL |
| `DObjAnimMat` | 32 | quat[4], trans[3], transWeight |
| `XAnimParts` | 88 | streamed in TEMP |
| `XAnimDeltaPart` | 8 | trans ptr + quat ptr (verify) |
| `PhysGeomInfo` | 68 | per summary; nested brush |
| `ScriptString` | 2 | u16 index into zone script strings |
| `MaterialHandle` | 4 | pointer slot; aliasable in VIRTUAL |

Alignment masks used by `DB_AllocStreamPos`: 3 = 4-byte align, 15 = 16-byte align,
1 = 2-byte align, 0 = no align. `DB_InsertPointer` always uses mask 3.

---

## 6. The root-cause chain

This is the causal explanation for every major symptom. Fixing downstream symptoms
without breaking this chain will not produce durable results.

### 6.1 Root cause A: the stream walker does not simulate retail block semantics

`fastfile.cpp`'s current walker uses an approximate model (`structTemp` hack, ad-hoc
`PushBlock`/`PopBlock`, `Array` that skips without full simulation, incomplete pointer
handling). Consequences:

- **TEMP drifts massively** (`28684` instead of `tempPeak=368`), because temp allocations
  are not rewound by `Pop` correctly and/or nested payloads are advanced in the wrong
  block.
- **VIRTUAL drifts** (44 bytes short at the end of lobby: `2244949` vs `2245493`). Once
  VIRTUAL is off by even a few bytes, every later VIRTUAL slot position is wrong.
- **Alias slots are not registered or are registered at wrong positions.** The lobby
  body/head material handles (`0x4000fc45`, `0x40017fd9`, `0x40017fe1`) point at VIRTUAL
  slots `64580`, `98264`, `98272`; if those slots are absent or shifted, the material
  handle aliases are unresolved or resolve to wrong types/targets.
- **The walk stops early** on asset types whose loader model is incomplete or whose
  counts look "implausible" only because the walker is already at the wrong offset
  (`common_mp.ff` menu statement count, `mp_backlot.ff` xmodel counts). Once the first
  asset is mis-walked, every later asset header is read from garbage, producing bogus
  counts and early stops.

### 6.2 Root cause B: alias fixups point to slots, not to data

The current engine originally treated block-alias values as direct pointers/offsets or
warned about them. In retail they are **slot addresses**. A slot is created by a
pointer handler in one of two ways:

1. follow pointer field in VIRTUAL (e.g. top-level `XAsset.header` at
   `2804+8*i+4`, `XModel.materialHandles[i]` at `handlesBase+4*i`,
   `Material.textureTable[i].u.image` at `entry+8`, `Material.techniqueSet` if the
   material struct were in VIRTUAL);
2. inserted pointer slot allocated by `DB_InsertPointer()` in VIRTUAL.

Until the walker records these slots with their exact VIRTUAL positions, type tags and
target stream offsets, decoders cannot resolve `0x4000fc45` etc. Fixing only
`ResolveAlias` lookup without fixing slot registration is insufficient.

### 6.3 Root cause C: type validation and nested inline offsets

`DB_ConvertOffsetToAlias` checks the slot's type tag. If a material handle alias
resolves to a slot registered as a different type, that is a bug (or a corrupt zone), not
a valid cross-type reference. The engine's `ResolveAlias(fixup, expectedType)` should
enforce type compatibility and return `nullptr` (with a diagnostic) on mismatch. Decoders
must then report a clear warning rather than silently decoding garbage at the wrong
offset.

Also, inline (follow/inserted) nested assets are placed at deterministic stream offsets
that depend on the full loader order. `material_decode.cpp` currently has warnings for
technique-set block aliases; if an inline technique set or image is at an offset computed
by skipping the parent incorrectly, decoding produces implausible fields or wrong
textures.

### 6.4 Root cause D: character pipeline symptoms

The character log `3 materials decoded (3 with color texture), 3/12 surfaces assigned`
is the direct result of unresolved/wrong material handles and wrong inline material
offsets on the body/head surfaces. Only 3 of 12 surfaces got a material; the rest stayed
grey/default. Additional character symptoms:

- **Only 9/56 bones matched:** if bone names come from wrong script-string indices
  (script-string array walked incorrectly) or the xmodel parent/name arrays are at wrong
  offsets, the loader cannot match animation tracks (`casual_stand_idle`) to skeleton
  bones. Note the body has 51 bones; 56 bones in the combined/body+head skeleton depends
  on the merge, so verify both.
- **Head substitution:** `head_mp_usmc_tactical_mich` being replaced by
  `head_mp_usmc_tactical_mich_stripes_nomex` suggests lookup by name/alias is not
  finding the configured head asset or its name is wrong/unresolved. Do not paper over
  this with fuzzy name matching; fix asset naming/alias resolution and lookup, then only
  fall back with an explicit logged reason.
- **Neck attach `bindWorldPos -8.4 0.0 131.5 cm`:** wrong bind transforms / bone
  matching / xmodel trans stride (`12*j` vs `16*j`) or anim offset handling. The anim
  translation offset must be added to bind translation, and the bind pose must come
  from the correct baseMat/quats/trans fields.
- **`AnimPosePlausible` fallback to procedural sway:** if the anim decode is desynced
  (wrong bone indices, wrong delta part offsets, wrong track types), the pose becomes
  implausible and the loader falls back. That fallback masks the decode bug; do not
  disable plausibility checks, fix the decode so the check passes and the real clip is
  used.

### 6.5 Root cause E: map and viewmodel asset discovery/selection

- **Map materials:** the game currently loads only a fixed set of shared zones
  (`lobby`, `common`, `code_post`, `ui`, `mp_lobby`) and not the per-map `mp_<map>.ff`.
  It then falls back to keyword ranking over whatever materials are in those zones,
  which selects decals/impacts/debris/small grass. Even with better filtering
  (`CodMapMaterialFallbackCandidates`), real map surfaces need the map's own zone and
  its `GfxWorld`/material references decoded. Also, `common_mp.ff` and `mp_backlot.ff`
  currently stop early due to walker drift/incomplete loaders, so their materials/xmodels
  never enter the candidate pool.
- **Viewmodels:** 264 viewmodel xmodels are reported in zones, but lookup fails with
  `no viewmodel xmodel found in zones; procedural viewmodel`. Possible causes:
  candidate names include/exclude `xmodel/` prefix while `Zone::Find` expects a
  particular form; the correct zone (`mp_<map>.ff` or a weapon zone) is not loaded;
  `RankCodViewModelNames` is not actually used at the failing call site; lookup is
  case-sensitive or uses an incomplete name list; or decoding the found viewmodel fails
  (e.g., alias materials) and the code treats decode failure as "not found". The
  procedural fallback message must be split into distinct reasons (not in zone, decode
  failed, materials failed) in diagnostics.

### 6.6 Why patching symptoms fails

- Making the fallback textures prettier does not put real CoD4 materials on the model.
- Guessing a material by name for `0x4000fc45` may accidentally work for the body but
  will fail for the head's two different aliases and for map/viewmodels; alias
  resolution must be general.
- Raising "implausible count" thresholds to force walking past a bad asset will walk
  further into garbage and corrupt block positions; the counts look implausible because
  the cursor is wrong, not because the threshold is too tight.
- Using keyword filters to avoid bad map materials cannot replace decoding `GfxWorld`
  and loading the map zone.

---

## 7. Target architecture

### 7.1 `Zone` public API (keep backward compatible where practical)

Keep existing methods used across the codebase, and add what decoders need:

```cpp
namespace ne::assets::ff {

struct AliasTarget {
    std::string tag;             // retail type tag: "Material", "GfxImage", ...
    AssetType assetType = AssetType::Count; // mapped top-level asset type or Count
    uint32_t streamOffset = 0;   // offset in inflated image of target struct/data
    uint32_t headerOffset = 0;   // alias of streamOffset for top-level assets
    uint32_t slotBlock = 0;      // block containing the pointer slot (normally 4)
    uint32_t slotPos = 0;        // position of the slot within that block
    std::string name;            // asset name if known
    bool isTopLevelAsset = false;
};

class Zone {
public:
    // existing: Open, IsOpen, WasSigned, Header, Assets, ScriptStrings, WalkedAssets,
    // WalkStopReason, EnumerationComplete, Find, ResolveAlias, AliasSlotCount,
    // BlockPosition, Data, Size, ReadU32, ReadBytes, ResolvePtr, ReadCString.

    // New/extended diagnostics and lookups (suggested):
    const AliasTarget* ResolveAliasTarget(uint32_t fixup) const;
    const AliasTarget* ResolveAliasTarget(uint32_t fixup, const char* tag) const;
    uint32_t TempPeak() const;
    uint32_t StreamEnd() const;          // dataPos at end of walk
    bool BlockPositionsExact() const;    // all blocks match header
    const std::string& WalkDiagnostics() const; // first divergence detail
    // optional: inline nested asset offsets recorded by walker, keyed by
    // (parent header stream offset, field id), for decoders that don't want
    // to recompute skip arithmetic.
};
}
```

`Zone::ResolveAlias(fixup, AssetType type)` remains the asset-oriented lookup used by
`DecodeXModel` / `DecodeMaterial`; it should consult the generic alias map, validate
`assetType` (or tag compatibility) and return a `ZoneAsset*` (or synthesized stable
record) whose `headerOffset`/`name`/`type` describe the target. `ResolvePtr(fixup, out)`
should return `out = target.streamOffset` for any alias target (including
`GfxImageLoadDef`, strings if useful, technique sets, images), so decoders can parse the
target at its real stream offset. Keep `ResolvePtr` behavior documented: returns false
for non-alias values (follow/inserted/null) and unresolved slots.

Implementation note: `ZoneAsset` can remain the value type in `m_aliasSlots` if extended
with the extra fields, or `m_aliasSlots` can store `AliasTarget` and `ResolveAlias`
constructs/returns a pointer to a `ZoneAsset` stored in a stable container. Be careful
about pointer stability: `std::map` node addresses are stable, `std::vector` reallocation
is not. The current header promises the returned pointer stays valid while `Zone`
lives.

### 7.2 Exact `Walker` class design

Replace the approximate free functions/struct in `fastfile.cpp` with a single explicit
`Walker` class that owns simulation state and bounds checks:

```cpp
class Walker {
public:
    Walker(const Zone& zone, std::vector<uint8_t>& image,
           std::map<uint32_t, AliasTarget>& aliases, Diagnostics& diag);

    // State
    uint32_t dataPos = 0;                 // inflated image read cursor
    uint32_t pos[kBlockCount] = {};       // positions[]
    uint32_t tempMemory = 0;              // tempMemoryPosition
    uint32_t tempPeak = 0;
    int block = 0;                        // current block (TEMP)
    struct OpenBlock { int block; uint32_t pos; };
    std::vector<OpenBlock> openBlocks;
    bool strict = true;                   // stop/flag on invariant violations

    // Raw bounds-checked reads from image (used for streaming data and
    // for reading fields out of already-streamed struct memory).
    bool u32(uint32_t off, uint32_t& v) const;
    bool u16(uint32_t off, uint16_t& v) const;
    bool bytes(uint32_t off, void* dst, size_t n) const;

    // Exact DB_* primitives
    void moveTo(uint64_t p);
    void push(int b);
    void pop();
    uint32_t alloc(uint32_t mask);        // returns block-relative address
    uint32_t allocIn(int b, uint32_t mask, uint32_t size, bool stream);
    void stream(uint32_t size);           // Load_Stream(true, size) in current block
    uint32_t loadString();                // DB_LoadString in current block, returns offset
    uint32_t insertPointer();             // DB_InsertPointer (VIRTUAL slot)
    void registerAlias(uint32_t block, uint32_t pos, const char* tag,
                       uint32_t targetStreamOffset, AssetType type,
                       const std::string& name, bool topLevel);
    const AliasTarget* resolveAlias(uint32_t fixup, const char* tag);

    // Loader entry points (all use current block / dataPos)
    bool loadXAssetList(...);
    bool loadAssetHeader(AssetType type, uint32_t headerStreamOffset);
    bool loadMaterial(bool atStreamStart);
    bool loadMaterialHandle(...);
    // ... one per modelled loader ...
};
```

Key implementation rules:

1. **All state changes go through the primitives.** Do not directly add to `dataPos`,
   `pos[...]` or `tempMemory` in loader code. That makes it possible to audit every
   byte/block movement against `zone_stream.cpp`.
2. **Bounds checks before every read/advance.** `stream(n)` must verify
   `dataPos + n <= image.size()` and `newPos <= header.blockSize[currentBlock]` (or record
   a diagnostic; strict mode stops). `loadString` must find a NUL within the image.
   `moveTo` should update `tempPeak = max(tempPeak, newPos)` for TEMP exactly as retail.
3. **TEMP has three counters** (`pos[TEMP]`, `tempMemory`, `tempPeak`). Implement all
   three. `pop()` rewinds `pos[TEMP]` only when the block being popped is TEMP; it never
   rewinds `tempMemory` or `tempPeak`.
4. **Address model for alias registration.** We do not need real memory, only block +
   position. For an object allocated/streamed at the current position in block `b`, its
   address is `{b, posAtAlloc}`. When registering a follow slot at field location
   `{fieldBlock, fieldPos}`, store the target's stream offset (`headerStreamOffset` for
   assets, or the nested data stream offset for e.g. `GfxImageLoadDef`) and type tag.
   For inserted, call `insertPointer()` (allocates VIRTUAL slot at `pos[VIRTUAL]`, align
   4, advances 4), then register that slot with the target.
5. **Alias resolution during the walk.** For a nonzero non-follow/non-inserted pointer:
   - decode block/pos from `(value-1)`;
   - validate block != TEMP, block < 9, `slotPos + 4 <= pos[block]` (retail's
     `FindSavedPointer` uses size `sizeof(void*)` for alias conversion);
   - look up the registered alias slot by `BlockAliasFixup(block, slotPos)` (or by
     `(block, slotPos)`);
   - require tag match;
   - return target (no bytes consumed);
   - on failure, record the fixup, current asset index/type/name, `dataPos`, block
     positions and reason; in strict mode stop the walk immediately.
6. **Runtime blocks 1/2/3.** Mirror `unlinker_pc` exactly: block 1 consumes no bytes and
   is not streamed; blocks 2/3 queue bytes and do not consume from `dataPos` during the
   walk. Check the unlinker's `CheckEnd` expectations for positions[1..3]; CoD4 zones
   usually have `blockSize[1..3] == 0`, but do not assume it without checking.
7. **Post-walk checks.** At the end of `Load_XAssetList`, set `pos[TEMP] = tempPeak`
   (mirroring `CheckEnd`), compare `dataPos == image.size()` and `pos[b] ==
   header.blockSize[b]` for all nine blocks. Store exact final positions in
   `m_blockPos`. If the walk completed and all match, `BlockPositionsExact()` is true.
   Any mismatch is a bug in the walker/loader model; log the first divergence with
   asset index/type/name and before/after positions.
8. **Diagnostics mode.** Support `strict=false` only for resilience in shipped game
   (so a single weird zone does not crash), but always record detailed diagnostics and
   use `strict=true` in tests/diagnostics. Never let tolerant mode hide mismatches from
   the developer log.

### 7.3 Loader decomposition

Implement one C++ method per retail loader that matters, mirroring names and order:

- `loadXAssetList` (with script string list, `XAsset[]`, per-asset dispatch)
- pointer handlers: `loadAssetPtr(type)`, `loadMaterialHandle`, `loadTechniqueSetPtr`,
  `loadImagePtr`, `loadImageLoadDefPtr` (inside `GfxTextureLoad`), `loadXModelPtr`,
  `loadXAnimPartsPtr`, `loadPhysPresetPtr`, `loadRawFilePtr`, `loadLightDefPtr`,
  `loadLocalizeEntryPtr`, etc.
- struct/array loaders: `loadMaterial`, `loadMaterialTechniqueSet`,
  `loadMaterialTechnique`, `loadMaterialPass` (if any technique pass has follow data),
  `loadGfxImage`, `loadXModel`, `loadXSurface`, `loadXRigidVertList`,
  `loadXAnimParts`, `loadXAnimDeltaPart`, `loadPhysPreset`, `loadPhysGeomList`,
  `loadRawFile`, `loadLocalizeEntry`, and map-related loaders (`loadMenu`,
  `loadMenuList`, `loadWeaponDef`, `loadFxEffectDef`, `loadGfxWorld`, `loadMapEnts`,
  etc.) as needed for the target zones.

Do not try to write a generic reflection engine; hand-port each loader from
`unlinker_pc` but keep the code table-driven where simple (for example a helper
`loadFollowArray(align, elemSize, count, registerTag)` that implements the common
follow-only array pattern). Keep the pointer-handler helper generic:

```cpp
// Models the standard asset pointer handler.
// - reads the 4-byte pointer field when streaming (handled by caller)
// - pushes TEMP
// - follow: alloc(align) in TEMP, register follow slot if field is aliasable,
//           call loader(headerStreamOffset)
// - inserted: insertPointer() in VIRTUAL, register slot, alloc TEMP, call loader
// - alias: resolveAlias(value, tag) (no bytes)
// - pop TEMP
bool loadAssetPtr(uint32_t fieldValue, bool fieldInVirtual, uint32_t fieldBlock,
                  uint32_t fieldPos, const char* tag, AssetType type,
                  uint32_t allocSize, uint32_t allocMask,
                  const std::function<bool(uint32_t)>& loader);
```

For follow/inserted, `headerStreamOffset` for the nested object is `dataPos` **before**
the object's `Load_Stream(true, allocSize)` (i.e., the stream offset of the struct
itself), which is what decoders need. For `GfxImageLoadDef`, the target offset is the
start of the loadDef struct (16-byte header + resourceSize data follow).

### 7.4 Relationship between walker and decoders

- The walker is the only code that should simulate block/stream layout during
  `Zone::Open`.
- Decoders receive `zone` plus an asset's `headerOffset` (stream offset of the asset
  struct) or an alias fixup. They parse the asset's fields directly from the inflated
  image using known offsets, following the same order as the loader to locate nested
  inline data. They do **not** re-simulate block positions or register aliases.
- When a decoder encounters a pointer field:
  - `0`: null;
  - `0xFFFFFFFF` / `0xFFFFFFFE`: nested data follows inline in the stream; compute its
    offset using the deterministic loader order (the same arithmetic the loader uses),
    or use an offset recorded by the walker for that parent asset;
  - other nonzero: call `zone.ResolvePtr`/`ResolveAlias` to get the target stream offset
    / asset and decode the target there.
- For inline follow/inserted materials in `XModel::materialHandles`, the decoder must
  compute the inline material header offset. The walker can make this trivial by
  recording, for each parent asset header offset, the nested target offsets keyed by
  semantic field (e.g., `materialHandles[i] -> materialHeaderOffset`). Even without that
  map, `SkipAssetStream` (implemented via the same loaders) lets the decoder step over
  preceding handles to reach handle `i`'s inline material. Prefer recording offsets in
  the walker to duplicating skip arithmetic, but keep `SkipAssetStream` working for
  existing call sites.

### 7.5 Performance and caching

- `OpenZoneCached` already caches inflated/walked zones by canonical path. Keep it.
  The exact walker adds little cost (one pass, no allocations of payload bytes).
- Avoid repeatedly walking the same zone for every material/image lookup. Zone cache
  should make map loading and viewmodel lookup use the same `shared_ptr<const Zone>`.
- The source files are huge; avoid unnecessary rebuilds while iterating by using scratch
  diagnostics for `fastfile.cpp` / decoders, then build the full targets when the core
  is correct.

---

## 8. Phased implementation plan

Work in small, testable phases. Do not proceed to the next phase while the current
phase's gate fails. Each phase should leave the project building and tests passing.

Before starting, make a backup copy of the files you will heavily rewrite (at minimum
`src/assets/fastfile.cpp`, `src/assets/fastfile.h`, `src/assets/xmodel_decode.cpp`,
`src/assets/material_decode.cpp`, `src/app/character_loader.cpp`,
`src/app/map_app.cpp`, `src/app/map_app.h`, `tests/test_core.cpp`) into a scratch
directory outside the repo (for example
`C:\Users\Umar\AppData\Local\Temp\opencode\backup_2026-12-29\`). There is no git repo,
so this is the only easy rollback.

### Phase 0 — Baseline and reproducible diagnostics

**Tasks**

1. Build the current game and tests to confirm the starting point:
   ```powershell
   cd C:\Users\Umar\Downloads\NewEngine
   cmd /c build.bat
   cmake --build build -j4 --target test_core
   .\build\test_core.exe
   ```
   Note any pre-existing test failures unrelated to CoD4 decoding.
2. Create a scratch diagnostic (in `$env:TEMP\opencode`) that opens
   `D:\Games\Call of Duty 4\zone\english\lobby_assets.ff` and prints:
   - header block sizes;
   - `WalkedAssets()`, `Assets().size()`, `AliasSlotCount()`, `WalkStopReason()`;
   - `BlockPosition(b)` for all nine blocks vs `Header().blockSize[b]`;
   - resolution of `0x4000fc45`, `0x40017fd9`, `0x40017fe1`, `0x40000b39`;
   - asset names/types around index 37 (`body_mp_usmc_assault`), asset 8, and any
     materials/xmodels of interest.
   The current baseline is documented in section 3.2 (temp 28684, virtual 2244949,
   aliases unresolved, etc.). Keep this tool and extend it as you implement.
3. Optionally run `unlinker_cod4.exe` on `lobby_assets.ff` / `mp_backlot.ff` to dump
   asset lists, offsets, material names and aliases for cross-checking. Set
   `UNLINK_DEBUG=1` when running it to print per-asset begin/end positions and alias slot
   registrations (`U asset ...`, `U alias slot block=4 pos=... tag=...`). This output is
   the ground truth for expected block positions and slot offsets.

**Gate:** baseline numbers reproduced; diagnostic harness compiles quickly without the
full DX11 link.

### Phase 1 — Implement exact `Walker` primitives in `fastfile.cpp`

**Tasks**

1. Add the exact state fields (`dataPos`, `pos[9]`, `tempMemory`, `tempPeak`,
   `openBlocks`, `block`, diagnostics) to a new `Walker` class. Remove `structTemp`,
   the aggregate initialization `Walker w{zone, offset, true}`, and ad-hoc
   `PushBlock`/`PopBlock` behavior.
2. Implement `align`, `moveTo`, `push`, `pop`, `alloc`, `stream`, `loadString`,
   `insertPointer`, and `registerAlias`/`resolveAlias` exactly as specified in sections
   4.3 and 7.2. Include bounds checks, block-size checks and `tempPeak` updates.
3. Add a small unit test (or use `TestBlockAliasResolution` initially) that exercises
   TEMP push/pop/rewind, tempMemory persistence, VIRTUAL persistence, `insertPointer`
   alignment/advance, and string loading length/alignment. Build `test_core` and run it.
4. Ensure `DB_InsertPointer` allocates in VIRTUAL at current VIRTUAL position, advances
   VIRTUAL by 4, and returns the slot position; do not touch `dataPos`.

**Gate:** primitive unit test passes; no loader code yet needs to be exact.

### Phase 2 — Implement top-level `XAssetList`, `Material`, `GfxImage`, `TechniqueSet` walk

**Tasks**

1. Implement `loadXAssetList` exact simulation:
   - XAssetList 16 bytes TEMP;
   - script string list in VIRTUAL (pointer array + inline strings);
   - `XAsset[assetCount]` array in VIRTUAL at exact base (lobby: 2804);
   - dispatch each asset header via pointer handler and loader;
   - record top-level assets in `m_assets` in `XAsset[]` order, with name resolved from
     the asset struct; record follow/inserted header alias slots at
     `assetArrayBase + 8*i + 4` or inserted VIRTUAL slot.
2. Port `MaterialHandle`/`Material`, `MaterialTechniqueSet`/`MaterialTechnique`/
   `MaterialPass`, `GfxImage`/`GfxTextureLoad`/`GfxImageLoadDef`, and the simple
   follow-only texture/constant/state arrays. Implement the standard asset pointer
   handler helper and use it for `MaterialHandle`, `MaterialTechniqueSetPtr`,
   `GfxImagePtr`.
3. For `MaterialTextureDef` image pointers, register follow slots at VIRTUAL
   `entry+8` with tag `"GfxImage"` and inserted slots via `insertPointer`. For
   `GfxImageLoadDef`, register inserted slots with tag `"GfxImageLoadDef"` and record
   target stream offsets; follow loadDef slots inside TEMP images are not aliasable but
   record the target for diagnostics.
4. Handle `PhysPresetPtr`, `RawFilePtr`, `GfxLightDefPtr`, `LocalizeEntryPtr` and any
   other pointer handler encountered in the lobby zone. If a type's loader is not yet
   implemented, stop the walk with a precise diagnostic instead of guessing.
5. Implement `SkipAssetStream(zone, type, offset, endOffset)` using the same loader
   code in a "stream-only" mode (fresh Walker with `dataPos=offset`, no alias
   validation required for stream advancement; still follow the exact byte order).
6. Run the lobby diagnostic. **Expected:** `BlockPosition(0) == 368`,
   `BlockPosition(4) == 2245493`, and all nine blocks match the header exactly; the walk
   completes all top-level assets (no `WalkStopReason`); alias slots for `0x4000fc45`,
   `0x40017fd9`, `0x40017fe1`, `0x40000b39` are recorded at VIRTUAL 64580, 98264, 98272,
   2872 with the right type tags.

**Gate:** lobby block end positions match exactly. If not, find the first asset where
`pos[b]` diverges from `UNLINK_DEBUG=1` output and fix that loader before continuing.
Do not proceed with a 44-byte VIRTUAL drift.

### Phase 3 — Implement `XModel`, `XSurface`, `XAnimParts` walk

**Tasks**

1. Port `XModelPtr` handler and `Load_XModel` exact order from section 5.4:
   name, boneNames, parentList, quats, trans, partClassification, baseMat, surfs,
   materialHandles, lodInfo, collSurfs, boneInfo, scalars, physPreset, physGeoms.
2. Port `XSurface`, `XRigidVertList`, collision tree arrays, `XModelCollSurf`/
   `XModelCollTri`, `XBoneInfo`, `DObjAnimMat`, and `PhysGeomList`/`PhysGeomInfo`/
   `BrushWrapper` to the extent they appear in the lobby and target map zones.
3. Port `XAnimPartsPtr` and `Load_XAnimParts`, including delta part trans/quat nested
   data, indices union (byte vs u16 based on `numframes < 256`), random arrays and notify.
4. Register xmodel material handle slots: the handles array is streamed in VIRTUAL
   (`handlesBase`), each follow entry slot is at `handlesBase + 4*i` with tag
   `"Material"`, inserted entries allocate a new VIRTUAL slot and register it. Record
   target material header stream offset for both follow and inserted entries so
   decoders can decode inline materials.
5. Ensure VERTEX/INDEX block positions advance exactly for vertex/index data
   (`verts0` align 16, `32*vertCount`; `triIndices` align 16, `6*triCount`; rigid vert
   list/collision tree alignments per loader). VERTEX and INDEX are large
   (`vertex=9199648`, `index=1914092` in lobby) and sensitive to alignment errors.
6. Re-run lobby diagnostic. **Expected:** exact block end positions still hold; asset
   `body_mp_usmc_assault` at stream offset 1272263 decodes as 51 bones, 5 LOD0 surfaces
   with handle `0x4000fc45`; head surfaces reference `0x40017fd9`, `0x40017fe1`,
   `0x4000fc45`; alias slots resolve to real material assets with names like
   `mc/mtl_usmc_body_mp`, etc.

**Gate:** exact lobby positions + correct body/head alias resolution + no walk stop.

### Phase 4 — Wire alias resolution into decoders (`xmodel_decode.cpp`, `material_decode.cpp`)

**Tasks**

1. Update `xmodel_decode.cpp`:
   - resolve `materialHandles[i]` alias via `ResolveAlias(..., AssetType::Material)` and
     use the resolved asset's `headerOffset`/name to decode its material;
   - for follow/inserted handles, compute or obtain the inline material header stream
     offset correctly (do not assume it is immediately after the xmodel header; use
     exact skip/recorded offset);
   - verify `trans` stride `12 * j`; verify bone names via script strings; verify parent
     indices, bind pose source, LOD0 surfaces, vertex stride 32, bone weights/indices and
     tri index decoding;
   - log unresolved/type-mismatched handles with fixup, surface index and reason.
2. Update `material_decode.cpp`:
   - use `ResolvePtr`/`ResolveAlias` for technique-set pointer aliases; parse the
     technique set at the resolved stream offset (don't bail with a warning if the alias
     is valid);
   - resolve texture table image aliases to the real `GfxImage` header stream offset;
   - ensure `DecodeMaterialAt` can decode materials that were loaded inline through an
     xmodel (header stream offset in TEMP) as well as top-level materials;
   - keep external `.iwi`/`.iwd` and embedded `GfxImageLoadDef` decoding; make warnings
     precise (alias unresolved, tag mismatch, out of bounds, implausible header).
3. Update `character_loader.cpp` surface material assignment to use the resolved material
   offsets/names (dedup by offset/name) and log per-surface handle, resolved material,
   texture presence and color texture availability.

**Gate:** run the character load diagnostic (or game lobby) with retail files. **Expected:**
all 12 body+head LOD0 surfaces assigned real materials (not 3/12), all three material
aliases resolved to real materials, textures decode with color maps; technique-set
block-alias warnings disappear or are only for genuinely unsupported aliases.

### Phase 5 — Character skeleton, bind pose and animation

**Tasks**

1. Fix bone matching: verify script-string array contents/indices (`boneNames` values
   index `zone.ScriptStrings()`); `DecodeXModel` should produce all body bones (51) and
   head bones with correct names/parents. Verify `Skeleton::AddBone` parent ordering and
   name lookup.
2. Fix bind pose: use the correct xmodel bind data (baseMat/quats/trans with trans
   stride 12) so the rest pose is a standing character, not collapsed/lying down.
   Verify units/scale (cm vs m) and coordinate convention between xmodel and engine.
3. Fix animation conversion in `character_loader.cpp`:
   - quat replaces bind quat; anim translation is an offset added to bind translation
     for non-root bones; root handling per retail;
   - ensure `DecodeXAnim` parses track types 0..8, delta parts, indices and frames
     correctly; track bone names match skeleton bones (log unmatched track names once,
     not per frame);
   - `AnimPosePlausible` should pass for `casual_stand_idle`; log bone positions
     (`tag_origin`, `j_spine4`, `j_head`) and height/extents when it fails.
4. Fix head selection/lookup: `head_mp_usmc_tactical_mich` should resolve to the actual
   configured head asset in the zone (or an explicitly logged substitution reason if
   truly absent). Do not silently substitute `..._stripes_nomex` due to fuzzy keyword
   matching.
5. Verify neck attach bone world position is sane (not `-8.4 0.0 131.5 cm` unless that
   is genuinely the attach point in the asset; check against head bone/attach tag).
6. Verify skinning: bone index remap body→combined skeleton, weights normalized,
   vertex/index counts and ranges correct; no giant triangles or collapsed limbs.

**Gate:** lobby character renders as the USMC assault character with real textures,
correct standing idle pose and plausible motion; log shows all/most bones matched,
plausible pose, 12/12 surfaces material-assigned, real head asset.

### Phase 6 — Map zones and real map materials

**Tasks**

1. Fix the walker so `common_mp.ff` and `mp_backlot.ff` walk completely (no stop at
   `callvote.menu` or `vehicle_80s_sedan1_silv_destructible_mp`). Port the exact loaders
   for the asset types in those zones: `Menu`/`MenuList` (UI expressions/statements),
   `Weapon`, `Fx`, `ImpactFx`, `MapEnts`, `GfxWorld`, `ClipMap`, `ComWorld`,
   `GameWorldMp`, etc. Confirm with the walker's first-divergence diagnostic.
2. Load the actual per-map zone for the selected `game.map` in addition to shared zones.
   Map from `map_source/mp_lobby.map` / `mp_backlot` to the corresponding
   `zone/english/mp_<name>.ff` (or whatever the config/map name maps to); log every zone
   opened, its asset count, walked count and block-position exactness.
3. Decode `GfxWorld`/map geometry and material references using the real map zone's
   assets. Ensure `CodMapMaterial` lookup uses the map's material assets/references
   first (and/or alias-resolved materials) rather than falling back to keyword ranking
   over unrelated zones.
4. Keep `CodMapMaterialFallbackCandidates` only as a last-resort fallback for missing/
   procedural surfaces; verify its filter excludes `gfx_`, `bullethit`, `impact`,
   debris/grass/character materials and prefers real `mc/` world materials. Log when the
   fallback is used and why.
5. Verify map geometry UVs/materials/textures render real world surfaces (not cartoon
   flat colors); inspect a few known map materials and their `.iwi`/embedded textures.

**Gate:** `mp_lobby.ff` and `mp_backlot.ff` walk to completion with exact block positions;
map session renders real map materials from the map zone; no decal/impact/grass fallback
on real map surfaces.

### Phase 7 — Real weapon viewmodels

**Tasks**

1. Instrument viewmodel selection in `map_app.cpp`: log catalog id/name, candidate list,
   which zones were searched, how many viewmodel xmodels are in those zones, the exact
   lookup key/prefix used, and whether failure is "not found", "decode failed" or
   "materials failed".
2. Verify `CodViewModelCandidates` / `RankCodViewModelNames` are actually called on the
   live path (not dead helpers). Normalize lookup names consistently with `Zone::Find`
   and how xmodel names are stored (for example whether names include `xmodel/` prefix;
   `DecodeXModelByName`/`StripAssetPrefix` handle prefixes in some places). Prefer exact
   candidate matches, then variants actually present in the zones, with deterministic
   ranking; log the chosen asset.
3. Ensure the correct zone for the current map/weapon is loaded so `viewmodel_*_mp`
   assets are available. If a catalog weapon's viewmodel is in another zone, load it or
   map the catalog entry to the real asset name.
4. Decode the chosen viewmodel `XModel` with the same corrected decoder; ensure its
   nested materials/textures decode (material handles may be follow/inserted/alias).
5. Render the real viewmodel (including `viewmodel_base_viewhands` if that is how CoD4
   viewmodels are assembled) instead of procedural gun. Fix HUD/catalog mismatch so the
   shown weapon name/model correspond to the actual decoded viewmodel (for example
   `AR-416 + RED DOT` must map to its real viewmodel asset or the catalog label must
   match the real weapon chosen).
6. Keep procedural viewmodel only as an explicit last-resort fallback when no real
   asset exists in any loaded zone; never use it when a matching `viewmodel_*` asset
   decoded successfully.

**Gate:** runtime log shows the chosen real `viewmodel_*` asset and its decoded
materials; in-game first-person weapon renders real CoD4 viewmodel/texture; HUD weapon
name/model consistent.

### Phase 8 — Hardening, diagnostics, performance and regression tests

**Tasks**

1. Remove dead approximate walker code and any temporary hacks (`structTemp`, ad-hoc
   `Array` skipping that is not exact, unused `SkipAssetStream` approximations).
2. Add diagnostics to `Zone::Open` / `WalkStopReason` / logs: asset index, type, name,
   dataPos, block positions at failure, first block divergence, unresolved alias fixup
   and expected tag, alias slot count. Keep logs concise in normal runs and verbose under
   an env/config flag (for example `NE_FF_DEBUG=1`).
3. Add unit/regression tests (section 14) for primitives, asset list, aliases, material
   slots, xmodel trans stride, anim offset, block end positions on a synthetic zone if
   practical, and real-zone smoke tests guarded by file existence.
4. Re-run `test_core`, `NewEngine` lobby and map sessions, and verify no regressions in
   audio/networking/mods/cooker.
5. Measure load time; keep `OpenZoneCached` effective, avoid re-walking zones, and ensure
   lobby stall does not return (zone cache was added to fix a 9.5 s stall).

**Gate:** all tests pass, acceptance criteria in section 16 met, no debug spam in normal
logs.

---

## 9. Decoder wiring details

This section is about the code that consumes `Zone` after `Zone::Open`. The walker must
be exact first; these changes make decoders use the walker's alias map and handle inline
data correctly.

### 9.1 Pointer field classification helper

Both `xmodel_decode.cpp` and `material_decode.cpp` have a local `Reader` with:

- `IsFollow(fixup)`: currently returns true for both `kPtrFollow` and `kPtrTemp`;
- `Ptr(fixup, inlineCursor, out)`: returns `inlineCursor` for both follow and inserted;
  returns `zone.ResolvePtr(fixup, out)` for other nonzero values; false for null.

That is a good base, but keep these distinctions:

1. **Follow vs inserted are not always interchangeable in retail loaders.** The
   standard asset pointer handlers (`Load_MaterialHandle`, `Load_MaterialTechniqueSetPtr`,
   `Load_GfxImagePtr`, `Load_XModelPtr`, `Load_XAnimPartsPtr`, `Load_GfxTextureLoad`'s
   loadDef) accept `follow OR inserted` and allocate an inserted VIRTUAL slot for `-2`.
   Other fields accept **follow only** and treat `-2` differently or not at all, for
   example:
   - `Material.textureTable`, `Material.constantTable`, `Material.stateBitsTable`:
     branch is `DB_IsFollowingPtr` only; `-2` goes to `DB_ConvertOffsetToPointerT`
     (which, for a saved pointer `-2`, would decode block 15/pos ... and fail). Such
     fields are never inserted in valid data, but decoders should mirror the branch:
     inline bytes only for `kPtrFollow`, alias resolution only for other nonzero.
   - `XSurface.verts0`, `XSurface.vertList`, `XSurface.triIndices`: retail uses
     `DB_IsFollowingPtr` only for these (see `load_r_xsurface.cpp`); `-2` is not an
     inline mode.
   - `XRigidVertList.collisionTree`: follow only (`tree == kPtrFollow`).
   - `XModel.boneNames/parentList/quats/trans/partClassification/baseMat/surfs/
     materialHandles/collSurfs/boneInfo/physGeoms`: `Load_XModel` branches on
     `DB_IsFollowingPtr` only; inserted does not allocate inline there. (The
     `materialHandles` **entries** are loaded via `Load_MaterialHandleArray`, which
     accepts `-2` per entry.)
   - `XModelPtr`, `MaterialHandle`, `MaterialTechniqueSetPtr`, `GfxImagePtr`,
     `GfxImageLoadDef` pointer, `XAnimPartsPtr`, etc.: accept `follow OR inserted`.
   Decoders should use separate helpers `IsFollowStrict(v)` (`v == kPtrFollow`) and
   `IsInlinePtr(v)` (`v == kPtrFollow || v == kPtrTemp`) and choose per field according
   to the loader. `SkipAssetStream` (walker) must already use the exact rule; decoders
   must agree with it or their inline cursors will drift relative to the walker.
2. **Alias values consume no inline bytes.** When a pointer is neither follow nor
   inserted, the decoder must not advance `cursor`; it resolves through
   `ResolvePtr`/`ResolveAlias` (or leaves it unresolved with a warning). This is
   especially important for `XSurface` arrays, image pointers, technique-set pointers and
   material handles.
3. **Type checks.** `ResolveAlias(fixup, expectedType)` returns `nullptr` for unknown
   types; log the fixup and expected type instead of silently using offset 0.
4. **Recorded target offsets.** `ResolvePtr` should return the target's stream offset
   (start of the struct/data) for any registered tag, not only top-level asset headers.
   If a target is a top-level asset, the stream offset equals its `headerOffset`.

### 9.2 `material_decode.cpp`

Current flow in `DecodeMaterialAt(zone, off, roots, error, warnings)`:

- reads `Material` at `off` (80 bytes), counts at `off+58` (textureCount), `+59`
  (constantCount), `+60` (stateBitsCount), `+61` (stateFlags); `sortKey` at +5;
  technique indices at +24;
- sets `cursor = off + 80` for inline/referenced follow data;
- reads `name` from `Material.info.name` at `off+0`, follow string inline at `cursor`
  (advances by `len+1`);
- reads `techniqueSet` pointer at `off+64`:
  - follow/inserted: if cursor valid, `techOff = cursor`, reads technique set name via
    its `name` pointer, then `SkipAssetStream(TechniqueSet, cursor, techEnd)` to advance
    `cursor`; **this requires `SkipAssetStream` to be exact** and must handle the full
    34-technique set layout (including passes/strings and any nested data). If skip
    fails, `cursorValid=false` and all later inline fields become unreachable;
  - alias: `r.Ptr` → `ResolvePtr` → `techOff`; read name from target stream offset;
  - warning currently says "technique set is a block alias (already loaded); name
    unresolved" when the name is empty. Once alias resolution works, this should
    disappear for valid aliases; replace with a real reason (unresolved slot, tag
    mismatch, or implausible target header).
- `textureTable` at `off+68`:
  - follow only inline: table at `cursor`, advance `12*textureCount`;
  - alias: `ResolvePtr` to table stream offset (if the table array was ever a slot
    target; usually the table is inline follow and only entries are aliasable);
  - each entry `entry = tableOff + 12*i`: `nameHash` @entry+0, sampler @+6, semantic
    @+7, `u.image` @+8. For each nonzero image field:
    - follow/inserted: image starts at `cursor` (if cursor valid), decode with
      `DecodeImageAt(..., &inlineEnd)` and set `cursor = inlineEnd`. **It is critical that
      `DecodeImageAt` consumes exactly the image's stream bytes**: `GfxImage` header (36)
      + name string bytes (if follow) + `GfxImageLoadDef` 16-byte header + resourceSize
      bytes (if follow/inserted) + any other inline fields, in retail order. If
      `DecodeImageAt` over/under-consumes, every later image pointer and the following
      constant/state tables are read at the wrong offset.
    - alias: `ResolvePtr(imageFixup, imageOff)`, `DecodeImageAt(zone, imageOff, ...)`;
      this is the common case for shared textures and must work once walker records
      VIRTUAL `entry+8` "GfxImage" slots.
    - `semantic == 11` (`kTsWaterMap`, water): current decoder warns and skips. For
      full fidelity, decode the water texture pointer (`water_t` follow struct, image at
      `water+64` per summary) or at least consume its stream bytes correctly when
      computing cursor (otherwise inline cursor drifts for materials with water).
    - fill `slot.imageName`, `texture`, `embedded`, dimensions/format, `srgb` flag; set
      `def.colorMap/normalMap/specularMap/detailMap` from slot names (`SlotNameFor`
      maps semantic/name hash).
- `constantTable` at `off+72`: inline follow table at `cursor`, **32 bytes per entry**
  (`kConstantDefSize = 32`, not 20), advance `32*constantCount`; alias via `ResolvePtr`.
  Read name at entry+4 (12 bytes), literal at entry+16 (4 floats). Recognize
  `colorTint`/`diffuseColor`/`tint`.
- `stateBitsTable` at `off+76`: inline follow table at `cursor`, `8` bytes per entry,
  advance `8*stateBitsCount`; alias via `ResolvePtr`. Pick entry from technique index at
  `off+24 + kTechniqueLit/Unlit`; derive blend/state via `DeriveState`.
- After decode, if `def.name` empty, `DecodeMaterial` substitutes `asset.name`. For
  inline material decode by offset (`DecodeMaterialAt` direct), the name may need
  fallback to the name captured from the xmodel handle/`SkipAssetStream` if the inline
  name string pointer is an alias; ideally resolve alias strings through the alias map
  too (or read name from the inline follow slot before calling).
- `DecodeMaterialByName`: exact `zone.Find(name, Material)` first, then suffix/BaseName
  match. Keep deterministic; do not fuzzy-match unrelated materials. Also scan nested
  assets if `zone.Assets()` includes them; otherwise alias-resolved materials are decoded
  by offset, not by name. Log if duplicate names exist.

Texture decoding (`DecodeImageAt` / `DecodeLoadDef` / `LoadExternalIwi`):

- `GfxImage` layout used by decoder: name pointer at `off+32`? Wait current `ResolveImage`
  reads `r.U32(off + 32)` as name pointer; `GfxImage` name field is at the end of the
  36-byte header? Let's verify: `Load_GfxImage` calls `Load_XString(&varGfxImage->name)`
  first, then mapType/cardMemory/dims/texture. If name were at offset 32, it would be
  after those fields? Actually `GfxImage` struct layout in CoD4 likely:
  `name` pointer at +0? Hmm `ResolveImage` uses `off+32` for name. `Load_GfxImage` calls
  `Load_XString` first, which reads field at `&name`; field ordering in C struct could
  place name at +32 while loader order is name first. Loader order does not have to match
  struct field offset order. `material_decode.cpp` uses `off+32` for name, so keep that
  and verify against `GfxImage` struct in unlinker headers. The walker only cares about
  stream order (name string first after 36-byte header). Decoder must use struct field
  offsets consistently.
- `DecodeImageAt` must look at the `texture.loadDef` pointer field (field offset per
  struct) and handle follow/inserted (loadDef struct at computed inline cursor) vs alias
  (`ResolvePtr` to loadDef stream offset, tag `"GfxImageLoadDef"`). `DecodeLoadDef`
  validates D3D format, resourceSize, dimensions, consumes `16 + resourceSize`, and
  copies/unpacks pixels. For embedded 36-byte header it reads width/height/depth/mapType
  and name; for external `.iwi` it resolves via image roots and `.iwd` archives
  (`ImageRootsFor`, `Cod4SearchRoots`, `LoadExternalIwi`).
- `ResolveImage` fallback scans `zone.Assets()` for `AssetType::Image`; make sure the
  walker populates `ZoneAsset::name` for images (resolved from the image's name XString
  via alias or inline stream), otherwise name-based lookup fails and falls back to
  external `.iwi` even when the image is embedded in the zone. With alias resolution,
  prefer direct `DecodeImageAt` at resolved target offset over name scan.

### 9.3 `xmodel_decode.cpp`

`DecodeXModel(zone, asset, strings, error)` currently:

- reads xmodel at `base = asset.headerOffset`, `cursor = base + 220`.
- Name: reads `base+0` pointer, inline string at `cursor`, advances by `len+1`.
- Counts: numBones @base+4 u8, numRootBones @+5, numSurfs @+6; reject >128 / >64.
- Bone arrays via `takeArray` in order:
  - `boneNames` field +8, `2*numBones` bytes;
  - `parentList` +12, `numBones-numRootBones` bytes (byte values are distance back to
    parent, `parent = i - back`);
  - `quats` +16, `8*numNonRoot` bytes (4 int16 per bone, normalized /32767; verify
    component order x,y,z,w);
  - `trans` +20, `16*numNonRoot` streamed bytes, but values at **`12*j`** (3 floats per
    bone);
  - `partClassification` +24, `numBones` bytes;
  - `baseMat` +28, `32*numBones` bytes (DObjAnimMat: quat[4] float, trans[3] float,
    transWeight float); used for world bind `bindWorldRot/bindWorldPos` for all bones,
    and for root bones' local bind quat/pos.
- **Bug to fix in `takeArray`:** it currently passes `unconditional=true` for `surfs`,
  `materialHandles`, `collSurfs`, `boneInfo`, which assumes the array is always inline
  even when the pointer value is an alias. Retail only streams inline when pointer is
  follow (for these fields; inserted not accepted per `Load_XModel` branches). Fix:
  - `fixup == 0`: absent (require count 0 where applicable);
  - `fixup == kPtrFollow`: inline at `cursor`, advance bytes;
  - `fixup == kPtrTemp`: check retail branch; for these `Load_XModel` fields retail uses
    follow-only, so treat as unsupported/alias-style failure or verify; do not consume
    inline bytes unless the exact loader does;
  - other nonzero: alias; resolve via `ResolvePtr` (if target array stream offset is
    recorded) or mark pointer unresolved; do **not** advance `cursor`.
  Note: `surfs`/`materialHandles` array pointers are usually follow in the lobby, so the
  current bug may be latent; fix it before decoding other models/maps.
- Surface reading:
  - `surfs` array at `cursor` (56 bytes each), stream bytes followed by each surface's
    nested data in loader order: `vertsBlend` (field sb+24? verify struct offsets),
    `verts0` (field sb+28, `32*vertCount` bytes, VERTEX align 16), `vertList` (sb+36,
    `12*vertListCount` bytes, plus collision trees for follow tree pointers: tree struct
    40 bytes, nodeCount@24, nodesPtr@28, leafCount@32, leafsPtr@36; nodes streamed
    inline after all vertList entries? **Verify exact order in `Load_XRigidVertList`**:
    the walker must match; current decoder advances tree bytes immediately per
    `tree == follow` after the vertList array, which matches if collision trees follow
    the whole vertList array in entry order), then `triIndices` (field sb+12,
    `6*triCount` bytes, INDEX align 16). Note stream order in `Load_XSurface` is
    vertsBlend, verts0 (VERTEX), vertList, triIndices (INDEX), despite struct field
    offsets; the decoder's `cursor` must follow loader order, not field offset order.
  - `blendCounts` at sb+16 (int16[4]) determine `vertsBlend` byte size:
    `2*(max(0,vc0) + 3*max(0,vc1) + 5*max(0,vc2) + 7*max(0,vc3))`.
  - `verts0` decoding: 32-byte packed vertex: pos @+0 (3f), packed texcoords u32 at +20
    (half u high, v low), normal unit vec at +24, tangent at +28; blend data
    `vertsBlend` shorts: base bone first, then (boneOffset, weight) pairs per weight
    stage; bone index = boneOffset >> 6 (64-byte DObjSkelMat stride), weight = short /
    65535; base weight = 1 - sum of other weights. Rigid vertList gives default bone
    (boneOffset >> 6) and vertex range `vertCount`.
  - `triIndices` are u16 indices per surface, remapped by `surf.firstVertex` when merged.
  - LOD info: `lodInfo[4]` at base+40, 28 bytes each (dist float, numsurfs u16,
    surfIndex u16, partBits 16 bytes); `numLods` at base+196 i16; surface list for LOD l
    uses `surfIndex .. surfIndex+numsurfs` (decoder uses `first` from lb+6, count lb+4;
    verify offsets vs struct). Bounds: radius @168, mins @172, maxs @184.
- Material handles and nested materials:
  - `materialHandles` array (4*numSurfs bytes) is in the inline cursor after surfs data.
  - Each handle value:
    - `kPtrFollow` or `kPtrTemp`: inline material header at `cursor`; record
      `surfMaterialOffsets[s] = cursor`; get name from the material's inline name if
      possible; then `SkipAssetStream(Material, cursor, end)` and `cursor = end`.
      **Do not assume the inline material name string is at `cursor+80` unconditionally**:
      if the material name pointer is an alias to an existing string, there are no
      inline name bytes; if follow, name is at `cursor+80` in stream order (right after
      the 80-byte Material struct). The current code reads `cursor+80` when ptr is
      follow/temp, which is right for follow; for alias string, resolve or leave empty
      and let `DecodeMaterialAt` read it.
    - other nonzero: alias; `zone.ResolveAlias(mfix, AssetType::Material)` must return
      the real target asset/name/headerOffset. Log if unresolved with fixup, surface
      index, xmodel name and stream offset. Do **not** fall back to grey silently.
  - `SkipAssetStream` must be exact for Material and its nested TechniqueSet/passes and
    GfxImage/loadDef data. If it is approximate, `cursor` drifts and later handles are
    decoded at wrong offsets (leading to bogus materials or "nested material out of
    bounds").
- `DecodeXModelByName`: uses `zone.Find(name, XModel)`. Ensure `Zone::Find` can find
  top-level xmodels by their real streamed name (asset names currently populated by
  walker from name field); handle optional `xmodel/` prefix consistently at callers
  (`StripAssetPrefix` in character loader), or normalize in `Find` with exact-first and
  logged fallback. Do not silently return the first fuzzy substring match.
- `DecodeXAnim` / `DecodeXAnimByName`: verify the exact `XAnimParts` field offsets and
  delta part layout after walker fixes. Add diagnostics for unmatched track bone names
  (map track names to skeleton), key/frame counts, track types and total frames; check
  byte vs short index mode (`numframes < 256`).

### 9.4 `SkipAssetStream`

`SkipAssetStream(zone, type, offset, endOffset)` is used by both decoders to step over
nested assets/material data. Implement it by running the **same** walker loader method
for `type` in stream-only mode starting at `dataPos = offset`, returning the resulting
`dataPos` as `endOffset`. Requirements:

- It must not consult or mutate the zone's alias map for bytes (alias pointers consume
  zero bytes; follow/inserted consume exactly as retail). It can skip type validation.
- It must model every nested loader that can appear under `type` (for Material:
  technique set + 34 techniques/passes/strings, texture table + inline images/loadDef,
  constants, state bits, water if present; for TechniqueSet: names + 34 techniques).
- Add a unit test using a synthetic Material with inline technique set/image and verify
  `endOffset - offset` equals the walker's expected inline span. A mismatch here causes
  the exact class of bugs seen in material cursors and xmodel nested materials.
- `SkipAssetStream` for a type whose loader is not modelled returns false with a clear
  reason (do not silently return `offset`).

---

## 10. Character, skeleton, skinning and animation

Files: `src/app/character_loader.cpp`, `src/assets/xmodel_decode.cpp`,
`src/app/lobby_app.cpp` (renderer integration), `src/app/map_app.cpp` (if character
rendering is shared).

### 10.1 Load pipeline overview (`LoadLobbyCharacter`)

Current high-level flow:

1. Resolve zones from `desc`/config: `lobby.assets` (default
   `zone/english/lobby_assets.ff`), search roots from `game.cod4Path` / retail install,
   fallback zones. All opens use `OpenZoneCached` (shared `Zone` cache).
2. Find body xmodel by descriptor name (`lobby.body`, default `body_mp_usmc_assault`),
   with `StripAssetPrefix` (`xmodel/`, `xanim/`) and ranked candidate fallback.
   Decode via `DecodeXModelByName`.
3. Convert body model bones to engine `Skeleton` (`ConvertSkeleton`):
   - reject empty bones, > `kMaxBones`, non-finite bind positions;
   - `bind.position = bindPos * scale` (CoD4 inches to engine units, typically `scale =
     0.0254` for meters or 2.54 cm; check caller);
   - `bind.rotation = normalize({bindRot.x, bindRot.y, bindRot.z, bindRot.w})`;
   - `out.AddBone(name, parent, bind)` parents precede children; `FinalizeBindPose()`.
4. Append body LOD0 surfaces (`AppendModelSurfaces`) into merged skinned mesh; record
   `CharacterSurfaceRange` with material name/offset/handle fixup, index range, vertex
   range; validate indices within surface range; normalize bone weights and remap bone
   indices.
5. Head: if `desc.headName` nonempty, find head xmodel, decode, merge by bone name:
   - `attach = out.skeleton.Find(kHeadBone)` (tag/neck bone);
   - build `boneRemap` mapping each head bone to body skeleton index if a bone with the
     same name exists (else attach bone);
   - append head LOD0 surfaces; compute head attach transform.
   - Current source uses `RankedCandidates` with keywords like `head_`, head name
     fragments, etc., which explains substitution `head_mp_usmc_tactical_mich` →
     `head_mp_usmc_tactical_mich_stripes_nomex` if exact name lookup fails. **Fix:** try
     exact configured name first; only if genuinely absent, rank with explicit logged
     reason, and never silently choose a different variant when exact exists.
   - Neck attach computation: prefer body `j_head`/`tag_origin` bind world transform
     from the model (`hasBindWorld` + `bindWorldPos`) over estimating from bounds when
     valid; verify units/scale. The observed `bindWorldPos -8.4 0.0 131.5 cm` suggests a
     wrong bone or wrong bind transform; log the chosen attach bone and its source
     (model bind world vs bounds estimate).
6. Idle animation (`lobby.idle`, default `casual_stand_idle`): decode `XAnimParts`,
   find matching clip by name, convert (`ConvertCodAnim` → `ConvertAnim`):
   - for each track, look up bone by name in merged skeleton (`skeleton.Find`);
   - if bone has parent, `bindPos = skeleton.bones[bone].bindLocal.position`;
   - animate: quat replaces bind quat; translation = `bindPos + offset` (retail
     offset semantics); scale positions by model scale; root bones handled per retail
     (root has no parent; animation trans for root may be absolute/offset; verify);
   - `AnimPosePlausible` check compares sampled pose height/extents/reach against bind
     pose; if implausible log reason + bone positions and do **not** silently accept a
     broken clip (fallback to procedural sway only as last resort, logged clearly).
7. Decode materials for each surface range (`DecodeSurfaceMaterials`):
   - log each surface with `material name`, `handle fixup`, `materialOffset`, triangle
     count;
   - dedup by name or decoded offset;
   - prefer decoding by `range.materialOffset` (works for inline/alias-resolved
     materials), fallback by name;
   - log material `techset`, `colorMap`, normal/spec maps, texture count, per-slot
     texture info; count how many surfaces assigned and how many have color texture;
   - **Expected after fixes:** body+head LOD0 surfaces all have resolved material
     names/offsets; e.g. 12/12 surfaces assigned on the default USMC character (5 body
     + 7 head); body material `mc/mtl_usmc_body_mp`; head materials include
     `mc/mtl_usmc_tactical_mich_stripes_nomex`, `mc/mtl_accessories_mp`,
     `mc/mtl_accessories_alpha_mp`, `mc/mtl_usmc_body_mp` (per unlinked lobby data);
     each material has a decoded color texture (unless genuinely absent in asset).
8. Bounds: body bounds from vertices/model bounds; head bounds expanded/transformed;
   reject/clamp insane bounds (saneComp thresholds).

### 10.2 Bone matching and skeleton issues

- Body model has 51 bones (per unlinked lobby), but the log mentions `9/56` bones
  matched. 56 likely comes from merged body + head (or animation track count). Verify:
  - script string list is populated by walker from VIRTUAL inline strings; each
    `XModel.boneNames[i]` u16 index must map to the correct string. If the script-string
    array was walked at wrong offset or strings misparsed, bone names become empty or
    wrong and `Skeleton::Find` fails for most bones.
  - `parentList` bytes are distance-back values; `parent = i - back` must be < i;
    verify parent ordering and root count.
  - `bones[i].name` fallback `"bone_<i>"` only when script string empty; log count of
    empty names and first few names to diagnose.
  - Animation `names[]` are also script-string indices; map via same `ZoneStrings`.
    Tracks whose names don't match any skeleton bone should be logged once with the
    track name and category, not silently dropped.
- `hasBindWorld`/`bindWorldPos`: `baseMat[i]` stores world bind transforms. Verify
  `DObjAnimMat` field layout (quat[4], trans[3], transWeight) and whether `baseMat`
  entries are in model units (inches) before scaling. The head attach logic uses
  `body->bones[attach].bindWorldPos` when available; if `baseMat` parsing is off, neck
  position is wrong (`131.5 cm` ≈ 51.8 in, plausible height for neck/head attach, but
  the `-8.4` x offset and head pose must be verified visually and against `j_head` /
  `tag_origin` names). Log bone name at `attach` index; `kHeadBone` constant should be
  the right retail bone (`j_head` or `tag_head` — verify in `assets::cod4::kHeadBone`).

### 10.3 Bind pose and animation math

Retail behavior (from `character_loader.cpp` comments / `dobj_skel.cpp`):

- For non-root bones: `anim quat` **replaces** bind quat; `anim trans` is an **offset**
  added to model bind translation:
  `trans_world = parent * (anim_trans + model->trans[bone])`.
- Current `ConvertAnim` computes `bindPos` from skeleton bind local and adds offset
  scaled. Verify:
  - `XModel` bind local positions come from `trans` at stride 12 (3 floats per non-root
    bone), rotations from `quats` packed int16 / 32767 (verify quat order/convention
    matches engine).
  - `DecodeXAnim` returns per-track offsets in the right units and axis convention as
    the xmodel (both raw CoD4 axes, then scaled once when converting).
  - Root bones: check how `XAnim` stores root motion; `ConvertAnim` skips adding bind
    position when `parent < 0` (see around line 200); verify root tracks and static
    translation types 5..8.
  - `AnimPosePlausible`: samples clip at several frames; checks finite bones, height in
    `[0.4, 1.6] * bindHeight`, reach `< 3 * bindHeight`; logs `tag_origin`, `j_spine4`,
    `j_head` world positions. A real idle clip should pass comfortably; if it fails,
    inspect whether `DecodeXAnim` track category counts/indices are right (types 0..8)
    and whether delta parts/indices are parsed in retail order (delta trans/quat precede
    dataByte etc.).
- Scale: `CharacterLoadDesc`/config controls scale; ensure head/body/anim all use same
  scale and renderer expects same units. The log reports firstVert in inches and bounds
  in inches (`verify body ... in`), suggesting model data remains in inches in
  `ModelData` and conversion scales to engine units. Do not mix units in attach/anim.

### 10.4 Head selection and fallback

- Configured head: `lobby.head` default `head_mp_usmc_tactical_mich` in `config.cfg`.
- `RankedCandidates` currently ranks names containing keywords (body_/head_ etc.);
  substitution to `..._stripes_nomex` occurred because exact head wasn't found/decoded
  and ranking picked a variant. After alias/xmodel fixes:
  - verify `zone.Find("head_mp_usmc_tactical_mich", XModel)` finds the exact asset and
    `DecodeXModelByName` succeeds (log decoded head name, bones, surfaces);
  - if exact name truly absent from all searched zones, log the exact searched zones and
    the chosen ranked fallback; do not silently substitute if exact is present but
    decode failed (report decode error instead).
- Head materials/aliases: head LOD0 surfaces use `0x40017fd9`, `0x40017fe1`,
  `0x4000fc45`; after alias resolution these must map to real head/shared materials.
- Head/body surface count: default USMC body + tactical mich head yields 5 body + 7 head
  = 12 LOD0 surfaces; log `12/12` assigned if all materials decode.

### 10.5 Skinning and rendering

- Validate vertex weights: each vertex has up to 4 influences; base weight computed as
  `1 - sum(other weights)`; zero-weight fallback to bone 0 weight 1; normalize sum.
  Bone offsets in `vertsBlend` are `boneIndex << 6`; shift right 6 before clamping to
  `numBones-1`. Wrong shift leads to bone 255/exploded limbs (previous head spikes).
- Rigid `vertList` entries: `boneOffset >> 6`, count; assign sequential vertex ranges;
  used when vertex has no blend data.
- Bone remap for head: map matching bone names to body skeleton; nonmatching to attach
  bone; if most head bones do not match, log count.
- Renderer: real materials/textures must be bound per surface; no procedural color
  fallback when material assigned. Check `lobby_app.cpp`/`map_app.cpp` render code uses
  `LoadedCharacter::materials` and `surfaces[].materialIndex`; if a material index is
  -1 the renderer falls back—ensure -1 only for genuinely failed materials, and log the
  specific failure.

### 10.6 Character validation checklist

Run lobby with retail files and capture log. Check:

- `character: using CoD4 zone ...lobby_assets.ff`
- body decoded: name `body_mp_usmc_assault`, bones 51, surfaces 5, LOD0 material
  handles `0x4000fc45` (all 5) resolved to `mc/mtl_usmc_body_mp` (or its real name).
- head decoded: exact `head_mp_usmc_tactical_mich` (unless genuinely absent), surfaces
  7, handles `0x40017fd9` / `0x40017fe1` / `0x4000fc45` resolved; no unintended
  substitution warning.
- bone names non-empty; skeleton merge matches most/all 56 bones; no huge count of
  unmatched anim tracks.
- idle clip `casual_stand_idle` decoded with sane frame count/rate; `AnimPosePlausible`
  true (or clear report if not); no procedural sway fallback.
- material summary: `12/12 surfaces assigned` (or exact actual total), each material
  has colorMap with decoded texture dimensions/pixels; technique-set names real; no
  unresolved block-alias warnings.
- visual: standing USMC assault character with real camo/gear textures, head attached
  naturally, limbs not collapsed/exploded, idle breathing/motion plausible.

---

## 11. Map materials and map zones

Files: `src/app/map_app.cpp` (near `LoadCodZones`, `CodMapMaterial`, `MapGpuScene::Upload`),
`src/app/map_app.h` (`CodMapMaterialFallbackCandidates`), `src/assets/material_decode.cpp`,
`src/assets/fastfile.cpp`, `src/assets/xmodel_decode.cpp`.

### 11.1 Current map-material path

`MapGpuScene::Upload` calls `CodMapMaterial(device, renderer, surf)` for every
`MapSurfaceMesh` in the loaded cooked map. `CodMapMaterial`:

1. looks up `surf.materialName` in `CodCache().byName`;
2. calls `LoadCodZones()` once (static local cache);
3. builds `tryNames = { surf.materialName }`, plus keyword fallback names from
   `CodMapMaterialFallbackCandidates(kw, materialNames)` where `kw` is derived from
   the part after the last `/` of `surf.materialName`;
4. tries each name against every cached zone with
   `assets::DecodeMaterialByName(zone, tryName, cache.roots, ...)`;
5. converts a decoded material to `render::MaterialFromDecoded`;
6. if nothing decoded, creates a flat-colour `MakeMaterial` and increments
   `cache.flat`.

`LoadCodZones()` currently loads a fixed list:

```cpp
const char* kZones[] = {"lobby_assets.ff", "common_mp.ff",
    "code_post_gfx_mp.ff", "localized_common_mp.ff",
    "localized_code_post_gfx_mp.ff", "ui_mp.ff", "mp_lobby.ff"};
```

under each discovered `zone/english` (and `zone`) directory, through
`OpenZoneCached`. The actual map zone (`mp_backlot.ff`, etc.) is **not** in this list.
That is the first map-material defect: the map's own materials, static-model
materials and images are usually stored in the map's zone, not in `common_mp` or
`mp_lobby`.

### 11.2 Observed defects

1. **Wrong zone set.** Loading `mp_backlot` or another `mp_<map>` only searches
   lobby/common zones. Materials unique to the map are not found, so
   `CodMapMaterial` falls through to keyword candidates or flat colours.
2. **Keyword fallback previously picked decals and effects.** The old fallback did
   not exclude `gfx_*`, `bullethit`, `impact`, `decal`, `debris`, `grass_small`
   style effect materials. `CodMapMaterialFallbackCandidates` now filters `gfx_`,
   `bullethit` and `impact`, deprioritizes character materials, and prefers `mc/`
   world materials. That ranking is a safety net, not a substitute for loading the
   real map zone and resolving the actual material.
3. **Zone walks stop early on real files.** Current diagnostics:
   - `common_mp.ff` stops at asset 2, `menufile` `ui_mp/scriptmenus/callvote.menu`,
     reason `menu statement count implausible`;
   - `mp_backlot.ff` stops at an `xmodel`
     `vehicle_80s_sedan1_silv_destructible_mp`, reason
     `xmodel counts implausible`.
   When a walk stops, later assets (materials, images, xmodels, weapons) are not
   enumerated or walked, so map/viewmodel lookup fails even though the bytes are
   present in the inflated image.
4. **Static cache is process-global and never reset.** `CodCache()` is a static
   local. `CodCache().byName` stores renderer material IDs. If the map session is
   destroyed and a new map is loaded (or a different map is selected), those IDs
   can refer to a different `SceneRenderer`. Also `cache.tried` makes the map zone
   set immutable for the process lifetime. This must become a per-map or
   per-renderer cache, or be explicitly cleared in `MapGpuScene` teardown.
5. **Material names in cooked maps may not be real CoD4 asset names.** Radiant
   `.map` material names (for example `terrain/grass`, `props/trunk`,
   `vertexcolor`) are often synthetic cooks produced by `ne_cooker` or the map
   model. Real CoD4 map geometry uses `GfxWorld` static/draw model surfaces whose
   materials are referenced by actual material pointers/handles. If the engine's
   cooked map only preserves names, exact name matching must be tried first, then
   a normalized match (case, path suffix, `mc/` prefix), and only then a logged
   keyword fallback.

### 11.3 Target map-zone loading

1. Determine the active map name from `game.map` / the loaded map path / spawn
   metadata. Normalize to a zone stem:
   - `map_source/mp_backlot.map` or `mp_backlot` -> `zone/english/mp_backlot.ff`;
   - `mp_lobby` -> `mp_lobby.ff`;
   - custom maps may have a sibling `.ff` next to the `.map` or under
     `zone/english`.
2. Load, in order and de-duplicated by canonical path:
   - the map zone (`mp_<map>.ff`) first or at least before fallback ranking;
   - `common_mp.ff` (shared weapons, viewmodels, common materials/effects);
   - `code_post_gfx_mp.ff`, `localized_common_mp.ff`,
     `localized_code_post_gfx_mp.ff`, `ui_mp.ff`, `mp_lobby.ff` if present;
   - for the lobby, `lobby_assets.ff` as configured by `lobby.assets`.
   Keep any configured extra zones (for example `lobby.assets` can be a
   comma/semicolon-separated list if supported; otherwise respect the config key).
3. Hook the population into `MapGpuScene::Upload` (which knows the `LoadedMap` and
   its path) rather than an untracked global `LoadCodZones()`. A reasonable design:
   - `CodMaterialCache` is owned by `MapGpuScene` (or keyed by renderer/map);
   - `EnsureCodZonesForMap(const LoadedMap&)` opens the zone set once for that
     upload and logs `map materials: zones for '<map>': ...`;
   - `Clear()` on `MapGpuScene::Clear` / session shutdown resets `byName`,
     `textured`, `flat`, and any stored zone references.
   If the lobby and map share `OpenZoneCached`, sharing the immutable `Zone`
   objects is fine; sharing GPU material IDs is not.
4. Before `CodMapMaterial` consumes a name, if the cooked map representation
   carries an actual zone material index or path (for example from `GfxWorld`
   static model surfaces), use it directly. Add that reference to `MapSurfaceMesh`
   or the cooked material table if missing; do not discard real material identity
   during cooking and then try to guess it back.
5. Real CoD4 map `GfxWorld` decoding (`SkipGfxWorld` currently only skips it)
   already walks nested `Material` and `XModel` assets through `PtrAsset` and
   records them in `Zone::Assets()`. Once the walker is exact, map-specific
   material assets will appear there. `CodMapMaterial` should search the map zone
   first, then common zones.

### 11.4 Exact-first material resolution

For a requested `surf.materialName`:

1. **Exact match** in the map zone via `DecodeMaterialByName`.
2. **Exact match** in common/lobby zones.
3. **Normalized match**: strip a `material/` prefix if present, try with and
   without `mc/`, compare basenames, case-insensitively only as a logged
   fallback. Do not let normalized matching override an exact match.
4. **Asset offset resolution** when the surface carries a material pointer alias
   or offset: resolve via `Zone::ResolveAlias(fixup, AssetType::Material)` /
   `ResolvePtr`, then `DecodeMaterialAt` at the target header offset. This is the
   preferred path for real `GfxWorld`/`XModel` surfaces and does not depend on
   names.
5. **Keyword fallback** only if steps 1-4 genuinely fail. Keep
   `CodMapMaterialFallbackCandidates` constraints: exclude `gfx_`, `bullethit`,
   `impact`, decal-like names; prefer `mc/` world materials; never pick
   character/viewmodel materials for world geometry. Log
   `map materials: '<requested>' unresolved, using fallback '<real>'`.
6. **Flat colour** only when no real material can be decoded. Log each unresolved
   name once with the zones searched and the reason every candidate failed.

### 11.5 Fixing `common_mp.ff` and `mp_backlot.ff` walk stops

These are walker/loader defects, not reasons to loosen bounds. The exact fixes
come from Phase 1-4 in section 8 and the per-asset semantics in section 5:

- **`common_mp.ff`, Menu asset `ui_mp/scriptmenus/callvote.menu`**:
  `SkipStatement` (in `fastfile.cpp`) reads `n` at `statement` base and
  treats `pairs` as follow-only. The real `Load_Statement`/`Load_Expression`
  order, struct sizes (statement 8, `expressionEntry` 12), pair counts and
  expression operand/string streaming must be checked against
  `unlinker_pc` `load_ui_expressions.cpp` and `load_ui_menus.cpp`. The failure
  `menu statement count implausible` means either the `Menu`/`MenuList` struct
  walk is already off before the statement, or the statement count field offset
  is wrong. Use `NE_WALK_TRACE=1` together with the unlinker trace to compare
  `data`/`v`/`peak` at every asset; fix the first divergence, not the symptom.
- **`mp_backlot.ff`, `vehicle_80s_sedan1_silv_destructible_mp` XModel**:
  `SkipXModel` validates `numRoot <= numBones`, `numColl`, and uses
  `numSurfs` to read the surface array. `xmodel counts implausible` means the
  XModel stream cursor was already wrong when entering this asset (or the
  counts are at wrong struct offsets for this variant). Check `XModel` header
  size 220, `numBones@4`, `numRoot@5`, `numSurfs@6`, `numColl@156`, and every
  prior asset's exact end position. A 1-byte alignment error in an earlier
  asset (string/bytes align 0 vs struct align 3 vs constants align 15) shifts
  this header. Also verify `partClassification`, `baseMat`, `surfs`,
  `materialHandles`, `collSurfs`, `boneInfo`, `physPreset`, `physGeoms`
  follow/inserted/alias branches against section 5 and unlinker.

Do not "fix" either failure by raising arbitrary count caps or skipping the
asset; both would hide a cursor desync and corrupt later assets.

### 11.6 Map material caching and logs

Expected logs after the fix (one per map upload, not per surface):

```text
map materials: zones for 'mp_backlot': ../../mp_backlot.ff (... assets, ... walked)
map materials: CoD4 zone ...mp_backlot.ff (N assets, M walked)
...
map materials: '<name>' -> CoD4 '<real>'          (only for logged fallbacks)
map materials: <T> CoD4 textured, <F> flat fallback, <Z> zones
```

`Zone` loading log should include walk completion and stop reason:
`(walked X/Y, stop: ...)` so a partial zone is obvious. `map materials: <T>
textured` must count only materials with a decoded base/color texture, not merely
a decoded material. For any flat fallback, include the requested name at
Warning/Debug level (rate-limited per upload).

---

## 12. Weapon viewmodels

Files: `src/app/map_app.cpp` (`CodWeaponViewModel`, `MapGpuScene::Upload` viewmodel
loop, drawing), `src/app/map_app.h` (`CodViewModelCandidates`, `CodViewModelKeywords`,
`RankCodViewModelNames`), `src/assets/xmodel_decode.cpp`,
`src/assets/material_decode.cpp`, `src/assets/fastfile.cpp`.

### 12.1 Current path and observed failure

`MapGpuScene::Upload` iterates all catalog weapons (`MapWeaponCatalogCount()`), and
for each calls `CodWeaponViewModel(device, renderer, id, codParts)`. On success it
uses the returned real xmodel parts; on failure it runs the procedural
`BuildViewModel(id)`. Attachment overlays are always built with the procedural
`BuildAttachmentModel(id, a)`.

`CodWeaponViewModel`:

1. calls `LoadCodZones()`;
2. collects every `AssetType::XModel` name from every cached zone's `Assets()`;
3. calls `RankCodViewModelNames(catalogId, xmodelNames)`;
4. logs `cod weapon %d: %d viewmodel xmodels in zones:%s` (count and first 8
   names containing `viewmodel`);
5. for each ranked candidate and each zone calls
   `assets::DecodeXModelByName(*zone, name, error)`; if decode fails with an error
   other than `not in zone`, logs `decode failed`; if no surfaces/parts, tries the
   next zone/name;
6. on a decoded model, transforms surface vertices from inches to metres
   (`scale = 0.0254f`), orients the muzzle using `tag_flash`/`tag_brass` bones or
   the longest axis, builds `MapSurfaceMesh` per LOD0 surface, uploads meshes, and
   assigns materials via `CodMapMaterial(device, renderer, mesh)`;
7. if none works, logs `cod weapon %d: no viewmodel xmodel found in zones;
   procedural viewmodel`.

Current real log shows `264 viewmodel xmodels in zones` including
`viewmodel_desert_eagle`, `viewmodel_beretta_mp`, `viewmodel_usp_mp`,
`viewmodel_base_viewhands`, `viewmodel_knife`, but then
`no viewmodel xmodel found in zones; procedural viewmodel`. There are three
distinct failure classes to separate; the current log conflates them.

### 12.2 Root causes and diagnosis

1. **Zones truncated by walker stops.** `common_mp.ff` and map zones stop early
   (section 11.2/11.5). A partial zone still contributes whatever assets were
   walked/scanned (hence `264 viewmodel xmodels`), but later weapon/attachment
   XModels and their materials may be missing from enumeration or have wrong
   `headerOffset`. `ScanForHeaders` recovery only scans for xmodel/xanim/material
   shapes and does not repair the alias map or stream cursor. Fix the walker
   first; require `EnumerationComplete()` for zones used for weapon loading, or at
   minimum log which candidates come from nested assets recorded before the stop.
2. **Lookup vs array mismatch.** `RankCodViewModelNames` receives names from
   `zone->Assets()` (top-level + nested), but decoding calls
   `DecodeXModelByName` -> `Zone::Find` exact `name ==` plus type. If a name is
   present in the arrays but `Zone::Find` misses it, the error is `xmodel not in
   zone`, which the code currently ignores as "absent". This can happen if:
   - names contain prefixes/case differences or duplicate entries;
   - the xmodel was added as a nested asset with an empty/wrong name;
   - `Zone::Assets()` was populated by a scan with a different name than the
     decode lookup;
   - a name exists in zone A but is only ranked once globally while the candidate
     zone loop asks each zone in turn (fine, but log per zone at Debug).
   Add a diagnostic that e.g. counts exact `Find` hits and logs for each top
   candidate: candidate name, per-zone `Find` result, and decode error. Also
   normalize optional `xmodel/` prefix consistently in `StripAssetPrefix`,
   `Find` and `DecodeXModelByName` (exact match first, then prefix-stripped exact,
   logged, never arbitrary substring).
3. **Nested XModel recording depends on walker.** Weapon assets
   (`WeaponDef` 2168 bytes) contain `gunXModel[16]` at offset 12 and
   `handXModel`/other xmodel pointers; `SkipWeapon` calls
   `PtrAsset(AssetType::XModel, ...)` for these, which records nested xmodels.
   If the `Weapon` walk is wrong (offset, pointer branch, or `snd_alias_list`
   custom pointer), nested viewmodel names/headers are wrong or missing. Verify
   weapon asset stream order and nested xmodel names against unlinker
   `load_bg_weapons.cpp` and sample zones.
4. **Decode errors are swallowed as "not found" only for absent names.**
   Current code logs `decode failed` for present-but-undecodable names, so a
   silent final `no viewmodel xmodel found` without preceding decode warnings
   means every ranked candidate reported `not in zone` (or the ranked list was
   empty). Check:
   - is `xmodelNames` empty in the zones used, or are the names only
     `viewmodel_*` search terms not matching the gun keyword tokens?
   - does `RankCodViewModelNames` exclude names because of the lowercase
     `viewmodel`/`viewhands` filter or token rules (for example a name like
     `viewmodel_m4_red_dot_mp` should still match token `m4`)?
   - is the expected gun absent from the currently loaded zone list (e.g.
     `mp_backlot.ff` never loaded and `common_mp.ff` truncated before the weapon
     asset)?
   Log the full ranked list (or first 20) and whether each exact candidate was
   `Find`-able.
5. **Material assignment uses map material path.** Even when the model decodes,
   `CodWeaponViewModel` feeds its surfaces through `CodMapMaterial`, which is
   designed for map surfaces: it tries `DecodeMaterialByName`, then map keyword
   fallbacks. For viewmodel surfaces, prefer resolving the surface's
   material offset/handle directly (`surf.materialOffset`/`materialHandleFixup`)
   with `DecodeMaterialAt` / alias resolution. If name lookup is required,
   restrict fallback ranking to viewmodel-appropriate materials and log any
   fallback; never silently apply a wall material to a gun.

### 12.3 Selecting the right real viewmodel

Catalog IDs in `map_app.h/.cpp` match `game/weapon.h`:
`0 AR, 1 SMG, 2 sniper, 3 shotgun, 4 pistol`. Current exact candidates:

- AR: `viewmodel_m4_mp`, `viewmodel_m4`, `viewmodel_m16a4_mp`, ...
- SMG: `viewmodel_mp5_mp`, `viewmodel_mp5`, `viewmodel_p90_mp`, ...
- sniper: `viewmodel_m40a3_mp`, `viewmodel_m40a3`, ...
- shotgun: `viewmodel_m1014_mp`, `viewmodel_m1014`, ...
- pistol: `viewmodel_beretta_mp`, `viewmodel_beretta`, `viewmodel_usp_mp`,
  `viewmodel_usp`, ..., `viewmodel_desert_eagle`, ...

`RankCodViewModelNames` returns exact candidates first, then variants present in
the zones whose name carries a whole-token gun keyword; variants are penalized for
attachment/cosmetic tags (`silencer`, `acog`, `reflex`, `gold`, `grenade`,
`grip`, `camo`), prefer `_mp`, shorter names, then alphabetical. This ordering is
sensible and covered by tests (`tests/test_core.cpp` lines around 2080-2125).

Caveats:

- The HUD/catalog name for catalog id 0 is `AR-416`, which is NewEngine's modded
  name for the M4-family slot; its real CoD4 viewmodel is the `viewmodel_m4_mp`
  family (or `viewmodel_m4_red_dot_mp` when a red-dot/reflex attachment is
  equipped). Do not silently mismatch the displayed weapon/attachment with a
  visually unrelated gun. Either:
  - map the HUD/catalog attachment (e.g. Red Dot) to a real CoD4 variant xmodel
    such as the M4 red-dot/reflex viewmodel if present in the zone, choosing it
    in `CodViewModelCandidates`/ranking for that attachment; or
  - keep the base gun and render the attachment overlay from real attachment
    geometry/materials if available; and log the exact chosen xmodel and why.
- `viewmodel_base_viewhands` is a hands/arms helper, not a gun; never select it
  as a gun model. `viewmodel_knife` is not a catalog gun unless a knife slot is
  added.
- Exact configured/retail name must win over keyword variants. If the exact
  `viewmodel_m4_mp` exists and decodes, never fall back to an arbitrary `m4`
  variant.
- Variants with `_mp` suffix are the retail multiplayer first-person models. Some
  zones contain `_mp` names only for certain guns and bare names for others; log
  which candidate and zone actually matched.

### 12.4 Real viewmodel geometry, orientation and materials

Requirements for the real path:

1. Decode LOD0 (and optionally LOD1 if used) via `DecodeXModelByName` after the
   walker is exact. Require:
   - `model->vertices` non-empty and finite;
   - each surface's vertex/index ranges in bounds (current code checks);
   - `surf.materialName` resolved or material offset set; if a surface's
     material alias resolves to `AssetType::Material`, assign it.
2. Orientation: keep the `tag_flash` / `tag_brass` logic. Confirm CoD4 model axes
   (X forward, Y right/left, Z up) against the engine camera/viewmodel
   convention. The current code computes `flipX` if the tag bone is in the first
   half of model X, mirrors vertices, negates normals/tangent X, flips triangle
   winding, and positions the gun around `MapCatalogViewModelMetrics(catalogId)`
   (`muzzleLocal`, `sightLocal`). Verify:
   - muzzle points away from the camera in the same direction as the procedural
     gun for each catalog slot;
   - no mirrored texture/markings (winding and UVs consistent);
   - real model bounds are used for centering (current `centerY/centerZ` from
     bounds) and the gun does not clip near plane or float off-screen.
3. Material assignment: use real surface materials by offset/alias with
   `DecodeMaterialAt` first, then exact name lookup. Do not route through
   map keyword fallback. For each surfaced material, decode all texture slots
   with `DecodeImageAt` (external `.iwi`/`.iwd` fallback is fine) and keep real
   base color/normal/specular; no flat `vm_gunmetal` unless genuinely missing,
   and log that.
4. Viewmodel animation: current real path renders bind pose with weapon motion
   (bob, sway, kick, ADS) from session code. If real viewmodel idle/fire/reload
   `XAnim` assets are available and this is in scope, decode and apply them with
   the same exact XAnim loader; otherwise bind pose plus motion is acceptable
   only if it visibly uses the real model and real textures, and the log says
   so. Do not silently substitute procedural geometry.
5. Attachments: currently `attachmentParts_[id][a]` is always built from
   procedural `BuildAttachmentModel`, even when `viewModelParts_[id]` is a real
   CoD4 gun. That produces hybrid cartoon overlays on a real gun. Fix by one of:
   - use real CoD4 attachment/variant viewmodel xmodels where the zone provides
     them (preferred; e.g. red dot / ACOG / suppressor / grip variants);
   - or, if no real attachment asset is available, suppress the procedural
     overlay for real guns and log `attachment %d on catalog %d: no real CoD4
     model, overlay hidden` rather than attaching cartoon geometry.
   The HUD text and actual model/attachment must agree (e.g. `AR-416 + RED DOT`
   should display the real red-dot M4 variant or the base M4 with the real sight
   if available; not a procedural red-dot box on an otherwise real gun).
6. Cache: `CodWeaponViewModel` runs once per catalog id during `MapGpuScene::Upload`,
   not per frame. Keep it that way. Do not re-open/decode zones per frame.
   `viewModelParts_` must be cleared in the same place as `MapGpuScene` mesh
   cleanup (`Upload` currently clears viewmodel/attachment part vectors at the
   start of setup, around line 11281, and rebuilds them).

### 12.5 Required viewmodel diagnostics

For each catalog id, log at Info (one line each, plus warnings on failure):

```text
cod weapon 0: candidates [viewmodel_m4_mp, viewmodel_m4, ...] (+N ranked)
cod weapon 0: zone ...mp_backlot.ff exact 'viewmodel_m4_mp' -> found xmodel header 123456
cod weapon 0: viewmodel 'viewmodel_m4_mp' from ... (S surfaces, T tris, bones B, tags [tag_flash@...])
cod weapon 0: surface 0 material '<name>' handle 0x... -> decoded (colorMap ..., normalMap ...)
```

On failure, say which of the three cases occurred:
`no candidate names matched usable xmodels in zones`, `candidates present but
every decode failed (see warnings)`, or `decoded but no surfaces/indices`.
Only then emit `procedural viewmodel` and include that it is a fallback.

Validation for viewmodels (section 15): in the map session, every one of the 5
base catalog guns must log a real xmodel path and real material names; no
`procedural viewmodel`; visually inspect all 5 in first-person and confirm correct
orientation, textures, hands (if hand models are used), and no cartoon overlay.

---

## 13. Diagnostics and logging

Good diagnostics are part of the fix, not an afterthought. Almost every failure in
this task manifests as a plausible-looking fallback; the log must make the exact
first divergence visible without spamming per-frame output.

### 13.1 Logging facilities already in the codebase

- `ne::Log(LogLevel, fmt, ...)` in `src/core/engine.cpp` prints
  `[seconds] [INF|WRN|ERR|DBG] message` to stdout (errors to stderr), calls
  Windows `OutputDebugStringA`, and appends to the file named by the `NE_LOG_FILE`
  environment variable (opened once, flushed per line). It is mutex-protected.
- Config overrides: `NewEngine.exe -set <name> <value>`; default config file
  `config.cfg` (or `--config <path>`). Relevant keys:
  `lobby.assets`, `lobby.body`, `lobby.head`, `lobby.idle`, `game.map`,
  `game.startInMap`, `game.cod4Path` (if present), and any new debug/config keys
  you add.
- Existing environment variables:
  - `NE_WALK_TRACE` (any value): `fastfile.cpp` emits per-asset walk trace lines
    `W <index> type=<id> begin data=<off> temp=<pos> v=<pos>` and
    `W <index> end data=<off> v=<pos> peak=<pos> name=<name>` to stderr. There is
    also a nested `SkipSimple` trace path (`S ... begin/end`) used only when an
    internal `trace` argument is enabled; consider exposing it under a separate
    env var (for example `NE_WALK_TRACE_NESTED`) rather than compiling it out.
  - `NE_LOG_FILE`: append all `Log` lines to that file. Use a fresh file per run
    when collecting evidence (`Remove-Item` first) because it appends.

Suggested additional env switches (all optional, cheap, never needed for normal
play):

| Variable | Effect |
| --- | --- |
| `NE_WALK_STRICT` | Treat any block-accounting mismatch at end of `Zone::Open` as an error in tests/diagnostics (do not make retail loading crash the game unless explicitly requested). |
| `NE_ALIAS_TRACE` | Log each alias fixup lookup (`fixup -> type/name/streamOffset`) and each miss, rate-limited. |
| `NE_ASSET_TRACE` | Log material/image/xmodel decode details (slots, consumed bytes, warnings). |
| `NE_DUMP_ZONE=<path>` | Optional developer dump (asset table, alias slot map, block ends) for offline comparison. Not required. |

### 13.2 Zone-level diagnostics (walker)

At the end of `Zone::Open` (Info level, one compact block per zone), print:

```text
zone: <path or "(memory)"> signed=0 inflated=<bytes>
zone: header blocks temp=<t> virtual=<v> vertex=<vt> index=<ix>
zone: walked top-level <walked>/<count> nested=<n> complete=<0|1>
zone: block ends temp=<peak> virtual=<v'> vertex=<vt'> index=<ix'> match=<0|1>
zone: aliases slots=<n> resolved=<r> unresolvedFixups=<u> topLevel=<t>
zone: scripts strings=<n> first='<s0>' ...
zone: stop '<reason>'    (only when incomplete)
```

Requirements:

- Compare all four header block sizes against `w.blockPos[]`/`tempPeak` and set
  `match=1` only when all four match exactly. If not, list each mismatch as
  `temp header=368 end=370 (-2)` style so the delta and sign are obvious.
- `unresolvedFixups` is optional to compute during the walk; at minimum log alias
  misses when a decoder asks for a fixup not present in the map, with the fixup
  hex, decoded block, decoded slot position, expected type and caller
  (xmodel/head surface/material).
- Do not let `Zone::Open` fail solely on a block mismatch for normal retail
  loading, because a partially-lower-fidelity zone is still better than a black
  screen while iterating. In tests, make mismatches fail. In game logs, mismatch
  must be an Error/Warning at the top of the log, and `EnumerationComplete()` must
  be false whenever the walk stopped early.
- `WalkStopReason()` must include asset index, total count, asset type id/name,
  header stream offset, asset name if known, the reason string, and the current
  stream cursor. Current implementation mostly does this; keep the format
  stable enough for log grepping.

When `NE_WALK_TRACE` is set, trace begin/end **before** the first asset and after
the last asset too, plus header-derived expected block positions at start, so a
whole-zone diff against the unlinker can be done mechanically. For a minimal diff
against unlinker, write a scratch program using both codebases or compare the
unlinker's own trace on the same file; the key is to find the first asset where
data/virtual/temp/vertex/index positions diverge, not to eyeball the end.

### 13.3 Alias diagnostics

Every decoder site that resolves an alias should report misses clearly:

```text
alias miss: fixup=0x40017fd9 (block=4 slot=0x17fd8) expected=material
  caller=xmodel 'head_mp_usmc_tactical_mich' surface=3 handleIndex=1
  haveSlots=293 zone=... (walk incomplete at asset 37 '...': ...)
```

On success, a Debug-level line (hidden unless enabled) with fixup, target type,
target name, target header offset and whether it was a top-level asset, nested
follow asset or inserted slot. Avoid logging success for every texture in normal
play at Info level; aggregate counts instead.

`Zone` should expose enough inspection for diagnostics and tests, for example:

```cpp
struct AliasTarget {
    uint32_t fixup = 0;
    uint32_t block = 0;       // always VIRTUAL (4) for reachable aliases
    uint32_t slotPos = 0;
    AssetType type = AssetType::Count; // asset type if known
    const char* tag = nullptr;         // "XModel", "Material", "GfxImage", "String", ...
    uint32_t streamOffset = 0;         // start of target struct/data in inflated image
    uint32_t headerOffset = 0;         // for assets, same as streamOffset
    std::string name;
    bool topLevel = false;
};
bool ResolveAliasTarget(uint32_t fixup, AliasTarget& out) const;
```

Keep the existing `ResolveAlias(fixup, type)` returning `const ZoneAsset*` for
asset tags so current callers/tests remain valid, and build the generic map on
top. For non-asset tags (strings, arrays, image entries) `ResolveAliasTarget`
returns the stream offset and tag, while `ResolveAlias` returns `nullptr` or a
synthetic `ZoneAsset` as appropriate.

### 13.4 Character/skeleton/material diagnostics

Existing `character:` logs already report zone, body decode, bone counts, head
choice, surfaces, materials, animations and bounds. Keep them and tighten them:

- `character: body '<name>' decoded: bones=<b> roots=<r> surfs=<s> lods=<l> verts=<v> tris=<t>`.
- `character: head '<requested>' -> '<actual>' decided by <exact|ranked-fallback> reason=<...>`
  so silent substitution is impossible to miss.
- Bone-name diagnostics: count of non-empty script-string-resolved bone names,
  first few names, count of unmatched animation tracks (name + category),
  parent/root sanity.
- Per-surface assignment at Info only when changed or when `NE_ASSET_TRACE`:
  surface index, material name, handle fixup, resolved offset or alias target,
  texset name, texture slot names/dimensions/formats, any warnings.
- Final summary as currently:
  `character: ... materials decoded (<n> with color texture), <assigned>/<total> surfaces assigned`.
  When `assigned < total`, list every unassigned surface with its handle fixup
  and the exact failure reason.
- Animation: log clip name, frames, fps/rate, total tracks by category, matched
  vs unmatched bones, and `AnimPosePlausible` result with the sampled min/max and
  bone positions on failure. No per-frame logs.

### 13.5 Map and viewmodel diagnostics

See sections 11.6 and 12.5 for the required lines. Additional rules:

- Rate-limit repeated warnings (one per unique `(asset/zone/material/fixup)`
  per session/map upload), not per surface or per frame.
- Always print the full absolute zone path when reporting which zone answered or
  failed, because multiple zones with the same basename can exist under different
  roots.
- Count fallbacks and print one summary: map materials textured vs flat, viewmodel
  real vs procedural count, character real vs placeholder. A passing run must
  show zero procedural/placeholder counts for the content being validated.
- Never log raw binary strings from corrupt zones without sanitizing: truncate to
  a reasonable length and escape non-printable bytes.

---

## 14. Tests to add and keep green

Test file: `tests/test_core.cpp` (all tests are called from `main()` near line
14659). Build and run with the commands in section 2.2. Tests must run without
network and without requiring the retail install for the core synthetic suite;
retail-file tests should be optional and skipped with a clear log if the file is
not present, or placed in a separate scratch/diagnostic harness.

### 14.1 Existing relevant tests (keep passing)

Do not delete or weaken these; they encode earlier real-world regressions:

| Test | What it covers |
| --- | --- |
| `TestFastFile` | Basic `.ff` magic/inflate/header/asset-list walk and zone enumeration. |
| `TestRetailStreamLayout` | Synthetic stream layout for many asset types with known follow pointers and sizes. |
| `TestCommonMpAssetWalk` | Synthetic approximation of a common_mp-like zone; includes `viewmodel_m4` nested XModel lookup via weapon assets. |
| `TestXModelWalkAndSaneBounds` | XModel fields, bounds, collision tree offsets, PhysPreset offsets, nested material test. |
| `TestXModelBlendBoneOffset` | Vertex blend bone offset (`boneOffset >> 6`) and weights/normalization. |
| `TestBlockAliasResolution` | Synthetic zone with top-level material, model A follow handle, model B alias to A's handle slot plus inserted `-2` material, model C alias to inserted slot and top-level asset slot; checks exact virtual end 680, 6 alias slots, `ResolveAlias` type checks, null/temp rejection, `0x4000fc45`/`0x40017fd9` decoding, `DecodeXModelByName` material names/offsets, `DecodeMaterialAt`. |
| `TestMapZoneAssetWalk` | Synthetic map zone with ClipMapPvs, GfxWorld, GameWorldSp and RawFile sentinel; nested xmodels/materials/images; runtime-block pointers consume no bytes; checks exact enumeration and sentinel. |
| `TestMaterialDecode` | Synthetic material with inline name, technique set, two inline images, constant (32-byte) and state bits; verifies technique name, color/normal maps, BC1/BC5, alpha-test/cull/depth state, tint and warnings. |
| `TestMaterialSlotCascadeAndIwd` | Specular/normal/color slots in retail order, zero-resource delayed-load images consume 16 bytes, no header desync, external `.iwi` extraction from `main/*.iwd`. |
| `TestMapSession` (selection portion, around lines 2082-2145) | `CodViewModelCandidates`, `RankCodViewModelNames` ordering/keyword isolation (`m4` not matching `m40a3`), `CodMapMaterialFallbackCandidates` filtering/ranking. |
| `TestMapWeapons` / `TestAttachmentsLootInventory` | Procedural fallback still builds valid geometry for mod guns/attachments; keep green while adding real-asset paths. |

### 14.2 New synthetic tests to add

1. **Exact block simulation end positions.**
   - Construct minimal synthetic zones with known structural content and assert
     `BlockPosition(0/4/7/8)` equals the expected exact end and matches
     `Header().blockSize[]`.
   - Include cases: follow pointer asset, inserted (`-2`) pointer asset (slot
     allocated before nested data), alias pointer (no bytes), TEMP push/pop
     rewind vs TEMP data surviving in `tempMemoryPosition`, nested `Load_XModel`
     VERTEX/INDEX allocations, and `DB_LoadString` in TEMP/VIRTUAL.
   - Assert `tempPeak` is the max TEMP position, not necessarily the final TEMP
     position.
2. **All pointer branch distinctions.**
   - For each field class, test follow, inserted, null and alias:
     - follow-or-inserted asset fields (`XModelPtr`, `MaterialHandle`,
       `MaterialTechniqueSetPtr`, `GfxImagePtr`, loadDef, `XAnimPartsPtr`);
     - follow-only fields (`Material.textureTable/constantTable/stateBitsTable`,
       `XSurface.verts0/vertList/triIndices`, `XRigidVertList.collisionTree`,
       `XModel` structural arrays).
   - Confirm alias consumes zero inline bytes and resolves via the alias map;
     confirm inserted allocates the VIRTUAL slot in the correct order.
3. **Alias tag coverage.**
   - Extend `TestBlockAliasResolution` or add a test where VIRTUAL slots register:
     top-level asset headers, xmodel material handles (follow and inserted),
     material texture-table image slots (`entry+8`), water image slot
     (`water+64`), material technique-set pointer, and string/array targets if
     supported.
   - Test `ResolveAliasTarget` tag/offset/name for each and type mismatch/null/
     TEMP/unregistered rejections.
   - Test that a decoder resolving an alias target reads the same bytes as the
     original inline asset (decode by alias equals decode by header offset).
4. **`SkipAssetStream` exactness.**
   - For Material (with inline technique set, passes, strings, texture table,
     images/loadDefs, constants, state bits, and an aliased texture/image) assert
     `SkipAssetStream` end equals the walker's cursor after the material and that
     `DecodeMaterialAt(offset)` consumes/advances identically.
   - For TechniqueSet with 34 technique pointers, some follow and some alias/null,
     including pass counts and names; assert exact span.
   - For XModel with surfaces, collision trees, per-surface handles and nested
     inline materials; assert exact span and that subsequent synthetic sentinel
     bytes parse unchanged.
5. **XModel decoder alias/branch cases.**
   - Surfaces array pointer is alias vs follow; material handles array alias vs
     follow; handles entries follow, inserted and alias; `verts0`/`vertList`/
     `triIndices` follow-only and alias/null.
   - Unknown alias fixup yields an explicit logged warning and no cursor advance,
     not garbage material names.
6. **XAnim decode synthetic test.**
   - Build a small `XAnimParts` with delta translation and quat parts, byte and
     short frame-index modes (`numFrames < 256` vs `>= 256`), static/animated/
     no-translation tracks, multiple categories, and verify decoded tracks/keys
     and clip frames/rate. Include transl/scale handling (translation offset is
     added to bind local position, quat replaces bind quat).
7. **Material water/edge layouts.**
   - A material with `semantic == 11` (water) pointer and a material with a
     follow technique set containing passes; assert `SkipAssetStream` and
     `DecodeMaterialAt` stay aligned and later slots decode correctly.
8. **Real-layout mini zones for the two known stops** (synthetic, without
   embedding retail bytes):
   - A `Menu` asset with a realistic statement/expression layout (n pairs, follow
     operand strings, nested conditions/actions) followed by a sentinel asset,
     asserting walk completes and no `menu statement count implausible`.
   - An `XModel` asset with realistic vehicle-style counts (multi-surface, LODs,
     collision, physGeoms, boneInfo) followed by a sentinel, asserting walk
     completes and exact block ends.
   These tests should be derived from the unlinker loader code and field sizes,
   and they guard against regressions in the walker without needing the game
   install.

### 14.3 Real-file validation tests/harnesses (optional, skipped if absent)

Retail path used on this machine: `D:\Games\Call of Duty 4\zone\english\`.
Do not hardcode it into the default `test_core` run; either gate on the file
existing and `NE_TEST_RETAIL_ZONES=1`, or keep in a scratch harness under
`%TEMP%\opencode\` compiled with the command in section 2.3. Useful assertions:

- `lobby_assets.ff` opens, walk completes with `WalkedAssets()==assetCount`,
  block ends exactly equal header:
  temp=368, virtual=2245493, vertex=9199648, index=1914092 (expected current
  retail file; log if a different install/patch differs rather than hard-failing
  in the optional harness).
- `common_mp.ff` and `mp_backlot.ff` walk complete (`EnumerationComplete()`),
  with no stop reason.
- Exact alias targets: `0x4000fc45` -> `mc/mtl_usmc_body_mp` (or the real
  material at VIRTUAL 64580), `0x40017fd9`/`0x40017fe1` -> real head materials.
- `DecodeXModelByName(lobby, "body_mp_usmc_assault")` -> 51 bones, 5 LOD0
  surfaces, all materials resolved/decoded with color texture.
- `DecodeXModelByName(lobby, "head_mp_usmc_tactical_mich")` -> 7 LOD0 surfaces,
  materials resolved/decoded.
- `DecodeXAnimByName(lobby, "casual_stand_idle")` produces plausible tracks and
  passes pose plausibility when applied to the merged skeleton.
- For `common_mp.ff`/`mp_backlot.ff`, enumerate xmodels containing `viewmodel`,
  assert the expected catalog candidates are present and decode at least one
  real viewmodel per catalog id with surfaces/materials.

### 14.4 Test hygiene

- Use `CHECK(...)` consistently; on failure print a short context (zone name,
  fixup hex, offset, decoded count) before returning/aborting, as existing tests
  do.
- Keep synthetic images small (a few KB) and deterministic. Fill sentinel bytes
  after each synthetic asset to catch cursor over/under-consumption.
- For floats, use `CHECK_NEAR`/epsilon; for structs laid out in tests, add
  `static_assert` on sizes where the code defines them, and comment the
  unlinker source file/line or struct name next to each offset.
- Update tests whenever you tighten a loader; do not delete a failing check to
  make the suite green. If a test encoded approximate behavior that conflicts
  with retail semantics, fix the expectation and add a comment explaining the
  retail rule.

---

## 15. Validation against retail CoD4 files

Use the retail install at `D:\Games\Call of Duty 4` (or configure `game.cod4Path`
to another valid install). Run from the retail folder so relative
`zone/english/...` paths resolve, or pass a config that points there. Always
capture the log to a fresh file:

```powershell
$log = Join-Path $env:TEMP 'opencode\ne_lobby.log'
Remove-Item $log -ErrorAction SilentlyContinue
$env:NE_LOG_FILE = $log
Push-Location 'D:\Games\Call of Duty 4'
& 'C:\Users\Umar\Downloads\NewEngine\build\NewEngine.exe'
Pop-Location
Get-Content $log | Select-String 'zone:|character:|map materials:|cod weapon|map:'
```

For a quick non-interactive/window run, note that `NewEngine` is a DX11 game with
a window; launch it normally, observe the lobby, then exit. For map-session
validation:

```powershell
$log = Join-Path $env:TEMP 'opencode\ne_map.log'
Remove-Item $log -ErrorAction SilentlyContinue
$env:NE_LOG_FILE = $log
Push-Location 'D:\Games\Call of Duty 4'
& 'C:\Users\Umar\Downloads\NewEngine\build\NewEngine.exe' `
  -set game.startInMap 1 -set game.map map_source/mp_lobby.map
Pop-Location
Get-Content $log | Select-String 'zone:|character:|map materials:|cod weapon|map:|gpu'
```

Replace `game.map`/map name with the real map under test (`mp_backlot`, etc.) as
supported by the cooker/map loader. Also run with `NE_WALK_TRACE=1` when a walk
still stops or a block position mismatches; redirect stderr if needed
(`2> $env:TEMP\opencode\walk_trace.log`).

### 15.1 Gate A: unlinker and synthetic tests

1. Build `test_core`: `cmake --build build -j4 --target test_core`.
2. Run `.\build\test_core.exe`; all existing and new synthetic tests pass.
3. Optional: cross-check scratch diagnostics against
   `C:\Users\Umar\Downloads\unlinker_pc-main\out\unlinker_cod4.exe` on
   `lobby_assets.ff`, `common_mp.ff`, `mp_backlot.ff`, `mp_lobby.ff`. If any
   asset's decoded name/header offset differs, resolve that before proceeding.

### 15.2 Gate B: zone walk on retail files

For each of `lobby_assets.ff`, `mp_lobby.ff`, `common_mp.ff`, `mp_backlot.ff`:

- `walked N/N`, `complete=1`, empty `stop`.
- `block ends ... match=1`; for `lobby_assets.ff`, expected
  temp=368/virtual=2245493/vertex=9199648/index=1914092 (or exact values from a
  known-good unlinker run on that file).
- No "implausible" stop reasons (`menu statement count`, `xmodel counts`, etc.).
- Alias slots recorded include all handles/materials needed by xmodels; spot
  check `0x4000fc45`, `0x40017fd9`, `0x40017fe1` on the lobby zone.

### 15.3 Gate C: lobby character

From the lobby log and visual inspection:

- `zone: ...lobby_assets.ff ... complete=1 ... match=1`.
- Body: `body_mp_usmc_assault`, 51 bones, 5 LOD0 surfaces, all material handles
  resolved to `mc/mtl_usmc_body_mp` (or decoded real equivalent).
- Head: exact `head_mp_usmc_tactical_mich` (or explain why absent), 7 LOD0
  surfaces, handles `0x40017fd9`, `0x40017fe1`, `0x4000fc45` resolved; expected
  materials include `mc/mtl_usmc_tactical_mich_stripes_nomex` (the head asset's
  real material), `mc/mtl_accessories_mp`, `mc/mtl_accessories_alpha_mp`,
  `mc/mtl_usmc_body_mp`.
- Bone names resolve (not mostly `bone_<i>`), skeleton merge sensible, 56-ish
  total bones if body+head merge; unmatched animation tracks explained.
- Idle animation `casual_stand_idle` decoded with sane frame count/rate/tracks
  and passes `AnimPosePlausible`; no procedural sway fallback.
- Materials summary: `12/12 surfaces assigned` for default body+head (or actual
  total), each with a color texture; technique sets parsed; zero unresolved
  block-alias warnings for valid handles.
- Visual: real USMC assault uniform/camo/gear textures, head sits on neck and
  moves with idle, limbs deform naturally across idle frames, no gray surfaces,
  no spikes, no disconnected body parts, no placeholder silhouette.

### 15.4 Gate D: map materials and map zones

For `mp_backlot.ff` (and at least one other real map zone present in the
install):

- Map zone is opened for the active map and logged; complete walk.
- `N CoD4 textured` is a sensible majority/all of world surfaces; `flat fallback`
  must be zero or limited to genuinely unconvertible names, each logged with
  reason.
- Fallback picks (if any) are `mc/` world materials, never `gfx_*`,
  `bullethit`, `impact`, decal/effect/character materials.
- Visual: in-game world uses real CoD4 textures for walls/ground/props rather
  than flat keyword colours or bullet-impact decals.

### 15.5 Gate E: viewmodels

For each of the 5 base catalog weapons (AR, SMG, sniper, shotgun, pistol):

- Log shows exact/ranked real xmodel chosen from a zone, with surfaces/tris and
  real material names; no `procedural viewmodel`.
- Surface materials decode with color textures (and normal/spec where present).
- Visual first-person view: real gun model and textures, correct orientation
  (muzzle forward), reasonable scale/placement, hands if the asset includes them,
  no mirrored/inside-out geometry, no cartoon attachment overlay on a real gun.
- For `AR-416 + RED DOT` (catalog id 0 with Red Dot), verify the model shown
  matches the HUD claim (real red-dot M4 variant or base M4 with real sight),
  and is not an unrelated pistol/SMG due to a ranking bug.

### 15.6 Evidence to save

For each run keep the log file (under `%TEMP%\opencode\`) and, if useful, a
screenshot of lobby and map with the weapon visible. In the final report list:

- exact commands run and log paths;
- before/after walk block positions for each zone;
- before/after counts (bones matched, surfaces assigned/textured, viewmodels
  real/procedural, map materials textured/flat);
- any remaining limitation with the concrete reason and affected asset/zone.

---

## 16. Acceptance criteria

A change is complete only when all of the following are true. They are written so
a reviewer can verify each one from logs, tests and a short visual check.

### 16.1 Build and tests

- `NewEngine`, `test_core` and `ne_cooker` build with the existing CMake/MinGW
  toolchain (section 2.2) without new external dependencies or compiler errors.
- `build\test_core.exe` passes completely, including old tests
  (`TestFastFile`, `TestRetailStreamLayout`, `TestCommonMpAssetWalk`,
  `TestXModelWalkAndSaneBounds`, `TestXModelBlendBoneOffset`,
  `TestBlockAliasResolution`, `TestMapZoneAssetWalk`, `TestMaterialDecode`,
  `TestMaterialSlotCascadeAndIwd`, selection/ranking tests) and the new tests
  from section 14.
- No test was deleted, skipped or weakened to hide a real-file failure.

### 16.2 Exact zone walking

- For `lobby_assets.ff`, `mp_lobby.ff`, `common_mp.ff` and at least one real map
  zone (e.g. `mp_backlot.ff`):
  - the stream walk reaches the end of the top-level asset list
    (`WalkedAssets() == assetCount`, `EnumerationComplete() == true`);
  - `WalkStopReason()` is empty;
  - the end positions of TEMP, VIRTUAL, VERTEX and INDEX blocks equal
    `XFileHeader::blockSize[]` exactly (`match=1`), not approximately;
  - for `lobby_assets.ff` the known reference values are temp=368,
    VIRTUAL=2245493, VERTEX=9199648, INDEX=1914092;
  - no `menu statement count implausible`, `xmodel counts implausible` or other
    count-bound stop occurs.
- Every pointer field is classified according to its retail loader: null,
  follow-only, follow-or-inserted, or alias. Alias fields consume zero inline
  bytes; inserted fields allocate their VIRTUAL slot before nested data; follow
  slots are registered where retail registers them.
- `AliasTarget`/`ResolveAliasTarget` (or equivalent) resolves every alias used by
  the validated zones' LOD0 character surfaces, viewmodel surfaces and map
  materials to the real asset or data offset with the correct type. Unresolved
  aliases are reported explicitly, never silently replaced with offset 0.
- `SkipAssetStream` for Material, TechniqueSet, Image, GfxImageLoadDef and XModel
  advances exactly the same number of bytes as the walker/decoder, verified by
  synthetic tests with sentinels.

### 16.3 Lobby character

- Uses the real configured body and head XModels from `lobby_assets.ff` (and
  configured extra zones):
  - body `body_mp_usmc_assault`: 51 bones, 5 LOD0 surfaces;
  - head exact configured asset, default `head_mp_usmc_tactical_mich`: 7 LOD0
    surfaces; no silent substitution to another head variant when the exact
    asset exists; any ranked fallback is logged with a genuine reason.
- Bone names come from the zone script-string table, parents/roots are sane, the
  merged body+head skeleton has real names (not mostly `bone_<i>`), and
  animation tracks map onto real bones.
- All LOD0 surfaces (12/12 for the default body+head, or the exact actual total)
  have a decoded real material. The body material is
  `mc/mtl_usmc_body_mp` (or its actual decoded equivalent); head materials
  resolve through handles `0x40017fd9`, `0x40017fe1`, `0x4000fc45` to real
  materials such as `mc/mtl_usmc_tactical_mich_stripes_nomex`,
  `mc/mtl_accessories_mp`, `mc/mtl_accessories_alpha_mp`,
  `mc/mtl_usmc_body_mp`.
- Each assigned surface material has its real color texture decoded (dimensions,
  format, pixels) and normal/specular slots where present; no "3 materials
  decoded (3 with color texture), 3/12 surfaces assigned" state remains.
- No `technique set is a block alias ... name unresolved` warnings for valid
  materials.
- Skeleton bind pose uses the correct `trans` stride (3 floats per non-root
  bone), quaternion decode, `parentList` distance semantics, and `baseMat` world
  bind transforms; head attaches at the real neck/head bone with sane position
  and scale (verify against actual bind/world data, not a bounds guess).
- Idle animation `casual_stand_idle` (or configured clip) decodes with the exact
  `XAnimParts` stream/parts layout, relevant tracks and frames; `AnimPosePlausible`
  passes; the character visibly stands in a natural idle with a correct head,
  no exploded limbs, spikes, collapsed geometry, detached head or procedural sway
  substitute.
- Visual lobby result: real USMC assault character with real textured uniform,
  vest/gear/headgear, natural skinning and idle motion. No cartoon or gray
  placeholder model/materials.

### 16.4 Map materials and map zones

- Opening a map loads and searches that map's own zone (`mp_<map>.ff`) plus the
  common/lobby zones needed for shared assets; the log names the map zone and
  confirms complete walk.
- `CodMapMaterial` resolves map surfaces to real CoD4 materials: exact/normalized
  name or direct material alias/offset from map data first; keyword fallback only
  as a clearly logged last resort; flat color only when no real material exists.
- Zero map materials are `gfx_*`, `bullethit`, `impact`, decal, debris or
  character materials unless the cooked map genuinely requests that exact
  material.
- Map material GPU cache is reset with the renderer/map lifetime; no stale
  `byName` material IDs across map reloads or renderer re-creation.
- Visual map result: real world textures on walls, floors, props and terrain in
  at least `mp_backlot` (or the validated map); no flat-keyword world or
  bullet-impact decals standing in for walls.

### 16.5 Weapon viewmodels

- For all five base catalog weapons (AR, SMG, sniper, shotgun, pistol), the log
  shows a real CoD4 viewmodel xmodel selected from a zone, with its real surfaces
  and materials; zero `procedural viewmodel` lines for those weapons.
- Candidate selection tries exact retail candidates first (e.g.
  `viewmodel_m4_mp` for AR, `viewmodel_mp5_mp` for SMG, ...), then ranked variants
  with whole-token matching; `viewmodel_base_viewhands`/`viewmodel_knife` are not
  guns; variants like `m4_silencer_mp` do not replace plain `m4` unless the exact
  configuration calls for them.
- Real viewmodel surfaces use their own real materials/textures decoded by
  offset/alias or exact name (not map keyword fallback), with correct orientation,
  scale, winding and UVs; no mirrored or inside-out gun.
- Attachment overlays are consistent with the HUD and real gun: real CoD4
  variants/assets when available, or no procedural overlay on a real gun, with a
  clear log. `AR-416 + RED DOT` displays a matching real red-dot/reflex M4-family
  viewmodel (or base M4 with real sight) rather than an unrelated gun or a
  cartoon box overlay.
- Visual first-person result: real gun geometry, real textures, hands if the
  asset contains them, normal muzzle/ADS alignment and no cartoon gun unless the
  specific weapon is a mod gun with no CoD4 asset (and the fallback is logged).

### 16.6 Diagnostics and code quality

- Normal-play logs are informative but not spammed: one zone summary per opened
  zone, one material summary per map upload, per-catalog viewmodel results, per-
  character asset/material/animation summary, no per-frame or per-vertex output.
- Every fallback (placeholder character, procedural viewmodel, flat map material,
  ranked head/substitute, keyword material match) is logged with the exact
  requested name, chosen replacement, zone(s) searched and reason.
- Bounds checks remain in decoders; malformed/truncated zones fail safely with
  messages rather than out-of-bounds reads.
- Source changes are consistent with surrounding style and the no-git workspace:
  no unrelated rewrites, no committed game binaries or retail assets, and no
  hardcoded `D:\...` production path (retail path stays configurable via
  `game.cod4Path` / cwd search).

---

## 17. Pitfalls, anti-patterns and do-not-do list

### 17.1 Fastfile/block simulation pitfalls

1. **Off-by-one on saved pointers.** A saved pointer is
   `((block << 28) | offsetInBlock) + 1`; to decode, subtract 1, then block is
   the top nibble and position is the low 28 bits. A raw `0x4000fc45` is block 4
   slot `0xfc44`, not `0xfc45`. `0` is null, `0xFFFFFFFF` is follow, `0xFFFFFFFE`
   is inserted; these special values are not block pointers.
2. **`DB_PushStreamPos`/`Pop` rewind only TEMP.** TEMP restores both the old block
   and the previous TEMP position; VIRTUAL/VERTEX/INDEX are never rewound and
   `tempMemoryPosition` never rewinds. `AllocStreamPos` does not advance the
   block position past the allocated object (it leaves the returned `NextObject`
   as the base for the subsequent `Load_Stream(true, size)`); don't double-count
   or forget the header size. `DB_LoadString` allocates with align 0 and streams
   `len+1` bytes; it does not create an alias slot.
3. **TEMP peak vs TEMP final position.** `tempPeak` is the high-water mark and
   `CheckEnd` sets final TEMP to `tempPeak`, even though the currently active
   TEMP cursor is restored to the caller after each asset. Using the final cursor
   instead of the peak gives short TEMP block ends.
4. **Inserted (`-2`) vs follow (`-1`).** For asset pointer handlers accepting
   both, inserted allocates a fresh 4-byte aligned VIRTUAL alias slot **before**
   streaming the nested asset; follow registers the field's own slot. If you
   allocate after the asset, every later VIRTUAL alias is shifted by 4 and
   material/image aliases point at the wrong slot. Not every pointer field
   accepts inserted; follow-only fields must not treat `-2` as inline or allocate
   a slot.
5. **Alias pointers have no stream bytes.** A non-special nonzero pointer is a
   lookup into the VIRTUAL slot registry; it never consumes inline bytes in the
   walker or decoder. Only VIRTUAL slots are reachable by alias fixups.
   `FindSavedPointer` rejects TEMP and blocks outside the saved tag; validate
   block/slot against recorded data and expected type rather than inventing an
   offset.
6. **Struct field offsets are not stream order.** Retail loaders call
   `Load_*` in a fixed code order that sometimes differs from C struct field
   order (for example `GfxImage`: the name field lives at +32 but the name string
   is streamed/loaded first; `XSurface`: `vertsBlend`, `verts0`, `vertList`,
   `triIndices` stream in loader order, not field offset order). Always derive
   stream order from the unlinker `Load_*` function, and struct offsets from the
   unlinker struct definitions separately.
7. **Alignment classes matter.** Byte/string allocations often align 1, shorts
   align 2 (mask 1), structs/pointers align 4 (mask 3), packed vertex/constant
   data align 16 (mask 15). A single wrong alignment shifts every later asset.
   Model a single `AllocLoad` primitive with explicit block/align and use it
   everywhere rather than ad-hoc `+=` arithmetic.
8. **Don't infer from block end alone.** A wrong loader can still end at the
   right total by coincidence; compare per-asset positions on a trace, and rely
   on exact synthetic tests with sentinels. Conversely, if block ends match but
   asset names/aliases are wrong, look for wrong slot registration order, not
   just cursor math.
9. **Runtime-block pointers.** Pointers in blocks that are loaded/queued later
   (runtime blocks) may be follow pointers in the data but queue allocations
   rather than writing current stream bytes. Section 4/5 and the existing
   `TestMapZoneAssetWalk` show the intended behavior; don't stream runtime arrays.
10. **Unknown/unmodelled assets.** Do not skip an unknown type by guessing zero
    bytes or a fixed size; implement its loader from unlinker or fail the walk
    with a precise stop reason. `ScanForHeaders` is a recovery/diagnostic aid,
    not a substitute for exact loading, and it cannot restore alias/block data.

### 17.2 XModel and animation pitfalls

- `XModel.trans` streams 16 bytes per non-root bone in the current/retail
  allocation accounting, but the decoded positions are 3 floats at stride
  `12 * nonRoot` (the fourth 4-byte slot is not a fourth position component).
  Reading stride 16 produces garbage bone positions and exploded skinning.
- `parentList[i]` is the **distance back** to the parent (`i - back`), not an
  absolute index; only `numBones - numRootBones` entries exist (roots have no
  parent entry). Validate `0 <= parent < i`.
- `boneNames[i]` is a `uint16_t` index into the zone's script-string list. If the
  script-string array was walked at the wrong VIRTUAL offset or with wrong string
  allocation, bones get empty/wrong names, animation tracks appear unmatched, and
  head merge breaks.
- `quats` are packed int16 normalized by 32767 (verify component order and
  handedness against unlinker/decoder and existing code); `baseMat` entries are
  `DObjAnimMat` (quat[4] floats, trans[3] floats, transWeight float) used for
  world bind transforms, not for the local bind chain.
- Material handle entries can be follow, inserted or alias; the handle value is a
  saved pointer, not a raw offset. An alias handle resolves to the slot where the
  material was first loaded; do not read the slot bytes as a Material header.
- `vertsBlend` shorts encode bone offsets as `boneIndex << 6` (64-byte skeleton
  matrix stride) and weights scaled to `short`; shift right 6 before use. The
  base bone has weight `1 - sum(other weights)`, not an explicit weight in the
  stream.
- `triIndices` are per-surface indices remapped by `firstVertex` when merged;
  validate range before subtracting `firstVertex`. Collision trees follow the
  whole vertList array in entry order, with nodes align 16 and leafs align 1.
- XAnim: delta translation/quat parts are nested objects after the XAnimParts
  header and before data arrays; frame indices are bytes when `numFrames < 256`
  and shorts otherwise (plus coarse table when `tableSize >= 64`); category
  order (0..9) determines which arrays hold quats/translation; `dataShort` holds
  static quats and animated-trans min/size. Getting any of these wrong silently
  yields a plausible but distorted clip; `AnimPosePlausible` is the guard, not a
  substitute for correct parsing.
- Animation semantics: for non-root bones the animated quaternion **replaces**
  the bind quaternion and the animated translation is an **offset** added to the
  bind local position (`parentWorld * (animTrans + bindLocal)`); don't blend
  translation as a replacement or apply bind quat multiplication twice. Check
  root bone handling and scale consistently with the model.
- Don't override an exact configured head with a ranked keyword substitute when
  the exact asset exists but failed to decode; report the decode failure instead.
  Never hide an attach-bone failure behind arbitrary bounds estimates.

### 17.3 Material/texture pitfalls

- `MaterialConstantDef` is 32 bytes: nameHash +0, name[12] +4, vec4 literal +16;
  the constant table is align 16. Using 20 bytes shifts state bits and every
  subsequent inline asset.
- `MaterialTechniqueSet` is 148 bytes with 34 technique pointers inside the
  struct (no separate follow pointer array after the name). Each follow
  technique streams its 8-byte header, pass array inline, then strings. The
  technique set name plus all 34 technique trailing data must be consumed by
  `SkipAssetStream`, or the material cursor after the technique set is wrong and
  texture/constant tables read garbage.
- `textureTable` is follow-only in `Load_Material`; entries are 12 bytes
  (nameHash +0, sampler +6, semantic +7, image pointer +8). `semantic == 11` is
  the water map; handle its pointer/trailing data (water image at `water+64`) or
  at least consume its stream bytes exactly. Ignoring it desyncs the cursor for
  materials with water.
- A failed image slot must still consume exactly the bytes it occupies. A
  zero-resource `GfxImageLoadDef` (delayed/external texture) still has its
  16-byte header; consuming 0 bytes was the cause of the earlier
  "header implausible" cascade in `mc/mtl_accessories_mp`. External images live
  in `.iwd` zip archives under `images/*.iwi` on retail installs, not loose
  `raw/images`; keep the `.iwd` fallback and loadDef format validation.
- `GfxImage` name pointer field is at +32 in the current decoder layout, while
  the loader streams the name string before the embedded texture; keep decoder
  field offsets and walker stream order independent and tested.
- Inline material names may be follow strings or aliases to strings; a decoder
  that assumes `headerOffset + 80` is always the name will produce empty/bogus
  names. Resolve the name pointer using the same pointer rules.
- `DecodeMaterialByName` suffix matching must not silently choose an unrelated
  same-basename material when multiple zones/materials match; deterministic
  order (map zone first, then common), log duplicates if any.
- Production code must not hardcode the developer's retail install path; use
  config/search roots.

### 17.4 Map/viewmodel pitfalls

- Do not add the fixed zone list only; load the active map's own zone. Likewise
  don't leave GPU material IDs in a static `CodCache` across map/renderer
  lifetimes.
- Don't use the map fallback ranking for viewmodel materials or (when avoidable)
  for real map surfaces. Keyword fallback is for genuinely synthetic cooked
  names only; log every substitution.
- Don't let `gfx_*`, `bullethit`, `impact`, decal/effect/character assets win map
  material fallback. Keep `mc/` world preference and whole-token matching.
- Don't select `viewmodel_base_viewhands`, `viewmodel_knife`, or attachment
  variants as the base gun just because they contain a gun token. Exact retail
  candidates first; plain before cosmetic variants; `_mp` before bare; log the
  chosen variant and why.
- When mirroring a viewmodel with `flipX`, negate normals/tangent X, flip winding
  and tangent handedness consistently, or the model renders inside-out/backwards.
- Don't overlay procedural attachment geometry on a real decoded gun unless a
  design decision explicitly accepts it; at minimum the HUD claim, base viewmodel
  and visible attachments must agree.
- Don't emit fallback logs per surface/frame or flood logs with per-vertex data;
  aggregate and rate-limit.

### 17.5 Process pitfalls

- This workspace has **no git repository**. Make backups/copies of files before
  large rewrites if needed; do not assume `git checkout` can undo mistakes, and
  don't delete unfamiliar files.
- The copy at `D:\Games\Call of Duty 4\NewEngine` is not a guaranteed newer
  version; only `fastfile.cpp` differs and both walkers are approximate. Use it
  only as a reference, and always validate against unlinker semantics and retail
  files.
- Avoid "fixing" a failing real file by increasing sanity caps (menu statements,
  xmodel counts) or disabling checks; that masks desync and corrupts later
  assets. Find the first divergent cursor.
- Don't make default unit tests depend on the retail install path; gate real-file
  checks on file presence/opt-in and report skips.
- `NE_LOG_FILE` appends; clear the file before a validation run or logs from a
  previous run will confuse before/after evidence.

---

## 18. File-by-file work checklist

Use this as a checklist when implementing; details are in sections 4-16.

### 18.1 `src/assets/fastfile.h`

- [ ] Keep/complete exact block-alias helpers (`BlockAliasFixup`,
      `DecodeBlockAlias`) and pointer constants (`kPtrFollow`, `kPtrTemp`, null).
- [ ] Add `AliasTarget` (fixup, block, slotPos, type/tag, streamOffset/
      headerOffset, name, topLevel, isAsset) and `ResolveAliasTarget()` plus
      convenience accessors (`BlockPosition`, `TempPeak`, `StreamEnd`,
      `BlockPositionsMatchHeader`, unresolved alias diagnostics if useful).
- [ ] Keep `ResolveAlias(fixup, type)` backward-compatible for asset targets.
- [ ] Extend `ResolvePtr(fixup, offset)` to resolve all recorded targets, not only
      top-level asset headers; ensure alias-to-asset returns the asset header
      stream offset and alias-to-array/string returns that target's stream
      offset.
- [ ] Expose zone diagnostics needed by tests/logs (walk stop, walked/top-level
      counts, script strings, duplicate-name handling) without breaking callers.
- [ ] Document pointer/tag semantics directly in the header.

### 18.2 `src/assets/fastfile.cpp`

- [ ] Replace the approximate walker with an exact `Walker` simulating
      TEMP(0)/runtime(1-3)/VIRTUAL(4)/LARGE(5)/PHYSICAL(6)/VERTEX(7)/INDEX(8),
      `Push`/`Pop`/`Alloc`/`Load` semantics, `tempMemoryPosition`/`tempPeak`,
      pointer handlers for follow/inserted/alias/null, and VIRTUAL slot
      registration in retail order.
- [ ] Implement/fix exact per-type loaders used by validated zones: XAssetList,
      XModel/XSurface/XRigidVertList/XModelCollSurf/boneInfo/physGeoms,
      Material/TechniqueSet/Technique/passes/constants/statebits/texture table,
      GfxImage/GfxImageLoadDef/water, XAnimParts/delta parts, Weapon, Fx,
      ImpactFx, Menu/MenuList/Statement/Expression, Font, Sound/SoundFile/
      SpeakerMap, LoadedSound, PhysPreset, ClipMap/ClipMapPvs, GfxWorld/GfxCell/
      GfxPortal, GameWorldSp/Mp, MapEnts, RawFile, Localize, StringTable, etc.
      as needed for complete walks and nested asset discovery.
- [ ] Fix `SkipStatement` / menu walk (`common_mp.ff` stop) and `SkipXModel`
      entry/count desync (`mp_backlot.ff` stop) by comparing exact trace to
      unlinker, not by relaxing limits.
- [ ] Ensure `Zone::Open` registers all VIRTUAL alias targets (top-level asset
      header slots, xmodel material handle fields, material image entry slots,
      inserted slots, technique-set/image pointers, etc.) and applies
      `CheckEnd` temp peak at the end.
- [ ] Record nested asset names/offsets reliably; keep `ScanForHeaders` only as
      a clearly logged recovery aid when walk is incomplete, and never treat
      scanned names as proof of exact walk.
- [ ] Make `SkipAssetStream` run the same loader code in stream-only mode (exact
      end, no alias-map mutation), returning false with reason for unmodelled
      types.
- [ ] Add one-line zone summary logs (walked/complete/block-end match/alias
      counts/stop reason); keep `NE_WALK_TRACE` working and optionally add alias
      trace.
- [ ] Verify `OpenZoneCached` stays thread-safe and returns immutable zones;
      ensure failed opens are cached with error.

### 18.3 `src/assets/xmodel_decode.cpp`

- [ ] Separate `IsFollowStrict` (`== kPtrFollow`) from follow-or-inserted and
      apply each field's retail rule in `Reader`/`takeArray`/surface decoding.
- [ ] Do not advance `cursor` for alias pointers; resolve via
      `ResolveAlias`/`ResolveAliasTarget`/`ResolvePtr` and warn specifically on
      unresolved fixup/type mismatch.
- [ ] Fix `takeArray(..., unconditional=true)` for `surfs`, `materialHandles`,
      `collSurfs`, `boneInfo` (and any other) so alias/null/unsupported inserted
      pointers consume no inline bytes and follow consumes exact bytes.
- [ ] Keep XModel decode order: header 220, name string, boneNames, parentList,
      quats, trans (stream 16 bytes/non-root, decode stride 12), partClassification,
      baseMat, surfs array + per-surface vertsBlend/verts0(VERTEX)/vertList(+trees)/
      triIndices(INDEX), materialHandles array + per-handle material or alias,
      collSurfs + tris, boneInfo, physPreset, physGeoms.
- [ ] Inline material handle: read name only when name field is follow; use
      `SkipAssetStream` for exact material length; assign surface material
      name/offset/fixup; alias handle resolves to real material target and offset.
- [ ] Verify vertex decode (32-byte packed pos/uv/normal/tangent, vertsBlend
      shorts with `>> 6` bones and normalized weights, rigid vertList fallback),
      LOD surface ranges, bounds, and index remap by `firstVertex`.
- [ ] Verify/normalize name lookup (`xmodel/` prefix exact-first, case handling,
      deterministic no fuzzy substring); log duplicate names.
- [ ] Complete XAnimParts decode: header 88, name, script-string-backed arrays,
      notify/delta/data arrays, indices byte/short mode, delta trans/quat layout,
      track categories, frames/rate; add diagnostics for tracks/frames/unmatched
      names.

### 18.4 `src/assets/material_decode.cpp`

- [ ] Separate follow-strict vs follow-or-inserted vs alias pointer handling;
      no cursor advance on aliases.
- [ ] `DecodeMaterialAt` order: header 80, name string, techniqueSet
      (follow/inserted inline via exact `SkipAssetStream` or alias target),
      textureTable inline entries + inline/alias images (exact loadDef
      consumption, external `.iwi`/`.iwd`, water semantic), constantTable 32-byte
      entries, stateBitsTable 8-byte entries. Validate every count and cursor
      bound.
- [ ] Fix cursor drift on failed/partial image slots: consume exact stream bytes
      even when decode fails; zero-resource loadDef consumes 16 bytes; don't read
      pixel bytes as a GfxImage header.
- [ ] Resolve technique-set/image/material handle aliases through the exact
      alias map; replace generic "block alias name unresolved" warnings with real
      unresolved reasons only.
- [ ] Decode image names/fields using correct struct offsets and handle inline
      name follow strings vs aliases; fill `DecodedImage`/texture slots correctly.
- [ ] Remove misleading warnings for valid aliases; keep/log warnings for real
      failures. Add aggregate/cached decoding to avoid repeatedly unpacking the
      same material/image from multiple surfaces if currently repeated.
- [ ] Ensure `DecodeMaterialByName` exact-first across map/common zones (callers
      control zone order), optional logged suffix/base normalization, no
      unrelated fuzzy matches.

### 18.5 `src/app/character_loader.cpp`

- [ ] Exact body/head lookup first, with logged ranked fallback only when the
      exact asset is genuinely absent; never substitute when exact exists but
      fails decode.
- [ ] Complete skeleton conversion: validate bone names/count, parent-before-
      child, parent distance semantics, bind local/world (`baseMat`) transforms,
      scale/units consistent across body, head, anim.
- [ ] Verify head merge: bone remap by name, fallback to real attach bone, neck
      attach from real bind-world data when valid, logged source; reject insane
      bounds/poses with clear failure rather than clamping silently.
- [ ] Verify skinning weights/bone indices/remap and surface ranges; log empty
      names/unmatched bones/unmatched anim tracks.
- [ ] Assign materials by resolved material offset first (`DecodeMaterialAt`),
      fallback exact name; decode textures; log per-surface failures and final
      `assigned/total` + `with color texture` summary. No grey/placeholder
      surfaces when a valid material exists.
- [ ] Verify animation conversion semantics (quat replace, translation offset,
      root handling, units) and `AnimPosePlausible`; log sampled bone positions on
      failure; only use procedural sway as an explicit, logged last resort.

### 18.6 `src/app/map_app.h` / `src/app/map_app.cpp`

- [ ] Replace global fixed zone loading with per-map zone set: map zone
      (`mp_<map>.ff`) + common/lobby zones, de-duplicated, cached per map/
      renderer, with explicit reset when map/renderer changes.
- [ ] `CodMapMaterial`: exact map-zone match first, then common zones, normalized
      exact, direct material alias/offset when available, then logged keyword
      fallback (filtered/ranked as `CodMapMaterialFallbackCandidates`), then flat
      fallback only when genuinely unresolved and logged.
- [ ] Separate/correct viewmodel material path: decode real surface materials by
      offset/alias/exact name; don't use map keyword fallback for real guns.
- [ ] `CodWeaponViewModel`: log ranked candidate names and per-zone lookup/decode
      reasons; fix whatever causes "no viewmodel xmodel found" after walker fixes;
      select real viewmodel and upload real meshes/materials. Verify orientation/
      flipX/winding/scale.
- [ ] Handle attachments: real CoD4 attachment/variant xmodels when available;
      otherwise hide procedural overlay for real guns and log; keep HUD/catalog
      names and visible model consistent (including the AR-416 + red-dot case).
- [ ] Clear `CodCache`/viewmodel/attachment GPU state with map/renderer lifetime;
      no stale IDs across reloads. Keep world/viewmodel logs informative and
      aggregate fallback counts.
- [ ] Validate all map-side consumers of `Zone`/`Material`/`XModel` use the exact
      new APIs and don't assume `Zone::Assets()` is top-level only.

### 18.7 `tests/test_core.cpp`

- [ ] Keep all existing tests green (section 14.1).
- [ ] Add the synthetic tests in section 14.2: exact block ends/tempPeak,
      pointer-branch matrix, alias tags/`AliasTarget`, `SkipAssetStream`
      exactness, XModel alias/branch cases, XAnim synthetic layout, material
      water/edge layouts, realistic Menu/XModel stop regressions.
- [ ] Add/adjust selection-ranking tests for new attachment/variant rules (e.g.
      red-dot M4 choice, exact before variant, viewhands/knife excluded).
- [ ] Optional opt-in retail harness/tests (section 14.3) gated on file presence;
      never require `D:\Games\Call of Duty 4` for default test runs.
- [ ] Register any new test function in `main()`.

### 18.8 `config.cfg` and docs

- [ ] No config changes required for defaults unless adding a documented key; if
      a new key is used (e.g. extra zones or diagnostics), document it and keep
      sensible defaults. `game.cod4Path` remains configurable; no hardcoded
      developer paths in code.
- [ ] Update `docs/` notes only if implementation changes documented behavior;
      this handoff file describes the target, not a claim the work is done.

---

## 19. Glossary and reference index

### 19.1 Glossary

| Term | Meaning in this project |
| --- | --- |
| Fastfile / `.ff` / zone | CoD4 asset archive: 8-byte magic (`IWffu100` unsigned, `IWffs100` signed), 4-byte version, zlib stream; inflated image contains `XFileHeader` (44 bytes), `XAssetListHeader` (16 bytes), script strings, asset array, asset stream data. |
| `XFileHeader` | 44 bytes: size, externalSize, and `blockSize[9]` for TEMP(0), runtime(1-3), VIRTUAL(4), LARGE(5), PHYSICAL(6), VERTEX(7), INDEX(8). |
| `XAssetList` / `XAssetListHeader` | Top-level list: script string count/pointer, asset count/pointer; followed by script strings and an array of 8-byte `{type, headerPtr}` entries. |
| Block | Loader allocation/streaming arena: 0 TEMP, 1-3 runtime, 4 VIRTUAL, 5 LARGE, 6 PHYSICAL, 7 VERTEX, 8 INDEX. Only VIRTUAL slots are alias-reachable in saved data. |
| TEMP | Rewindable block for asset structs/nested structs. `Push` saves block+cursor; `Pop` restores TEMP cursor only when returning from TEMP; `tempMemoryPosition`/`tempPeak` survive till end. |
| VIRTUAL | Main stream block for asset arrays, strings, material/xmodel nested data, alias slots. Never rewound on pop. |
| VERTEX / INDEX | Blocks for XModel vertex (`verts0`, 32 bytes/vertex) and index (`triIndices`, 6 bytes/triangle surface) streams; never rewound. |
| Saved pointer / fixup | 32-bit value in zone data: `0` null, `0xFFFFFFFF` follow (inline), `0xFFFFFFFE` inserted (inline + new VIRTUAL alias slot), other nonzero = alias `((block<<28)|pos)+1` pointing to a VIRTUAL slot, no stream bytes. |
| Alias slot | A 4-byte VIRTUAL field whose address is a saved alias target; e.g., top-level asset header slot at `assetsArray + 8*i + 4`, xmodel material handle entry, material texture-table image entry at +8, inserted slot. |
| Alias target map | Walker-built map from alias fixup to target metadata (type/name/streamOffset/headerOffset/topLevel); decoders resolve alias handles through it. |
| `DB_AllocStreamPos` | Aligns current block cursor (and `tempMemoryPosition` if TEMP) and returns `NextObject` without advancing size; subsequent streamed data advances cursor/memory. |
| `DB_InsertPointer` | Allocates a 4-byte aligned-4 slot in VIRTUAL (via push VIRTUAL, alloc, advance +4, pop); used for inserted (`-2`) asset pointers before nested load. |
| `DB_LoadString` | Allocates `len+1` bytes align 0 in current block and streams the string bytes; no alias slot. |
| `tempPeak` / `CheckEnd` | High-water TEMP position; at end of `DB_ReadZone`/check, final TEMP block position is forced to `tempPeak` for header validation. |
| `XModel` | 220-byte header + name string + bone/attribute arrays + surfaces + material handles + collision + boneInfo + phys refs. |
| `XSurface` | 56-byte surface record (`vertCount` u16@2, `triCount` u16@4, `blendCounts` i16[4]@16, `vertsBlend` ptr@24, `verts0` ptr@28, `vertListCount` u32@32, `vertList` ptr@36, `triIndices` ptr@12); stream order vertsBlend, verts0, vertList(+collision trees), triIndices. |
| `verts0` | Packed 32-byte vertex: pos (3f)@0, packed UV u32@20, packed normal@24, packed tangent@28. |
| `vertsBlend` | Short array: base bone offset then `(boneOffset, weight)` pairs per blend stage; `boneOffset >> 6` gives bone index, weights normalized. |
| `XRigidVertList` / collision tree | Rigid skin bind info per surface (12 bytes each: `boneOffset`@0, count@2 u16, `collisionTree` ptr@8); follow tree is 40 bytes: trans[3]@0, scale[3]@12, nodeCount@24, nodes@28, leafCount@32, leafs@36; nodes 16 bytes align 15, leafs 2 bytes align 1. |
| `DObjAnimMat` / `baseMat` | 32 bytes per bone: quat[4] floats, trans[3] floats, transWeight; stores world bind transforms used for `bindWorldPos/Rot`. |
| `XAnimParts` | 88-byte header + name + script-string tracks + notify/delta/data arrays/indices; `numFrames` u16@14, `numFrames` controls byte vs short index mode; delta parts hold translation/quat animation data. |
| `XAnimParts` track categories | 0 identity rot, 1 animated quat (z,w), 2 animated quat (xyzw), 3 static quat (z,w), 4 static quat (xyzw), 5 animated trans (byte keys), 6 animated trans (short keys), 7 static trans (dataInt floats), 8 no translation, 9 total bone count. |
| `Material` | 80-byte header + inline name + technique set + texture/constant/state-bit tables. Counts at +58/+59/+60; name ptr@0; techniqueSet ptr@64; textureTable@68; constantTable@72; stateBitsTable@76; technique indices/state entry at +24. |
| `MaterialTechniqueSet` | 148-byte struct with name ptr@0 and 34 technique pointers inline; streamed after name, each follow technique streams its pass array and strings. |
| `MaterialTextureDef` | 12-byte texture table entry: nameHash@0, sampler@6, semantic@7, image pointer@8 (`semantic 11` = water). |
| `MaterialConstantDef` | 32-byte entry: nameHash@0, name[12]@4, vec4 literal@16; constant table align 16. |
| State bits table | 8-byte entries (`bits`, `state`); selected by technique index; decoded into blend/cull/alpha-test/depth-write state in decoder. |
| `GfxImage` | 36-byte header (mapType@0, texture/loadDef ptr@4, width/height u16@24/+26, name ptr@32 in current decoder layout) + name string + loadDef; name is loaded first in stream order. |
| `GfxImageLoadDef` | 16-byte header: levelCount u8@0, dimensions u16@2/+4/+6, format fourcc@8, resourceSize u32@12, followed by resourceSize bytes if nonzero. Zero resource = delayed/external `.iwi`/`.iwd` load. |
| IWI / IWD | CoD4 image format (`.iwi`, 28-byte header + mip data) stored loose or inside zip `.iwd` archives under `images/`. |
| `WeaponDef` | 2168-byte struct; contains `gunXModel[16]` at +12, `handXModel` at +76, many Fx/Material/sound pointers, attachment/viewmodel refs. Walker records nested XModels from `gunXModel`/hand/other fields. |
| `GfxWorld` | 732-byte map world header with static/draw model surfaces, materials, images, cells/portals, lightmaps; nested assets recorded by walker. |
| `ClipMap` / `ClipMapPvs` | Map collision/BSP data (284-byte header), static models, brush data, entities, runtime pointers; synthetic `TestMapZoneAssetWalk` covers layout. |
| `GameWorldSp` / `GameWorldMp` | Single-player/multiplayer script path node world data. |
| Script strings | Zone-level string table referenced by uint16 indices (XModel boneNames, XAnim tracks, etc.). |
| LOD | XModel level of detail (`lodInfo[4]` at header+40, 28 bytes each; `numLods` i16@196); LOD0 surfaces are the full-detail set. |
| `AnimPosePlausible` | Character loader guard sampling a clip on the skeleton and checking finiteness, height relative to bind height, and reach; logs bone world positions on failure. |
| Map material fallback | Keyword-based ranking of real zone materials for synthetic Radiant/cooked material names when exact CoD4 name is unavailable (`CodMapMaterialFallbackCandidates`). |
| Viewmodel | First-person weapon model (`viewmodel_*_mp` XModel) + real materials; catalog ids AR/SMG/sniper/shotgun/pistol. |
| `CodMaterialCache` / `CodCache` | Map-side static cache of opened zones, image search roots, material name→renderer material ID, and textured/flat counts. Needs per-map/renderer lifetime. |
| `NE_WALK_TRACE` | Env var enabling `W ... begin/end` walk trace in `fastfile.cpp`. |
| `NE_LOG_FILE` | Env var; `Log` appends timestamped lines to this file. |

### 19.2 Reference: unlinker_pc (ground truth)

Root: `C:\Users\Umar\Downloads\unlinker_pc-main`.

| File / function | Why to read it |
| --- | --- |
| `src/core/zone_stream.h/.cpp` | Exact saved-pointer flags/encoding, `DB_ReadZone`, `DB_PushStreamPos`, `DB_PopStreamPos`, `DB_AllocStreamPos`, `DB_InsertPointer`, `DB_LoadString`, `Load_Stream`, `FindSavedPointer`, `DB_ConvertOffsetToAlias`, `CheckEnd`, block/temp-memory semantics. |
| `src/core/zone_file.h/.cpp` | Magic/version/zlib header parsing and zone decompression/layout. |
| `src/cod4/load/load_assetlist.cpp` | Top-level XAssetList: header, script strings, asset array, asset header pointer handling, per-asset `Load_XAssetHeader` dispatch. |
| `src/cod4/load/load_r_material.cpp` | `Load_Material`, technique set/technique/pass, texture/constant/state-bit tables, pointer branches, alignments. |
| `src/cod4/load/load_r_image.cpp` | `Load_GfxImage`, `GfxImageLoadDef`, name/texture order, delayed load resource handling. |
| `src/cod4/load/load_xmodel.cpp`, `load_r_xsurface.cpp`, `load_xanim.cpp` | XModel/XSurface/XRigidVertList/collision/materialHandles/boneInfo/physGeoms and XAnimParts exact stream order, sizes, offsets, alignments. |
| `src/cod4/load/load_primtypes.cpp`, `load_custom.cpp` | Menu/MenuList/statement/expression, Font, Weapon, Fx/ImpactFx, sound aliases/custom string pointer loads, PhysPreset, etc. |
| `src/cod4/load/load_cm_local.cpp`, `load_r_bsp.cpp`, `load_g_bsp.cpp` | ClipMap/ClipMapPvs, GfxWorld/GfxCell/GfxPortal, GameWorldSp/Mp map loaders and runtime pointer behavior. |
| Unlinker struct headers under `src/cod4/` (e.g. db_assettypes.h / engine sizes) | Actual C struct field offsets and sizes (e.g. MaterialConstantDef 32, GfxWorld 732, XModel 220, WeaponDef 2168, DObjAnimMat layout). |
| `out/unlinker_cod4.exe` | Working unlinker binary for cross-checking asset dumps/names/offsets on the retail `.ff` files. |

### 19.3 Reference: workspace files and log markers

| Path | Role / markers |
| --- | --- |
| `src/assets/fastfile.h`, `src/assets/fastfile.cpp` | `Zone::Open`, `ResolveAlias`, `ResolvePtr`, `AliasSlotCount`, `BlockPosition`, `SkipAssetStream`, `OpenZoneCached`, `NE_WALK_TRACE`; current stop messages `menu statement count implausible`, `xmodel counts implausible`. |
| `src/assets/xmodel_decode.cpp` | `DecodeXModel`, `DecodeXAnim`, `DecodeXModelByName`, `DecodeXAnimByName`, `ZoneStrings`; error strings `xmodel not in zone`, `xanim not in zone`; material handle resolution. |
| `src/assets/material_decode.cpp` | `DecodeMaterial`, `DecodeMaterialAt`, `DecodeMaterialByName`, `DecodeImageAt`/`ResolveImage`, `ResolveImage`, image roots / `.iwd` loading, warnings like `technique set is a block alias`. |
| `src/app/character_loader.cpp` | `LoadLobbyCharacter`, `ConvertSkeleton`, `AppendModelSurfaces`, `DecodeSurfaceMaterials`, `ConvertCodAnim`/`ConvertAnim`, `AnimPosePlausible`, `StripAssetPrefix`, `RankedCandidates`; logs prefixed `character:`. |
| `src/app/map_app.h` | Selection helpers: `CodViewModelCandidates`, `CodViewModelKeywords`, `RankCodViewModelNames`, `CodMapMaterialFallbackCandidates`, `MapCatalogWeaponDef`, `MapCatalogViewModelMetrics`. |
| `src/app/map_app.cpp` | `LoadCodZones`, `CodMaterialCache`/`CodCache`, `CodMapMaterial`, `CodWeaponViewModel`, `MapGpuScene::Upload`, `BuildViewModel`, `BuildAttachmentModel`; logs `map materials:`, `cod weapon`, `map: GPU scene up`. |
| `src/core/engine.cpp` | `Log`, `NE_LOG_FILE`, config parsing (`-set`, `--config`). |
| `config.cfg` | `lobby.assets=zone/english/lobby_assets.ff`, `lobby.body=body_mp_usmc_assault`, `lobby.head=head_mp_usmc_tactical_mich`, `lobby.idle=casual_stand_idle`, `game.map=map_source/mp_lobby.map`, `game.startInMap=0`; add/use `game.cod4Path` if configured. |
| `tests/test_core.cpp` | Existing tests listed in section 14.1, notably `TestBlockAliasResolution`, `TestMapZoneAssetWalk`, `TestMaterialDecode`, `TestMaterialSlotCascadeAndIwd`, `TestCommonMpAssetWalk`, `TestMapSession` selection checks; add new tests from section 14.2 and register in `main()`. |
| `CMakeLists.txt`, `build.bat` | Targets `NewEngine`, `test_core`, `ne_cooker`; MinGW Makefiles build `cmake --build build -j4 --target ...`; executables under `build\`. |
| Retail zones | `D:\Games\Call of Duty 4\zone\english\lobby_assets.ff`, `mp_lobby.ff`, `common_mp.ff`, `mp_backlot.ff`, etc. Known lobby reference block ends: temp=368, virtual=2245493, vertex=9199648, index=1914092; known handles `0x4000fc45` (body material), `0x40017fd9`, `0x40017fe1` (head materials); body `body_mp_usmc_assault` (51 bones, 5 LOD0 surfaces), head `head_mp_usmc_tactical_mich` (7 LOD0 surfaces). |
| Log markers to grep | `zone:`, `character:`, `map materials:`, `cod weapon`, `map:`, `viewmodel`, `procedural viewmodel`, `using placeholder character`, `block alias`, `not in zone`, `decode failed`, `walk stop`/`stoppedAt`. |

### 19.4 Suggested order for the next session

1. Re-read sections 4, 5 and 7; keep unlinker `zone_stream.cpp`, `load_assetlist.cpp`,
   `load_xmodel.cpp`/`load_r_xsurface.cpp`, `load_r_material.cpp`,
   `load_r_image.cpp`, `load_xanim.cpp` open side by side.
2. Implement the exact walker + `AliasTarget`/slot registry in
   `fastfile.h/.cpp`; get synthetic block-end and alias tests green.
3. Trace real `lobby_assets.ff` until walk ends exactly at the four header block
   sizes; then fix `common_mp.ff` menu walk and `mp_backlot.ff` xmodel walk.
4. Fix decoder pointer branches/cursors (`material_decode.cpp`,
   `xmodel_decode.cpp`) and verify lobby body/head XModel + Material + texture +
   XAnim decode in logs/scratch harness.
5. Fix `character_loader.cpp` head exactness, skeleton/attach, skinning, anim
   semantics and material assignment; validate in lobby visually.
6. Fix map zone loading/material cache/exact resolution in `map_app.cpp/.h`;
   validate `mp_backlot` world materials.
7. Fix real viewmodel lookup/materials/attachment overlays; validate all five
   catalog guns.
8. Add remaining tests/diagnostics, run all gates in section 15, and report logs,
   before/after numbers and any residual limitations.


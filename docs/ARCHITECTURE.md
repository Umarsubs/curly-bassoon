# NewEngine architecture

PUBG/Battlefield-style game, written fresh. KisakCOD (CoD4) is the
reference for asset formats and hard-won lessons (menu system, lobby);
no retail code or retail runtime structure is carried over. DX11
renderer, C++17, header-heavy modules, data-driven, hot-reloadable.

## Module map

| Module | Path | Owns |
|---|---|---|
| core | `src/core` | math (Z-up, meters), engine loop, config/dvars, logging, jobs |
| platform | `src/platform` | Win32 window, input (kb/mouse/pad, action mapping), timer, virtual filesystem + hot-reload watch |
| render | `src/render` | DX11 device/swapchain, HLSL shaders, meshes, materials, camera, lighting (sun/omni/spot), post (ACES tonemap) |
| scene | `src/scene` | entity/component, transform hierarchy, frustum culling, LOD |
| anim | `src/anim` | skeleton/pose, clips, blend tree + state machine, character (body+head+attachments) |
| assets | `src/assets` | registry + handles + async load, texture decode (.iwi/DDS), CoD4 import (xmodel/xanim/material), Radiant .map import, fastfile (.ff) zone reader |
| ui | `src/ui` | retained menu tree, anchors/layout, expression language |
| lobby | `src/lobby` | PUBG lobby state machine, inventory/loadout, showcase, party, matchmaking screens, progression (ranked/seasons/missions/pass in `progression.h`) |
| game | `src/game` | player controller, weapons/ballistics, battle-royale gamemode (zone, loot, squads) |
| physics | `src/physics` | brush collision world, capsule sweep, raycasts, projectiles |
| net | `src/net` | client/server, delta snapshots, prediction/reconciliation, lag compensation |
| audio | `src/audio` | mixer, buses, 3D spatialization |

Dependency direction (no cycles, lower never includes higher):
`core <- platform <- assets <- scene/anim <- render <- ui/lobby/game`,
with `physics` on core only, `net` on game+physics, `audio` on core.
The renderer never sees retail formats: assets decode into engine
structs (`ModelData`, `MapData`, `TextureData`) first.

## Data flow: lobby -> match

1. **Boot**: platform window + DX11 device; asset registry registers
   CoD4 loaders; virtual filesystem mounts base game, then mod dir
   (mod files override base, same as rawmenus in KisakCOD).
2. **Lobby**: `lobby::Lobby` state machine drives retained-UI screens.
   The showcase is a scene with one `anim::Character` (body + head at
   `J_Spine4` + idle clip) rendered worldless with its own camera —
   no map, no cgame, no match flow. Inventory equip changes swap
   attachments and refresh the showcase immediately.
3. **PLAY**: lobby emits `onStartMatchmaking(selection)`; net layer
   queues (solo/training locally at first). Matchmaking progress and
   match-ready come back through lobby callbacks; ESC/back never
   falls through into gameplay.
4. **Loading**: map import (`.map` cooked at load, `.ff` zones for
   retail assets) builds collision brushes + render surfaces +
   spawns/lights; gamemode initializes zone/loot/squads.
5. **Match**: fixed-step simulation (player controller is a pure step
   function shared by client prediction and server), snapshots at
   tick rate, interpolation for remote players, lag-compensated
   hit registration. HUD is the same retained UI + expressions.
6. **Return**: match end / disconnect tears down the match scene and
   re-enters the lobby state machine at the showcase screen.

## Threading

- **Main thread**: platform pump, UI, lobby/game state, render submit.
- **Asset workers**: registry async loads (decode on workers, GPU
  upload queued back to main/render thread). Hot reload reuses this
  path: filesystem watch -> reload queue -> generation bump on handle.
- **Jobs** (`core/jobs.h`): parallel-for over scene culling, anim
  evaluation, physics broadphase. Simulation itself stays
  single-threaded and deterministic for prediction/replay.
- **Audio**: mixer renders on the device callback thread; game posts
  voice commands through a lock-free queue.
- **Net**: socket receive thread into a packet queue; snapshot
  encode/decode on main thread at tick boundaries.

Rule: no subsystem blocks the main thread on IO or decode; anything
slow is a handle that resolves later, with fallbacks (checkerboard
texture, bind pose) so missing assets never crash or black-screen.

## Asset pipeline

Sources, in priority order:

1. **Raw CoD4 exports** (`raw/xmodel`, `raw/xanim`, `raw/materials`,
   `.iwi` images, Radiant `.map`) — easiest to parse, mod-tools
   friendly, hot-reloadable. This is the day-to-day path.
2. **Fastfiles** (`.ff` zones, e.g. `lobby_assets.ff`) — zlib-inflated
   serialized asset database; `assets/fastfile.h` is the zone layer
   (inflate, headers, enumeration, pointer fixups), per-type decoders
   walk the structs into the same engine structs as raw import.
3. **Own cooked format** (later): cooker merges map surfaces,
   pre-tessellates patches, packs textures; runtime loads cooked only.

Import contracts are the structs, not the files: `ModelData`,
`AnimData`, `MaterialDef`, `MapData`, `TextureData`. Units convert at
import (CoD unit ~= inch -> meters), Z-up is kept end to end.
Malformed retail data is untrusted input: decoders bounds-check and
return errors, never crash.

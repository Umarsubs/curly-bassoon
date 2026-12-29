# NewEngine roadmap

Lobby first, then large-map shooter. Every milestone ends playable;
a milestone is done only when its exit criteria are visibly true in a
running build, not when the code merely exists. See PLAN.md for the
short version and ARCHITECTURE.md for module boundaries.

## M0 — Skeleton (writing now)
Core math/engine/config, platform window/input/timer/filesystem,
DX11 device + shaders + post, scene/anim/UI/lobby/game/net/physics/
audio headers, asset import contracts.
**Exit:** project configures with CMake, opens a window, clears with
tonemapped post, shows FPS; lobby UI tree renders as draw list.

## M1 — Lobby showcase
Asset registry + raw xmodel/xanim/material/.iwi decode; character
(body + head + idle) in a worldless scene; retained-UI lobby screens
(showcase, inventory, party, play select) with drag-rotate.
**Exit:** PUBG-style lobby on screen, character standing and idling
with head attached, PLAY/Inventory/Settings/Quit working, ESC safe,
equip changes visible on the character. (This is the milestone the
KisakCOD lobby was chasing; here it is the native path, no retail
scene pipeline underneath.)

## M2 — Fastfile assets
Zone reader (`fastfile.h`) + per-type decoders for xmodel/xanim/
material/image; load `lobby_assets.ff` directly.
**Exit:** lobby runs from the .ff alone with raw folder renamed away;
missing/corrupt zone reports an error and falls back, never crashes.

## M3 — Map + movement
Radiant `.map` cook (brushes -> collision + render), player
controller with capsule sweep, first-person camera, training map.
**Exit:** walk/sprint/crouch/jump around an imported map (mp_lobby
room first, then a real map), collision solid, no fall-through.

## M4 — Shooting
Weapons (hitscan + projectiles), recoil/spread, targets with hit
reactions, HUD (crosshair, ammo, health) via UI expressions, audio
for fire/impacts.
**Exit:** range test playable: fire, reload, ADS, hit markers,
damage falloff verified against weapon defs.

## M5 — Battle royale loop (local)
Gamemode: drop, loot tables, shrinking zone, squads of bots or
dummies, kill/placement bookkeeping, match end -> lobby return.
**Exit:** full local match loop lobby -> drop -> loot -> zone ->
placement screen -> lobby, no manual resets.

## M6 — Networking
Client/server over UDP, delta snapshots, prediction/reconciliation,
interpolation, lag compensation; lobby matchmaking talks to a real
server process.
**Exit:** two clients on LAN in one match, movement and shooting
consistent, disconnect returns each client to its lobby.

## M7 — Scale + polish
Large-map streaming/LOD, shadow maps, vehicles, character
customization depth, cooked asset format + cooker tool, map editor
path beyond Radiant import.
**Exit:** big map at target frame rate with vehicles and full
customization; cooked build loads without raw assets.

## Standing rules
- Deliver edited files only; never claim a milestone works before it
  is seen running.
- Retail formats are import sources, never runtime dependencies
  beyond M2's zone reader.
- New systems replace old ones whole (lobby scene, UI, renderer);
  no patching retail behaviour back in.

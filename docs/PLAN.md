# NewEngine — full plan

Target: PUBG/Battlefield-style game. Lobby first (character showcase,
inventory, matchmaking), then large-map shooter. Learn from KisakCOD
(CoD4) source: asset formats, xmodel/xanim, materials, menu system —
but write our own systems, modern structure, no retail baggage.

## Principles
- Own every subsystem; retail code is reference, not foundation.
- Playable at every milestone. Lobby -> character -> map -> shooting.
- Data-driven: assets, UI, gameplay defined in files, hot-reloadable.
- DX11 renderer (DX9 path kept only inside KisakCOD reference tree).

## Milestones
1. Core: math, containers, logging, jobs, file system, config/dvars.
2. Platform: Win32 window, input (kb/mouse/pad), timing.
3. Render DX11: device, swapchain, shaders (HLSL), textures, meshes,
   materials, lighting (sun + omni + spot), shadows, post (tonemap).
4. Assets: import xmodel/xanim/material/iwi from CoD4 raw/fastfiles;
   own cooked format later.
5. Scene: entity/component, transforms, culling, LOD.
6. Anim: skeleton, clips, blend tree, IK basics, ragdoll later.
7. UI: retained menus, layout, anchors, expressions (from our menu
   upgrades), hot reload.
8. Lobby: character showcase scene, customization, inventory,
   party, matchmaking screens. PUBG layout.
9. Game: player controller, weapons, ballistics, vehicles later.
10. Net: client/server, snapshots, prediction.
11. Audio: mixer, 3D positional.
12. Physics: collision, character capsule, raycasts; vehicles later.
13. Tools: asset cooker, map editor path (Radiant .map import first).

## Layout
src/core, platform, render, scene, anim, ui, lobby, game, net,
audio, physics, assets. docs/ for design. tests/ per module.

## Status
Writing started 2026-12-28. Core + render skeleton first.

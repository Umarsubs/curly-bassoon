# Mods

Data-only mods: custom maps, weapons and cosmetics from text
files. **No code ever runs from a mod folder** — there is no
scripting, no DLL loading, no shell. The engine parses the files
below, sandbox-validates them, and merges the content.

## Layout

Drop a folder into `mods/` (config `mods.dir`; disable all mods
with `mods.enabled 0`):

```
mods/
  my_mod/
    mod.txt                    manifest (required)
    maps/
      my_island.mapdef         terrain or authored map
      my_range.map             authored map file (Radiant .map)
    weapons/
      my_gun.weapondef
    cosmetics/
      my_hat.cosmeticdef
  mods_state.txt               managed by the lobby (order + disabled)
```

`mods/example_pack/` in the repo is a working example of all
three content kinds. Manage mods in the lobby **Mods** screen:
enable/disable, reorder, refresh after editing files, export a
mod as a shareable `.nemod` package or import `.nemod` files
dropped in the mods folder. Changes apply immediately (weapon
changes take effect next match).

All files are `key=value`, one per line, `#` starts a comment
line. Keys are case-insensitive. Unknown keys warn and are
ignored; duplicate keys and malformed lines are errors.

## Manifest (`mod.txt`)

| key | meaning |
| --- | --- |
| `id` | required, 2–64 chars of `[a-z0-9_-]`; content ids namespace under it |
| `name` | display name (default: id) |
| `version` | `1.2.3` (default `1.0.0`) |
| `author`, `description` | display text |
| `api` | required, must be `1` (higher = needs a newer engine, not loaded) |
| `priority` | −1000..1000, default 0; lower loads earlier |
| `depends` | comma list: `other_mod`, `lib>=1.2.0`, `lib=1.0.0` (`>= <= > < =`) |
| `conflicts` | comma list of mod ids that cannot load with this one |

## Load order

Mods apply in load order; **later mods win** when two defs claim
the same content id (the clash is reported on the Mods screen).
Default order is `priority` ascending, then id. The Mods screen
Up/Down buttons set a custom order, persisted with the
enabled/disabled set in `mods/mods_state.txt`. Dependencies
always load before their dependents regardless of order; a
missing/disabled/wrong-version dependency, a dependency cycle,
or a conflict with an earlier mod leaves the mod unloaded with
the reason shown on its row. Duplicate mod ids: the first
folder (in load order) wins.

## Content ids and overriding

Every def id must be namespaced: `id=<modid>.<name>`. To
override base-game or another mod's content, add
`replaces=<target id>` — the def registers under the target id
and wins/loses by load order. Base targets include map ids
(`erangel`, `miramar`, `sanhok`, `vikendi`, `training`),
cosmetic catalog ids (e.g. `head_cap`), and weapon ids
`base.ar416`, `base.smg9`, `base.sr98`, `base.sg12`, `base.p9`
(overriding one swaps that loot-catalog gun's stats/name next
match; its procedural viewmodel stays). A weapon **without**
`replaces=` is a brand-new gun: it joins the ground-loot pool
next match (mod guns lead the pool, seed-rotated, ahead of the
base catalog) with a procedural viewmodel generated from its
stats — class picks the archetype, `rangeFull`/`muzzleVelocity`
stretch the barrel, `magSize` drops the magazine (box mag +
bipod at LMG sizes), `pellets`/`damage` fatten the bore,
`adsZoom` raises the sight line (scope tube at 3x+), bolt/pump
modes add their hardware. It loots with a class signature
attachment and ~6 magazines of reserve, fires/reloads/ADSes
like a base gun, and replicates over LAN (catalog ids 5+, in
mod load order; 59 mod guns max, melee/throwable defs do not
join the pool).

## Maps (`maps/*.mapdef`)

| key | meaning |
| --- | --- |
| `id`, `replaces`, `name`, `description`, `image` | header; `image` is a bare asset name |
| `biome` | `temperate` / `snow` / `desert` |
| `seed` | number, or a word (hashed stably, like the PLAY seed box) |
| `sizeMeters` | 100–4000, island size |
| `towns` | −1 auto, 0 none, up to 64 |
| `recommendedPlayers` | 1–128 |
| `authored` + `mapFile` | `authored=1` with `mapFile=maps/x.map` (relative, inside the mod) loads that Radiant `.map` instead of terrain |

Terrain mod maps appear as PLAY cards and build like the
catalog islands (seed box applies). Authored mod maps load
their `.map` file. `game.mapPreset` in config also accepts a
mod map id.

## Weapons (`weapons/*.weapondef`)

Header plus: `class` (pistol/smg/ar/lmg/dmr/sniper/shotgun/
melee/throwable), `ammo` (light/medium/heavy/shells/sniper/
energy/none), `modes` (comma list of semi/burst/auto/bolt/
pump), and the stat fields of `game::WeaponDef` — `rpm`,
`damage`, `headshotScale`, `limbScale`, `pellets`, `rangeFull`,
`rangeMin`, `damageMinScale`, `muzzleVelocity`, `dragK`,
`hitscan`, `adsZoom`, `penetration`, `magSize`, `reloadTime`,
`tacticalReloadTime`, `adsTime`, `drawTime`, `holsterTime`,
`hipSpreadDeg`, `adsSpreadDeg`, `spreadPerShotDeg`,
`spreadRecoverPerSec`, `recoilPitch`, `recoilYaw`,
`recoilRecoverPerSec`, `recoilFirstShotScale`,
`moveSpeedScale`, `adsMoveSpeedScale`, `burstCount`, plus bare
asset names `fireSound`, `suppressedSound`, `reloadSound`,
`drySound`, `viewModel`, `worldModel`. Omitted fields keep the
engine defaults. Out-of-range values reject the def (never
silently clamped).

## Cosmetics (`cosmetics/*.cosmeticdef`)

Header plus: `slot` (head/face/torso/legs/feet/hands/backpack/
weapon_skin/vehicle_skin/emote/spray/banner/title), `rarity`
(common/uncommon/rare/epic/legendary/mythic), `color` and
`accentColor` as `RRGGBB` hex, `style` 0–8 (procedural part
variant), `model`/`icon` bare asset names, and `emote`
(wave/dance/sit, required for `slot=emote`). Mod cosmetics are
**free**: they are granted when the mod is enabled, and
`price`/`currency` cannot charge BP or G-coin.

## Sandbox rules

A mod that breaks these is not loaded (reason on its Mods row);
a single bad def file is skipped while the rest of the mod
loads:

- No executable or script files anywhere in the folder
  (`.exe .dll .so .bat .ps1 .sh .js .lua .py …`).
- No path traversal: referenced paths must be relative, inside
  the mod folder; `..`, absolute paths, drive letters and
  symlinks escaping the mod (or the mods folder) are rejected.
  Asset references (model/icon/sound/image) are bare names.
- Caps: manifest/def files 64 KiB, 512 files and 64 MiB per
  mod, 128 defs per kind, 256 mods.
- Namespaced content ids; explicit `replaces=` to override.
- Stat ranges on weapons/maps/cosmetics as above; free
  cosmetics only; string length caps; no binary/control bytes
  in data files.

## Packaging (`.nemod`, workshop-style)

**Export .nemod** on the Mods screen writes the selected mod to
`mods/<id>-<version>.nemod`: a plain ZIP of the mod folder
(`mod.txt` at the archive root), deterministic bytes for
identical input, openable by any zip tool. Share that one file;
the receiver drops it in their mods folder and presses
**Import .nemod**, which installs it as `mods/<id>/` (a single
wrapping folder in the zip is unwrapped; importing over an
existing install is the update flow) and rescans.

Import treats the package as untrusted: the whole archive is
validated before anything is written — safe relative paths only
(no zip-slip), no executable/script entries, no symlinks,
encryption, zip64 or multi-disk, entry/uncompressed caps equal
to the mod sandbox, CRC32 per entry, manifest id/api checked —
then extracted to a staging folder and renamed into place, so a
bad package never leaves a half-installed mod.

## Modded LAN (checksum sync)

Hosting with mods loaded advertises them: LAN discovery carries
the loaded-mod count + a fingerprint (the server browser tags
rows `[mods xN]`, or `[MOD MISMATCH xN]` when yours differ),
and protocol v5 sends the full host list — id, version and a
SHA-256 checksum over every file in each mod folder, in load
order — in the connect handshake and whenever it changes live.
The joiner compares it against its own loaded mods and warns
with the exact problem (`MOD MISMATCH: host runs alpha 1.2.0 -
you are missing alpha; extra local mod(s) enabled: gamma ...`)
when anything is missing, extra, a different version, edited
(checksum differs), or in a different load order (order decides
content conflicts and mod-weapon catalog ids, so it is part of
the identity). The warning does not block joining — install or
enable the same mods (`.nemod` import) to clear it. The same
files checksum identically however they arrived (folder copy or
`.nemod`), because the hash covers relative paths + file bytes,
not folder names or timestamps.

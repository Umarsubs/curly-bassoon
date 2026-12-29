# NewEngine

Fresh game engine, PUBG/Battlefield target, learned from KisakCOD
(CoD4) source. DX11 renderer, own scene/anim/UI/lobby/game systems.

See docs/PLAN.md. Writing started 2026-12-28.

## Dedicated server

`NewEngine --dedicated` runs a headless host: no window, no local
player, just the authoritative server (60 Hz sim, 20 Hz snapshots)
+ LAN announcer, so it shows in the lobby server browser and
friends join by IP. It reads `server.cfg` if present (else
`config.cfg`; `--config <path>` and `-set <name> <value>` override,
plus `--port/--map/--name/--max-players`). Config: `server.name`,
`server.port` (0 = `net.port`), `server.maxPlayers`,
`server.mapRotation` (comma list; a `.map` path loads its collision
+ spawns, a bare catalog name like `erangel` is a terrain island -
append `@seed`, e.g. `miramar@4242`, for a custom seed),
`server.mapDuration` (seconds per map before rotating, 0 = stay),
`server.resumeGrace` (reconnect/resume window, default 30),
`server.mode`, `server.motd`, `server.statsInterval` /
`server.statsLog`, `server.banFile`; `net.discovery`/`net.announce`
and the `net.validation*` anti-cheat vars work as in a lobby host.

Admin console is stdin (pipe a script in, or type live):
`help`, `status`, `players`, `kick <id|name> [reason]`,
`ban <id|name|ip> [reason]` (persisted to `server.banFile`,
rejoins auto-kicked), `unban <name|ip>`, `bans`, `say <text>`,
`map [name|next]`, `restart` (reload map, respawn all),
`stats`, `quit`. SIGINT/SIGTERM also stop cleanly. Every
`server.statsInterval` seconds a `key=value` stats line (uptime,
map, players/peak, joins/kicks/bans, packet/byte totals + rates,
snapshots, drops, validation violations, tick cost) is logged and
appended to `server.statsLog`. `--run-seconds N` exits cleanly
after N seconds (smoke tests). Protocol v4: rotation/restart
broadcasts a MapChange (map + terrain seed, resent until acked,
also in ConnectAccept) and connected clients auto-load the new
map; a client that drops auto-reconnects with its resume token
and reclaims its player id/squad/body within `server.resumeGrace`
(kicks/bans/explicit leaves are not resumable).

## Mods

Data-only mods from `mods/` (config `mods.dir`, `mods.enabled`):
a folder with a `mod.txt` manifest plus `maps/*.mapdef`,
`weapons/*.weapondef` and `cosmetics/*.cosmeticdef` text files
adds PLAY map cards (terrain or authored `.map`), weapon defs
(`replaces=base.ar416` etc. overrides a loot-catalog gun next
match; a new gun without `replaces=` joins the ground-loot pool
with a procedural viewmodel built from its stats) and free
granted cosmetics. The lobby **Mods** screen
enables/disables/reorders them, exports a mod as a shareable
`.nemod` package (plain zip) and imports `.nemod` files dropped
in the mods folder (later load order wins content
conflicts; dependencies load first; state persists in
`mods/mods_state.txt`). Sandbox-validated: no code/scripts, no
path traversal or symlink escapes, size/count caps, namespaced
ids, stat ranges. `mods/example_pack/` is a working example;
full format in `docs/MODS.md`.

## Map scene / battle royale

PLAY (or `-set game.startInMap 1`) loads `game.map`
(default `map_source/mp_lobby.map`) and starts a BR match:
bots (mannequin AI, fight each other + you), shrinking zone
scaled to the map, and loot: ground weapons (AR/SMG/sniper/
shotgun/pistol, with ammo + a signature attachment), attachments
(red dot/2x/4x scopes, suppressor, compensator, grip, extended
mag, laser), ammo crates, throwables, healing items and
levelled vest/helmet gear (loot rotates weapon / attachment / repair kit /
throwable / ammo / heal / gear). Bots drop their gun, their
surviving gear and a consumable roll.

Controls: WASD move, mouse look, Shift sprint, Space jump,
Ctrl crouch, C prone, Q/E lean, X slide, LMB fire, RMB ADS, R reload,
1/2/3 weapons, 4 throwable, 5 heal, 6 energy drink (below),
B fire mode, T emote (third-person, move/fire
cancels), E (tap) loot pickup, F or E swap with
a ground weapon (old gun drops in place), F drive/fly / bail
out / jump from plane / deploy chute, 7 repair kit, ESC lobby. Tab opens the in-match
inventory: 1/2/3 picks the gun, W/S or arrows select a backpack
attachment (or one equipped on the held gun), Enter attaches /
swaps / detaches, G drops it, Tab/ESC closes. Attachments change
the viewmodel (optic tube, suppressor can, grip, longer mag,
laser box + beam) and the stats (zoom, ADS time, recoil, hip
spread, mag size, muzzle sound/flash).

Throwables, healing, gear (`src/game/consumables.h`): you spawn
with 1 frag + 2 bandages; the rest is loot (ground rotation, bot
deaths, airdrops, training refill). Key 4 enters throwable mode
(press again cycles frag / smoke / flash / molotov), hold LMB to
charge the throw — a frag cooks while held, HUD fuse bar warns,
overcook pops in your hand — release to throw along the dotted
arc preview, RMB underhand toss, 1/2/3 back to a gun. Throws are
simulated bodies: arc, gravity, bounce off walls/floor with
friction, then frag blast (falloff + cover LOS + knockback,
self-damage counts), smoke volume (~26 s, blocks bot sight,
fogs your screen inside it), flashbang (blind by distance +
facing + LOS, white overlay, bots stop acquiring/firing), or
molotov (breaks on impact, fire zone burns ~12 s, afterburn on
exit). Key 5 heals smart (medkit when badly hurt, else bandage):
bandage 4 s / +15 HP / caps at 75, medkit 8 s / full. Key 6
energy drink: 3 s, +40 boost (HP regen + move speed while it
lasts). Healing is a channel with a hand-item animation (wrap /
two-hand work / drink tip-back), slow movement, and sprint /
fire / jump / weapon-switch / a hard hit cancels it keeping the
item; there is no free HP regen in a match. Vest and helmet loot
comes in Lv1/Lv2/Lv3 (30/40/55% reduction, own durability pool;
headshots route to the helmet, body hits to the vest, zone and
drowning bypass gear, fire half-bypasses; broken = no protection
until replaced, E only swaps for a better piece and drops the
old one). Bots wear gear too. HUD: throwable/heal counts with
keys, selected kind lit, charge + cook bars, use progress,
vest/helmet durability bars with level pips, boost bar, blind /
smoke overlays; Tab inventory summarises counts + gear.

Config: `game.bots` (12 enemy bots), `game.zone` (1), `game.loot`
(30), `game.vehicles` (4), `game.aircraft` (2), `game.drop` (1),
`game.map`, `game.fov`.
Set bots/loot 0 + zone 0 for a free shooting range.

Aircraft + vehicle damage/repair (`src/game/aircraft.h`,
`src/game/vehicle_damage.h`): a helicopter and a light plane
spawn with the match (`game.aircraft`, alternating; the plane
needs a big/terrain map for its takeoff run, nosed toward map
centre). F enters/exits the nearest ride (buggy/boat/aircraft).
Helicopter: hold Space to spool the rotor and lift, Ctrl
descends, WASD tilts to translate, Q/E pedal yaw, Shift boost,
hands-off collective hover-holds. Plane: W/S set a persistent
throttle, A/D bank to turn, Space/Ctrl elevator (Space rotates
at speed), R brakes on the ground roll, Shift boost; below
stall speed the nose drops and it mushes down until speed
builds. F at altitude bails out into the parachute drop
(freefall, F deploy, auto-canopy low); the empty aircraft flies
on and falls where it falls. Every rideable (buggy/boat/
aircraft) has hull damage states — scuffed, light smoke, heavy
smoke, burning, wreck — with smoke/fire puffs trailing the
engine bay, engine power loss as it worsens, occupant burn and
the hull burning itself out to a wreck; hulls are shootable and
take blast/crash/hard-landing damage. Repair kits are loot
(7-slot loot rotation, carry 3, you spawn with 1): stand at a
damaged hull and press 7 for a 6 s channel (+60% hull, clears
smoke/fire; moving/sprinting/firing/taking fire cancels and
keeps the kit; wrecks stay dead). HUD shows speed, altitude,
hull bar + damage state, repair progress and kit count;
aircraft mark the minimap. Arcade/training matches spawn none.

Training / custom / bot difficulty: PLAY Training is a firing
range — static, moving (rail-strafe) and pop-up aim-trainer
targets in lanes in front of spawn (drill + target count in the
PLAY select), bullseye capsule pays the headshot bonus, score /
accuracy / streak HUD, targets respawn, ammo and health refill,
no zone/bots/drop, no rewards. PLAY select also picks the map: Erangel (temperate island),
Miramar (desert, dunes + cacti), Sanhok (small island), Vikendi
(snow island, pines + snags) or Training (authored range). Cards
show biome/size/towns/players and a preview panel with measured
stats for the actual seed (land %, peak, mean height, slope,
towns, ~props, loot rate). Solo/Duo/Squad/Custom build the picked
island; Training and arcade modes stay on the authored map. The
seed box under the cards takes a custom terrain seed — click it
and type a number, `0x` hex, or any word (hashed), Enter applies,
ESC cancels; -/+ step it, Shuffle rolls a new one, Default
restores the preset seed. Same map + seed = same island; LAN
joiners are told the host's map/seed by protocol v5 and load it
automatically. PLAY Custom opens
match options in the PLAY select: bot count, bot difficulty,
zone speed (off/0.5x-3x), loot density, map/terrain (Lobby Map /
Island / Hills / Island XL / Flat Range / Snow Island / Desert
Island — changing it rebuilds the island and re-uploads the GPU
scene), time of day and weather. Solo /
Duo / Squad set the bot squadmate fill (0 / 1 / `game.squadBots`).
Bot difficulty presets (`game.botSkill`
recruit|regular|veteran|elite|mixed, Regular = original tuning)
drive reaction time, aim error, burst/pause rhythm, damage
dealt, spread, acquire range/FOV and combat movement; Mixed
rolls a deterministic spread per bot (squadmates never Recruit).
Floating damage numbers stack per target on your hits (white
body, orange headshot, red kill; `game.damageNumbers 0` or the
PLAY-select toggle turns them off). Range config:
`game.training 1` with `game.startInMap 1`,
`game.trainingDrill mixed|static|moving|popup`,
`game.trainingTargets` (12).

Arcade modes (`src/game/modes.h`): the second PLAY row —
**TDM** (6v6, first to 50), **Domination** (6v6, capture and
hold A/B/C, held points score 1/s, first to 200), **Gun Game**
(9-player FFA weapon ladder P9 -> SMG-9 -> SG-12 -> AR-416 ->
SR-98 -> SG-12 -> SMG-9 -> AR-416 -> knife; knife kill demotes
the victim, knife-rung kill wins) and **Infection** (12 players,
first infected picked after an 8 s countdown, infected melee
converts survivors, survivors win by holding to the 5:00 clock).
Team size / players, score limit and time limit are steppers in
the PLAY select. Arcade matches have respawns (3 s, 2 s spawn
protection, team spawn bases), health regen, no zone/loot/drop/
vehicles/airdrops/downing, objective bot AI (Domination bots push
points, infected hunt, survivors keep distance), score/objective
HUD + minimap markers + Domination capture pillars, and a results
card with the mode headline and full scoreboard. Config:
`-set game.mode tdm|dom|gungame|infection` (+ `game.modeScore`,
`game.modeTime`) with `game.startInMap 1` skips the lobby.
Arcade matches are bot-filled locally; arcade mode state is not
yet replicated over LAN (co-op/horde below are, via the
mode-state channel; bot bodies replicate in snapshots, v7).

**Horde** (`src/game/horde.h`, second PLAY row or
`-set game.mode horde`): endless escalating waves - grunts, then
runners, spitters, elites and a brute boss every 5th wave; wave
size/health/damage/speed scale with soft caps and party size.
Kills pay score + cash (headshot and kill-chain combo
multipliers), wave-clear and flawless bonuses on top. Between
waves the shop opens (30 s, ready-up with B to start early):
arrows select, Enter buys - heal, medkit, ammo, armor levels,
SMG/shotgun/AR/sniper, stacking damage/speed upgrades (prices
inflate), frags and a one-shot revive token. Downed players are
revived by a teammate channel, dead players return at the shop,
and the run ends when nobody is up. Solo or LAN host
(`net.mode host`): joiners spawn in (dead until the next shop if
a wave is live), see the wave/shop/score HUD from the host
snapshot and buy/ready through validated mode actions. A
validated purchase applies to the joiner's own body: the host
snapshot carries each player's shop stacks/armor/damage+speed
multipliers/revive tokens, and the joiner grants itself each
new stack exactly once (heal/medkit/ammo/armor/gun/frags;
damage stacks scale host-side, speed stacks in both sims).
Config: `game.hordeFirstShop`, `game.hordeShopTime`,
`game.hordeStartCash`.

**LAN bot body replication** (protocol v7): in every LAN mode
(BR, arcade, co-op, horde) the host's bots ride in the same
20 Hz delta snapshots as players - position/yaw, health +
maxHealth (brute-scale pools included), alive/downed, weapon,
squad, horde kind and elite/squadmate flags - relevance-capped
nearest-first per joiner so snapshots stay in the MTU budget.
Joiners spawn no local bots; they interpolate the replicated
bodies (mannequin, health bar, minimap, death fall + sink) and
their rounds into a bot go back to the host as a validated
BotHit, so joiner kills credit the joiner (horde cash/score
included). Host bots also acquire and can hurt joiners, not
just the host player. The dedicated server runs no bots, so it
replicates none.

Killcam / death recap / results: every character (and the zone
circle) is recorded at 10 Hz for the whole match. Dying replays
the last ~6 s from the killer's eyes (bots + your body posed from
the recording; ESC/click skips), then a death recap (killer,
weapon, distance, headshot, killer HP, damage timeline), then the
results card: placement, kills, damage, survival time,
headshot/longest-kill, squad table and itemised XP/BP rewards
(placement curve + kills + damage + survival + win bonus).
Enter/ESC returns to the lobby Results screen, where the rewards
are applied to your profile level/XP and BP balance exactly once
and saved to `profile.txt`; BACK TO LOBBY (or PLAY AGAIN)
continues from there. Winning skips straight to results; quitting
early (ESC while alive) still pays out at your current placement.
Config: `game.killcam` (1).

Spectate: dying while squadmates are still up spectates them
instead of ending your match — LMB/E cycle to the next teammate,
Q previous, C toggles first/third person, F detaches into a
free-cam (WASD + Space/Ctrl, Shift boost, mouse look; F or LMB
re-attaches). The camera auto-advances when the watched teammate
dies, squad bots regroup on a living teammate instead of your
body, and when the squad wipes or wins the killcam/recap/results
run with the squad's final placement (a squad win while you are
dead still pays #1). ESC leaves the match early. Config:
`game.spectate` (1).

Replay theater: at match end (win, squad wipe, death with nobody
left to spectate, or ESC out) the full-match recording is saved
as a `.nereplay` file in `game.replayDir` (`replays/`), pruned to
the newest `game.replayKeep` (20). Lobby > Theater lists them
(date, map, mode, placement/kills/duration); WATCH (or double-
click a row) reloads the replay's map and plays it back in the
scene with everyone posed from the recording and the zone wall
where it was: Space pause, Left/Right seek ±5 s, hold A/D or
click the HUD timeline to scrub (red ticks are deaths), Z/X
speed 0.25x–8x, C camera (first-person / third-person orbit /
free-cam), Q/E cycle the watched player through the whole
roster, N jump to the next death, ESC back to the Theater list.
Delete removes a replay from the library.

Airdrops: a plane flies over a random point inside the zone
(banner + red minimap marker), drops a crate under canopy, and it
lands burning red smoke with high-tier loot around it — SR-98 with
4x scope + suppressor, vest Lv3, helmet Lv3, frag x2, medkit,
.300 ammo, sometimes an extra attachment. First plane at `game.airdropFirst` (90 s), then
every `game.airdropInterval` (150 s), max 4 per match;
`game.airdrops 0` disables.

Squad: party of 4. Solo, bot squadmates fill the empty seats
(`game.squadBots` 3, formation `game.squadFormation`
wedge|line|column|diamond, `game.squadSpacing` 4.5) and follow in
formation, fight with a leash, obey pings and revive you; on LAN
your squad is the human players in your net squad (first 4 joiners
= squad 0, next 4 = squad 1, ...; no bot fill). Squad HUD (left):
slot colour, name, health/armor bars, distance, downed bleedout
bar, speaking indicator; nameplates over teammates, downed markers
clamped to the screen edge. At 0 health with a teammate up you go
downed (60 s bleedout, crawl) instead of dying: hold E beside a
downed teammate for an 8 s revive (moving breaks it), bots do the
same for you and each other; all-downed squad = wipe. Middle mouse
places a context ping (enemy/loot/vehicle/teammate-help/go) shown
in world, on the HUD and on the minimap; pinging your own mark
clears it, solo squadmates move to it. Hold V for squad voice
(push-to-talk, mic level meter under the squad panel): mu-law
16 kHz packets relay to squadmates only over the existing UDP
session and play through the Voice bus with a jitter buffer.
Capture is a stub until a mic backend lands — silent by default,
`voice.testTone 1` feeds a test tone so the meter/packets/playback
can be exercised end-to-end.

Vehicles + drop: procedural buggies spawn with the match (first
one parked beside spawn, rest spread over loot/spawn points;
small maps cap the count). F enters/exits, WASD drives, Space is
the handbrake (drift), chase camera with speed FOV, suspension
over terrain/props, wall-crash and run-over damage, auto flip
recovery; bots ignore the driver. On large maps (terrain island)
the match starts in a cargo plane on a path over the zone: F
jumps (forced at path end), W/S dive/flare in freefall, F deploys
the canopy early (auto-deploy low), mouse/A/D steer under canopy,
zone clock starts on landing. `game.drop 0` = ground spawn;
small .map arenas skip the drop automatically.

## Audio, settings, profile

All sound is procedural (`src/audio/synth.*`): gunshots per weapon,
reload, hitmarker, hurt, footsteps, UI click/hover, zone warning,
pickup — mixed positional (distance/pan/doppler/occlusion) through
buses (master/music/sfx/weapons/ui). Windows output is WASAPI
shared-mode float32; anywhere else (or no device) a silent fallback
keeps the game running. Log line `audio: backend wasapi|silent`.

Settings screen (lobby menu): mouse sensitivity, FOV, master/music/
effects/weapons/UI volume, graphics quality, fullscreen, VSync.
Graphics quality is a preset (Low/Medium/High/Ultra) over individual
rows — shadow quality (Off/512/1024/2048/4096 map + PCF), SSAO /
contact shadows (Off/Lite/High depth pass), bloom + intensity,
motion blur + strength (camera reprojection), resolution scale
(50–150% internal render size, post upscales) — editing any row
marks the preset Custom. Values persist in `config.cfg`
(`input.mouseSensitivity`, `game.fov`, `audio.*Volume`,
`render.quality`, `render.shadowQuality`, `render.ssao`,
`render.bloom*`, `render.motionBlur*`, `render.resolutionScale`,
`render.showFrameStats`, `window.fullscreen`, `render.vsync`) and
apply live, FOV and VSync included; only MSAA (from the preset)
waits for next launch since it sizes the swapchain. F11 fullscreen
stays in sync. **F4** toggles the frame-stats overlay anywhere
(FPS, frame ms, average, p95, 1% low, draw calls/triangles/culled,
render resolution + quality summary, frame-time graph).
Settings → **ACCESSIBILITY** opens language (en/ur/es/ar; lobby + HUD
strings, RTL layout mirroring — ur/ar render as connected script
through the SDF font renderer with Arabic shaping, `docs/FONTS.md`), colorblind mode (post correction
matrix + semantic HUD palette), sound-event subtitles, gamepad aim
assist, and a full key/pad remap screen; all persist in `config.cfg`
(`ui.language`, `a11y.*`, `bind.<action>`) and apply live. See
`docs/LOCALIZATION_ACCESSIBILITY.md`.

Profile (`profile.txt`, config `profile.path`): name, level, XP,
title, body/head/idle models, currencies, inventory and equipped
items. Loaded at startup (starter inventory seeded + saved on first
run), saved on equip, UI clicks, map exit and quit. Human-editable
text; unknown items are skipped with a log warning.

## LAN multiplayer + terrain island

Config `net.mode` = `off` (solo bots) | `host` | `join`,
`net.host`, `net.port` (27960), `net.name`, `net.maxPlayers` (16).

Host: `-set net.mode host` then PLAY — you run the authoritative
server (60 Hz sim, 20 Hz delta snapshots) and play as the local
player; friends on the LAN join with
`-set net.mode join -set net.host <host LAN IP> -set net.name <name>`
then PLAY (matchmaking waits for the real handshake). Remote
players render as mannequins with health bars; host shooting a
remote applies server damage; clients send input (3x redundancy),
interpolate remotes (100 ms), and snap-reconcile if prediction
drifts. ESC leaves and disconnects/stops the server.

Server browser + LAN discovery (`src/net/discovery.*`): lobby
**Servers** screen lists LAN games with server name, map,
players/max and ping, sorted best-first; click to select, JOIN
(or click again) to connect, Refresh to re-query, HOST GAME to
host without config edits. A host announces itself by UDP
broadcast on `net.discoveryPort` (27961) once in the match and
answers browser queries; browsers query every second and expire
servers that stop answering. Joiners still need the same
map/terrain settings as the host (the list shows the map name).
Modded hosts advertise their loaded mods (discovery count +
fingerprint, `[MOD MISMATCH]` tag in the browser); protocol v5
sends the full host mod list with per-mod SHA-256 checksums on
join and the joiner is warned about any missing/extra/edited/
reordered mods.
Config: `net.discovery` (1), `net.announce` (1, host announces),
`net.discoveryPort` (27961), `net.serverName` (empty =
"<net.name>'s game"). Windows Firewall may prompt on first host /
browser use - allow the game on private networks, or friends join
by IP with the `-set net.mode join` flow above.

Server validation / anti-cheat (`src/net/validation.*`, on by
default): the server is authoritative, so clients cannot send
positions; validation polices the input channel instead - input
sanity (non-finite/out-of-range axes and angles clamped,
contradictory buttons normalised), angle-snap cap, fire-rate
(fire-button edges vs the held weapon's RPM; rapid-fire macros
get shots stripped), input-tick rate (speedhack/tick flooding),
post-step speed/teleport checks (revert + score), per-client and
per-unknown-address packet rate limits (connect floods), and a
name filter (reserved names like ADMIN/SERVER and blocked words,
leet/separator evasions included, are rejected with a reason;
duplicates get " (2)"; chat blocked words are censored).
Violations score points that decay with clean play: warn at 40,
kick at `net.validationKickScore` (100). The host's local player
is exempt. Config: `net.validation` (1), `net.nameFilter` (1),
`net.chatFilter` (1), `net.maxPacketsPerSec` (240),
`net.maxInputPacketsPerSec` (120), `net.maxSpeed` (12 m/s),
`net.blockedWords` (comma list of extra blocked words). This is
sanity/rate validation, not a kernel anti-cheat: it does not
detect wallhacks or aimbots that stay inside human limits.

Terrain: `-set game.terrain 1` replaces the .map with a procedural
island (`game.terrainSize` 800 m): heightmap hills, water, scattered
trees/pines/rocks/bushes/grass with trunk/rock collision, land
spawns + loot points, zone centred on the landmass. Map presets
live in `src/game/biome.h` (shape + palette + prop profile per
biome): Vikendi snow (800 m, taller/ridged, snow ground + surface,
pine forest, dead snags, no cacti) and Miramar desert (1000 m,
dune ridging, sand ground + surface, cacti/deadwood/tumbleweed
bushes, no pines) next to temperate Erangel/Sanhok. Config:
`game.mapPreset erangel|miramar|sanhok|vikendi` (aliases
`snow`/`desert`) seeds the PLAY card and the startInMap/editor
island, `game.terrainBiome temperate|snow|desert` recolours the
legacy `game.terrain 1` island, and `game.terrainSeed` is seed-box
text (number, `0x` hex, or a word; empty = preset seed). Same
seed = same island on host and clients.

Towns (`src/game/buildings.*`, config `game.buildings`: -1 auto
town count scaled by map size, 0 off, N = N towns): named town
clusters on flat land spots (pads flattened into the heightfield),
houses in street rows — cottages (gable roof), flat-roof houses
with exterior stairs + balcony to the roof, two-storey houses
with interior stairs to the second floor (and a roof flight when
flat-roofed), warehouses. Walls are segmented around real
door/window openings (walk/shoot through, frames + sills, no
glass), with interior floors, partitions, furniture, compound
walls with gates, crates/barrels/sandbags, streets/plazas/paths.
Every visible segment has a matching collision brush. ~60% of
match loot spawns inside buildings (ground/upstairs/roof, spread
across towns); the minimap shows town rings + names and building
dots. Default 800 m island: 5 towns, ~27 buildings. Combine
terrain + LAN for BR on the island:
host `-set game.terrain 1 -set net.mode host`, joiners add
`-set game.terrain 1 -set net.mode join -set net.host <IP>`.

## Day/night, weather, editor

One environment clock (`src/game/environment.*`) runs in the
lobby showcase and the match: PLAY starts at the lobby time,
leaving the map hands the match clock back. Config
`game.timeOfDay` (start hour 0-24, default 10.5),
`game.dayLength` (seconds per full 24 h cycle, default 1200;
0 = frozen), `game.weather` (`clear` | `overcast` | `rain` |
`storm` | `fog`). Sun angle/colour, sky gradient, ambient and
fog all follow the clock - warm dawn, bright noon, orange dusk,
blue moonlight night - and towns/buildings light up after dark
(warm interior lights, street-light rings with glow, lit editor
windows). Weather dims the sun, greys the sky and collapses fog
visibility (fog weather = a few dozen metres); rain/storm add
wind-slanted rain particles around the camera, looping rain/wind
audio (volume follows intensity, quieter in the lobby), storm
lightning flashes + thunder, and wind that drifts the parachute
canopy (steer into it) and pushes simulated projectiles
(crosswind matters on long shots). F2 cycles weather and F3
jumps the clock +1 hour, in the lobby and in-map; the HUD shows
clock/weather/wind top-left. Try a night storm drop:
`-set game.terrain 1 -set game.timeOfDay 21.5 -set game.weather storm`.

Editor (`src/game/editor.*`): F1 toggles it in-map (in the lobby
F1 enters the map straight into the editor; ESC leaves the
editor before it leaves the map). Fly camera (WASD + mouse,
Space up, Ctrl down, Shift fast; the match pauses, the clock
keeps running), Tab cycles kind (prop/building/vehicle/loot),
Q/E cycles variant (crate/barrel/sandbags/tree/rock/wall/pine/
cactus/deadtree, cottage/house/warehouse/bunker, buggy,
ammo/health/armor/weapon), LMB places at the aim point
(ground-snapped, ghost preview), Shift+LMB brush-stamps while
flying (spaced by footprint), RMB/Delete deletes the nearest
placed object, Shift+Delete clears all, F picks (eyedropper:
copies kind/variant/yaw/scale of the nearest object), G
duplicates the selected/nearest object at the aim, R rotates
(Shift+R back), Z/X scales, B cycles grid snap
(0.5/1/2/5 m/off), N cycles angle snap (15/45/90/1 deg), and
Ctrl+Z / Ctrl+Y undo/redo every edit (place, brush, delete,
duplicate, clear, load). Placed props/buildings get real
collision (buildings are hollow with a door opening and lit
windows), vehicles/loot become real match entities. F5 saves
and F9 loads the layout file (`game.editorLayout`, default
`editor_layout.txt`, human-editable text incl. time/weather and,
on terrain, the biome + island seed — loading on a different
seed warns, since objects are world-space); a saved layout
auto-loads on match spawn (`game.editorAutoLoad 0` disables),
so edits are part of the next match.

## Customization, cosmetics, emotes, shop

Customize screen (lobby menu): outfit / helmet / legs / feet /
backpack / emote tabs over everything you own — click to wear it
and the showcase character updates live (procedural parts: cap /
MICH / spetsnaz / crown / hood, jacket / vest / long coat / neon
rig, field / medic / dragon-wing / neon backpacks, each in its own
colours with accent trim). Rarity colours (Common grey, Uncommon
green, Rare blue, Epic purple, Legendary orange, Mythic red) frame
every item cell in Inventory, Customize and Shop.

Shop screen: the rest of the catalog for BP (soft) or G-coin
(premium) — desert/arctic sets, crimson and violet coats, golden
crown, dragon wings, neon mythics, Sit and Victory Dance emotes.
Buying equips immediately (emotes preview on the showcase);
already-owned / can't-afford purchases spend nothing and say why.

Emotes: Wave (starter), Sit, Dance. Preview them in Customize or
with T in the lobby; in a match T plays the equipped emote in
third person (camera pulls back, gun hides, move/fire/jump
cancels; sit holds until you move). Bots wear deterministic
outfits from the same palettes and emote after kills and on patrol
pauses; remote players get seeded outfits until cosmetics
replicate over the net. Your lobby outfit is what your in-match
mannequin wears (emote view, buggy driver, parachute).

Character presets: 4 slots in Customize (Wear / Save / Clear) —
save the current outfit + emote, re-apply anytime. Presets, the
active preset, owned items, currencies and the equipped loadout
all persist in `profile.txt` (`preset=idx:0 name:Starter Head:...`
lines, human-editable like the rest).

## Ranked, seasons, missions, season pass

Progression (`src/lobby/progression.h`, pure rules + injected UTC
clock; lobby screens in the menu column, persisted in `profile.txt`):

- **Ranked**: turn Ranked on in PLAY (or on the Ranked screen).
  Placement (+45 win decaying to -25 last, top-10 always gains),
  kills (+4 each, capped) and damage move your points on the
  Bronze -> Silver -> Gold -> Platinum -> Diamond -> Crown -> Ace
  -> Conqueror ladder (1000 RP per league, divisions V..I,
  Conqueror at 7500). Quitting early costs extra RP. Training /
  Custom matches never count.
- **Seasons**: 60 days each from 2026-01-01 UTC. Rollover pays a
  season-end BP reward for your best league (500 Bronze ..
  20000 Conqueror), soft-resets points (about a league and a half),
  and resets the pass.
- **Missions**: daily (reset UTC midnight) + weekly (reset Monday)
  boards, one mission each for kills, damage, top-10 finishes,
  revives and loot picked up; targets rotate daily/weekly. Claim
  from the Missions screen for BP + season-pass XP. Match results
  feed progress automatically (loot counts every ground pickup).
- **Season pass**: 50 tiers at 100 pass XP (matches + missions).
  Free track for everyone; premium track unlocks for 600 G-coin
  per season and pays retroactively for tiers already reached.
  Milestone tiers grant catalog cosmetics (already-owned converts
  to BP); other tiers pay BP, premium also G-coin. Claim per tier
  or Claim All on the Season Pass screen.

The Results screen shows the ranked delta/promotion, pass XP and
missions completed; the player plate shows league + RP + season.
All of it (points, season, pass XP/claims, mission progress,
last-match dedupe) round-trips through `profile.txt`
(`ranked.*` / `season.*` / `pass.*` / `mission=` lines).

## Story campaign + co-op

Co-op campaign (`src/game/coop.h`): with `-set game.coop 1
-set net.mode host`, START MISSION hosts the mission for a LAN
party of up to 4 instead of solo. The host runs the shared
`CampaignRun`; joiners (`-set net.mode join -set net.host <IP>`)
spawn in mid-mission at the party's shared checkpoint (or next
to a living teammate past it) and get the shared objective HUD
from the host snapshot (mode-state channel, resent 1x/s). Objectives are shared - anyone reaching, collecting,
killing or holding interact counts (extra interact hands help
with diminishing returns), checkpoints are shared, and enemy
wave sizes/health/damage scale with party size. Lethal damage
downs you while a teammate is up; a teammate holding interact
revives you, bleeding out spectates until the next
checkpoint/objective, and a team wipe rolls everyone back to
the shared checkpoint (difficulty respawn limits apply to
wipes). `game.coopJoinInProgress 0` refuses late joiners.
Enemy bots are host-simulated and replicated to joiners
(protocol v7, below), alongside teammates, the
objective/checkpoint and party state.

Single-player mission chain (`src/game/campaign.h`, header-only;
lobby screen + profile persistence): six chapters across Erangel /
Miramar / Sanhok / Vikendi, each unlocking the next. Lobby >
**Campaign** is the mission-select screen: chapter list with
stars / best time / best score / locked state, briefing, objective
list (including the optional bonus objective), a difficulty picker
(Recruit / Regular / Hardened / Veteran - enemy health, damage,
accuracy, reaction, wave sizes and rewards all scale; Hardened
allows 5 checkpoint respawns, Veteran 3) and the exact reward
preview for the selected difficulty.

Objectives: reach, eliminate, collect, hold-interact (decays when
released), escort (the escortee only moves while you stay close,
ambush waves en route), defend a point against waves, survive
paced waves, and timed extraction; optional objectives run in
parallel for bonus BP. Checkpoints snapshot objective state -
dying respawns you at the last checkpoint with that objective
reset (kills/time/deaths keep counting). Escort/defend death,
objective timeout and running out of respawns fail the mission.

Rewards: first clear of each difficulty tier pays full
difficulty-scaled BP/XP/G-coin; first clear overall also grants a
cosmetic (already-owned converts to BP) and the finale grants the
"Last Light" title. Repeats at an already-claimed tier pay 25%
BP/XP. Score/stars/grade come from objectives, kills, accuracy,
par time and deaths. Progress (best difficulty/time/score,
completions, claimed tiers, selected difficulty) round-trips
through `profile.txt` (`campaign=` / `campaign.difficulty=` lines).

Host wiring (implemented): START MISSION fires
`Lobby::Events::onStartCampaignMission`; `lobby_app` loads the
mission's map island at its seed (solo, no zone/squad/drop/
airdrops/net) and `MapSession::StartCampaign` drives the
`game::CampaignRun` in-map - guard and wave/ambush bots with
difficulty-scaled health/damage/aim/reaction (elites tougher),
an escort entity (medic truck / signal officer) and defend point
that half the hostiles shoot at, collect items as tagged loot,
hold-E interact, objective HUD + world/minimap marker + banner,
and checkpoint respawn that resets leftover bots and the
objective's items with the snapshot. Mission completion (or
failure/abandon via ESC) returns to the Campaign screen:
completion pays through `Lobby::completeCampaignMission()`
(rewards + optional bonus, unlocks the next chapter, profile
saved), failure/abandon pays nothing and shows the reason.

## Performance pass

Spatial partitioning (`src/core/spatial_grid.h`): uniform XY hash
grid with overflow list for huge/degenerate bounds, stamp dedupe,
occupied-bounds clipping and query statistics. Wired into
`physics::World` — collision brushes (props/buildings/map) and
dynamic capsules (bots) are gridded lazily after mutation, so
raycasts, point tests and capsule movement only test nearby
candidates; `SetSpatialGridEnabled(false)` restores brute force
for before/after measurement, `GetSpatialStats()` reports cells /
overflow / candidates. Candidate ids are sorted, so results
(including tie-breaks) match brute force exactly.

LOD / culling / batching / memory (`src/scene/perf.h`, headless):
per-category distance LOD (terrain/prop/building/character) scaled
by item size with hysteresis and quality bias — terrain maps to
chunk `lodStep` 1/2/4/8, props/characters distance-cull,
buildings/terrain never vanish. `CullItems` (brute) and
`CullWithGrid` (only near-camera items tested) produce visible
items, `CullStats` (tested/visible, frustum vs distance culled,
LOD histogram, triangles and draw calls before/after) and draw
batches grouped by material/mesh/LOD, opaque front-to-back,
transparent back-to-front. `MemoryTracker` reports texture
(mip-chain/cubemap-aware) + mesh + other bytes, largest assets
first, with an optional budget.

Headless benchmarks run inside `test_core` (`TestPerformance`,
prints `[perf]` lines). Measured on this machine: 3000 raycasts
over 3969 brushes + 200 bots 87 ms brute -> 8.4 ms grid (avg 32
candidates/ray); cull+LOD+batch of 6000 items 0.85 ms / 6000
tested -> 0.24 ms / 2132 tested, triangles 4235K -> 1343K, draw
calls 4079 -> 79.

## Asset pipeline (cooker / .nepack / BC7 / model viewer)

`ne_cooker cook -o game.nepack <inputs...>` cooks `.map`, `.terrain`
(key=value params), `.pgm`/`.r32` heightfields, `.ff` fastfiles
(xmodel/xanim/material/image assets + a manifest), `.obj` models
and `.tga`/`.ppm`/`.iwi`/`.dds` textures into one deterministic,
CRC-checked binary pack (`.nepack`); `list`/`verify`/`info`/
`extract` inspect it. Textures compress in software to BC7
(mode 6, RGBA) or BC1 (punch-through alpha) with linear-light mip
chains — no DirectXTex needed, blocks upload verbatim to DX11.
`NewEngine --viewer <asset>` renders an orbit preview (stats,
wireframe/bones overlays, `--frames N` turntable to PPM/BMP) of a
model/map/terrain from source, pack or fastfile. Full details:
docs/ASSET_PIPELINE.md.

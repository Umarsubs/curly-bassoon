#pragma once

// PUBG-style lobby: character showcase, inventory, party and the PLAY
// flow (mode/map select -> ready -> matchmaking -> loading -> match).
// Owns state only; rendering consumes buildUi() + showcase() each frame.

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "../core/graphics_quality.h"
#include "../game/campaign.h"  // story campaign missions
#include "../game/modes.h"     // arcade modes (TDM/Dom/GG/Infection)
#include "../game/postmatch.h" // MatchResults / rewards
#include "../game/theater.h"   // replay library (Theater screen)
#include "../game/training.h" // custom match + training options
#include "../ui/expressions.h"
#include "../mods/mods.h" // data-only mods (Mods screen)
#include "../ui/ui.h"
#include "cosmetics.h"
#include "inventory.h"
#include "progression.h" // ranked/seasons/missions/pass

namespace engine::lobby {

enum class Screen {
    Showcase,     // home: character centre, menu column
    Inventory,
    Customize,    // character appearance: outfits/helmet/backpack/emotes
    Shop,         // spend bp/gcoin on cosmetics + emotes
    Party,        // squad management
    PlaySelect,   // mode / map / perspective picker
    Matchmaking,  // searching, cancel available
    Loading,      // match found, loading into the game
    Results,      // post-match: placement/stats/XP+BP/squad
    Missions,     // daily + weekly missions, claim rewards
    SeasonPass,   // pass tiers, free/premium rewards
    Ranked,       // league, points, season, ranked stats
    Settings,
    ServerBrowser, // LAN servers (net/discovery.h via host)
    Theater,       // saved match replays (game/theater.h)
    Mods,          // installed mods: enable/disable, load order
    Campaign,      // story missions: chain, difficulty, rewards
};

enum class PlayMode {
    Solo, Duo, Squad, Training, Custom,
    // Arcade modes (game/modes.h): respawns, score limits, no zone.
    TeamDeathmatch, Domination, GunGame, Infection,
    Horde, // endless waves + between-wave shop (game/horde.h)
};
enum class Perspective { ThirdPerson, FirstPerson };

inline const char* playModeName(PlayMode m) {
    switch (m) {
        case PlayMode::Solo: return "Solo";
        case PlayMode::Duo: return "Duo";
        case PlayMode::Squad: return "Squad";
        case PlayMode::Training: return "Training";
        case PlayMode::Custom: return "Custom";
        case PlayMode::TeamDeathmatch: return "Team Deathmatch";
        case PlayMode::Domination: return "Domination";
        case PlayMode::GunGame: return "Gun Game";
        case PlayMode::Infection: return "Infection";
        case PlayMode::Horde: return "Horde";
    }
    return "Solo";
}
// Short PLAY-button label + stable node id slug.
inline const char* playModeShortName(PlayMode m) {
    switch (m) {
        case PlayMode::TeamDeathmatch: return "TDM";
        case PlayMode::Domination: return "Domination";
        case PlayMode::GunGame: return "Gun Game";
        case PlayMode::Infection: return "Infection";
        case PlayMode::Horde: return "Horde";
        default: return playModeName(m);
    }
}
inline bool isArcadePlayMode(PlayMode m) {
    return m == PlayMode::TeamDeathmatch ||
           m == PlayMode::Domination || m == PlayMode::GunGame ||
           m == PlayMode::Infection;
}
inline ne::game::ModeKind playModeKind(PlayMode m) {
    switch (m) {
        case PlayMode::TeamDeathmatch:
            return ne::game::ModeKind::TeamDeathmatch;
        case PlayMode::Domination:
            return ne::game::ModeKind::Domination;
        case PlayMode::GunGame: return ne::game::ModeKind::GunGame;
        case PlayMode::Infection:
            return ne::game::ModeKind::Infection;
        case PlayMode::Horde:
            return ne::game::ModeKind::Horde;
        default: return ne::game::ModeKind::BattleRoyale;
    }
}
inline int playModePartySize(PlayMode m) {
    switch (m) {
        case PlayMode::Solo: return 1;
        case PlayMode::Duo: return 2;
        case PlayMode::Squad: return 4;
        default: return 4;
    }
}

struct MapInfo {
    std::string id;
    std::string name;
    std::string image;
    bool available = true;
    // Preview-card data (from game/biome.h MapPreset; host may
    // override the whole list with setMaps for authored maps).
    std::string description;
    ne::game::BiomeKind biome = ne::game::BiomeKind::Temperate;
    float sizeMeters = 800.0f;
    std::uint32_t seed = 1337; // the map's own terrain seed
    int towns = -1;            // -1 auto, 0 none
    int recommendedPlayers = 32;
    bool authored = false;     // .map file, no terrain seed
    std::string sourceMod;     // mod id when from a .mapdef, else ""
};

struct CharacterProfile {
    std::string name = "PLAYER";
    int level = 1;
    int xp = 0;
    int xpForNextLevel = 1000;
    std::string title;
    std::string bodyModel = "body_mp_usmc_assault";
    std::string headModel = "head_mp_usmc_tactical_mich";
    std::string idleAnim = "casual_stand_idle";
    float xpFraction() const {
        return xpForNextLevel <= 0 ? 0.0f
                                   : (float)xp / (float)xpForNextLevel;
    }
};

// What the 3D showcase should draw this frame.
struct ShowcaseState {
    std::string bodyModel;
    std::string headModel;
    std::vector<std::string> attachmentModels; // equipped cosmetics/weapon
    std::string idleAnim;
    CosmeticLook look;         // equipped outfit colours + part styles
    EmoteState emote;          // playing preview emote (None = idle)
    float yawDegrees = 0.0f;   // character facing; drag to rotate
    float spinDegreesPerSecond = 0.0f;
    float cameraDistance = 190.0f;
    float cameraHeight = 12.0f;
    float cameraFovDegrees = 42.0f;
    bool dragging = false;
};

// One row of the LAN server browser. Plain data: the host owns
// net::ServerBrowser and pushes entries in (setServerEntries);
// joining/hosting/refreshing go back out through Events.
struct ServerBrowserEntry {
    std::string name;
    std::string map;
    std::string mode;
    std::string host; // dotted quad to connect to
    int port = 27960; // game port
    int players = 0;
    int maxPlayers = 16;
    int pingMs = -1; // -1 = unknown yet
    bool compatible = true; // protocol version matches ours
    bool password = false;
    int modCount = -1;       // host loaded mods (-1 unknown)
    std::string modChecksum; // host mod fingerprint (discovery)
    bool modMismatch = false; // fingerprint != our loaded mods
    bool full() const { return maxPlayers > 0 && players >= maxPlayers; }
    bool joinable() const {
        return compatible && !full() && !password && !host.empty();
    }
    std::string addressText() const {
        return host + ":" + std::to_string(port);
    }
};

struct PartyMember {
    std::uint64_t playerId = 0;
    std::string name;
    int level = 1;
    bool isLeader = false;
    bool isLocal = false;
    bool ready = false;
    bool connected = true;
    std::string bodyModel;
    std::string headModel;
};

struct Party {
    std::vector<PartyMember> members;
    bool fillSquad = true; // matchmake strangers into empty seats

    PartyMember* local() {
        for (auto& m : members)
            if (m.isLocal) return &m;
        return nullptr;
    }
    const PartyMember* leader() const {
        for (auto& m : members)
            if (m.isLeader) return &m;
        return nullptr;
    }
    bool allReady() const {
        if (members.empty()) return false;
        for (auto& m : members)
            if (m.connected && !m.ready) return false;
        return true;
    }
    int readyCount() const {
        int n = 0;
        for (auto& m : members)
            if (m.ready) ++n;
        return n;
    }
};

// User settings shown on the Settings screen. The host owns
// persistence (app/settings.h <-> Config) and live application
// (audio volumes, FOV, sensitivity, fullscreen); the lobby only
// holds the values and reports changes via Events::onSettingsChanged.
struct LobbySettings {
    float mouseSensitivity = 0.11f; // degrees per raw count
    bool invertX = false;
    bool invertY = false;
    float fov = 75.0f;
    float masterVolume = 0.9f;
    float musicVolume = 0.7f;
    float sfxVolume = 0.9f;
    float weaponsVolume = 1.0f;
    float uiVolume = 0.8f;
    bool fullscreen = false;
    bool vsync = true;
    int quality = 2; // preset 0 Low..3 Ultra, 4 Custom (mirrors below)
    // Shadow quality / SSAO / bloom / motion blur / resolution
    // scale / F4 overlay. Host applies these live (renderer +
    // FOV); only MSAA waits for next launch.
    ne::GraphicsQuality graphics;

    void applyQualityPreset(int preset) {
        graphics.ApplyPreset(preset);
        quality = graphics.preset;
    }
    void markGraphicsCustom() {
        graphics.MarkCustom();
        quality = graphics.preset;
    }
};

inline const char* qualityName(int quality) {
    return ne::GraphicsPresetName(quality);
}

struct PlaySelection {
    PlayMode mode = PlayMode::Squad;
    Perspective perspective = Perspective::ThirdPerson;
    std::string mapId = "erangel";
    // Custom terrain seed (PLAY seed box): 0 = the map preset's
    // own seed. seedText is what the player typed (a number or
    // a word - words hash deterministically, game/biome.h), so
    // the box round-trips "snowy" instead of showing the hash.
    std::uint32_t terrainSeed = 0;
    std::string seedText;
    bool ranked = false;
    // Custom mode: bot count/skill, zone speed, loot density,
    // map/terrain, time/weather (game/training.h). Edited by the
    // PLAY-select steppers, applied by the host at match start.
    ne::game::CustomMatchOptions custom;
    // Training mode: aim-trainer drill + target count. Damage
    // numbers are shared: custom.damageNumbers mirrors
    // training.damageNumbers (one toggle in either panel).
    ne::game::TrainingOptions training;
    // Arcade modes: score/time limits + roster size, edited by
    // the PLAY-select steppers, applied by the host at match
    // start. Reset to the mode defaults when the mode changes.
    ne::game::ModeConfig arcade;
    void clampOptions() {
        custom.ClampAll();
        training.ClampAll();
        arcade.ClampAll();
    }
};

// Matchmaking lifecycle, driven by update() + host callbacks.
enum class QueueState { Idle, Searching, Found, Loading, Failed };

struct Matchmaking {
    QueueState state = QueueState::Idle;
    double searchSeconds = 0.0;
    double estimatedSeconds = 20.0;
    int playersInQueue = 0;
    std::string statusText;
    std::string failureReason;
};

class Lobby {
public:
    // Host hooks: the engine/game layer reacts to these.
    struct Events {
        std::function<void(const PlaySelection&)> onStartMatchmaking;
        std::function<void()> onCancelMatchmaking;
        std::function<void(const PlaySelection&)> onMatchReady; // load the map
        std::function<void()> onQuit;
        std::function<void(Screen)> onScreenChanged;
        std::function<void(std::uint64_t uid)> onEquipChanged;
        std::function<void(const LobbySettings&)> onSettingsChanged;
        // Profile/currency changed outside equip (match rewards):
        // host persists the profile.
        std::function<void()> onProfileChanged;
        // LAN server browser: host runs discovery, pushes entries
        // back via setServerEntries, and joins/hosts on request.
        std::function<void()> onRefreshServers;
        std::function<void(const ServerBrowserEntry&)> onJoinServer;
        std::function<void()> onHostServer;
        // Theater: WATCH on a saved replay; host loads the file
        // and enters the map scene in theater playback mode.
        std::function<void(const ne::game::ReplayLibraryEntry&)>
            onPlayReplay;
        // Mods rescanned/toggled/reordered and content re-applied
        // (maps + cosmetics here; host mirrors weapon overrides +
        // authored/terrain map lookup and persists the profile).
        std::function<void(const ne::mods::ModManager&)> onModsChanged;
        // Campaign START: host loads def.mapId/seed and drives a
        // game::CampaignRun; on completion it calls back into
        // completeCampaignMission() to pay rewards + unlock next.
        std::function<void(const ne::game::MissionDef&,
                           ne::game::Difficulty)>
            onStartCampaignMission;
    };

    Lobby(ItemCatalog& catalog, Events events = {});

    // ---- State ---------------------------------------------------------
    Screen screen() const { return screen_; }
    void show(Screen screen);
    void back(); // ESC: one level up; no-op on the showcase home screen

    CharacterProfile& profile() { return profile_; }
    const CharacterProfile& profile() const { return profile_; }
    Inventory& inventory() { return inventory_; }
    const Inventory& inventory() const { return inventory_; }
    Party& party() { return party_; }
    const Party& party() const { return party_; }
    const ShowcaseState& showcase() const { return showcase_; }
    const PlaySelection& selection() const { return selection_; }
    const Matchmaking& matchmaking() const { return matchmaking_; }
    const LobbySettings& settings() const { return settings_; }
    // Host seeds settings from Config at startup (no event fired).
    void setSettings(const LobbySettings& settings) {
        settings_ = settings;
        clampSettings();
        uiDirty_ = true;
    }
    const std::vector<MapInfo>& maps() const { return maps_; }
    void setMaps(std::vector<MapInfo> maps);
    const MapInfo* selectedMap() const;
    const MapInfo* findMap(const std::string& mapId) const;
    // Measured preview stats for a map card (low-res heightfield
    // build, cached per map+seed). The selected map previews
    // with the custom seed applied; other cards show their own
    // preset seed. Unknown id = empty stats.
    ne::game::MapPreviewStats mapPreview(const std::string& mapId) const;
    ne::game::MapPreviewStats selectedMapPreview() const {
        return mapPreview(selection_.mapId);
    }
    // Seed the selected map will actually build with.
    std::uint32_t effectiveTerrainSeed() const;

    // ---- LAN server browser ---------------------------------------
    // Host pushes the discovered list + status line; selection is
    // kept by address across refreshes when possible.
    void setServerEntries(std::vector<ServerBrowserEntry> entries,
                          std::string status);
    const std::vector<ServerBrowserEntry>& serverEntries() const {
        return serverEntries_;
    }
    const std::string& serverBrowserStatus() const {
        return serverBrowserStatus_;
    }
    int selectedServerIndex() const { return selectedServer_; }
    const ServerBrowserEntry* selectedServer() const;
    void selectServer(int index);
    // Refresh / Join / Host buttons. Join fires onJoinServer only
    // for a joinable selection; all return false when not wired /
    // nothing valid selected.
    bool refreshServers();
    bool joinSelectedServer();
    bool hostServer();

    // ---- Replay theater -------------------------------------------
    // Host sets the library folder (config game.replayDir) once;
    // the lobby lists it (newest first) whenever the Theater
    // screen opens or refreshReplays() is called (e.g. after a
    // match saved a new replay). Selection is kept by path.
    void setReplayDir(std::string dir) {
        replayDir_ = std::move(dir);
        refreshReplays();
    }
    const std::string& replayDir() const { return replayDir_; }
    void refreshReplays();
    const std::vector<ne::game::ReplayLibraryEntry>& replays() const {
        return replays_;
    }
    const std::string& theaterStatus() const { return theaterStatus_; }
    int selectedReplayIndex() const { return selectedReplay_; }
    const ne::game::ReplayLibraryEntry* selectedReplay() const;
    void selectReplay(int index);
    // WATCH button: fires onPlayReplay for the selection.
    bool playSelectedReplay();
    // DELETE button: removes the file and refreshes the list.
    bool deleteSelectedReplay();

    // ---- Mods ---------------------------------------------------------
    // Host sets the mods folder once (config mods.dir); the lobby
    // scans it, applies content (mod maps join the PLAY cards,
    // mod cosmetics join the catalog and are granted free, mod
    // weapons register for the host via mods().content()) and
    // owns the Mods screen. Toggling/reordering re-applies
    // immediately and persists via mods/mods_state.txt.
    void setModsDir(std::string dir) {
        modsDir_ = std::move(dir);
        refreshMods();
    }
    const std::string& modsDir() const { return modsDir_; }
    void refreshMods(); // rescan disk + re-apply + host event
    // Re-apply already-scanned content (host calls after profile
    // load so granted mod cosmetics survive the inventory swap).
    void applyMods();
    const ne::mods::ModManager& mods() const { return mods_; }
    int selectedModIndex() const { return selectedMod_; }
    const ne::mods::ModInfo* selectedMod() const;
    void selectMod(int index);
    bool toggleSelectedMod();
    bool moveSelectedMod(int dir); // -1 earlier, +1 later (wins)
    // Workshop-style packaging (mods/mod_package.h): export the
    // selected mod to <modsDir>/<id>-<version>.nemod to share;
    // import installs every *.nemod dropped in the mods folder
    // (overwriting same-id installs = update), then rescans.
    // Both report through modsPackageStatus() for the screen.
    bool exportSelectedMod();
    int importModPackages(); // packages installed (0 = none/failed)
    const std::string& modsPackageStatus() const {
        return modsPackageStatus_;
    }

    // ---- PLAY flow -----------------------------------------------------
    void setMode(PlayMode mode);
    void setPerspective(Perspective p) { selection_.perspective = p; }
    bool setMap(const std::string& mapId); // false if unknown/unavailable
    void setRanked(bool ranked) { selection_.ranked = ranked; }
    // Host seeds custom/training defaults from Config at startup
    // (bot skill, damage numbers, drill); clamped, no event.
    void setPlayOptions(ne::game::CustomMatchOptions custom,
                        ne::game::TrainingOptions training) {
        selection_.custom = custom;
        selection_.training = training;
        selection_.terrainSeed = custom.terrainSeed;
        selection_.seedText =
            ne::game::FormatTerrainSeed(custom.terrainSeed);
        selection_.clampOptions();
        uiDirty_ = true;
    }
    // PLAY-select steppers (dir -1/+1; cycles wrap). Each marks
    // the UI dirty so the value labels rebuild.
    void stepCustomBotCount(int dir);
    void cycleCustomBotSkill();
    void stepCustomZoneSpeed(int dir);
    void stepCustomLootDensity(int dir);
    void cycleCustomMapTerrain();
    // ---- custom terrain seed (PLAY seed box) -------------------
    // Type a number, 0x hex, or any word ("snowy"); empty /
    // "default" clears back to the map preset seed. Returns
    // false + seedMessage() on unusable text (selection kept).
    bool setTerrainSeedText(const std::string& text);
    void clearTerrainSeed();
    void stepTerrainSeed(int dir); // effective seed +/- 1
    void randomizeTerrainSeed();   // deterministic shuffle chain
    const std::string& seedMessage() const { return seedMessage_; }
    // Keyboard entry: host forwards text input while editing
    // (click the seed box to start, Enter applies, ESC cancels).
    bool seedEditing() const { return seedEditing_; }
    const std::string& seedEditText() const { return seedEditText_; }
    void beginSeedEdit();
    bool commitSeedEdit();
    void cancelSeedEdit();
    void seedEditInput(char c); // printable ASCII, capped
    void seedEditBackspace();
    void stepCustomTimeOfDay(int dir);
    void cycleCustomWeather();
    void cycleTrainingDrill();
    void stepTrainingTargetCount(int dir);
    void toggleDamageNumbers();
    // Arcade PLAY-select steppers (score limit, time limit,
    // team/roster size). No-ops outside the arcade modes.
    void stepArcadeScoreLimit(int dir);
    void stepArcadeTimeLimit(int dir);
    void stepArcadePlayers(int dir);

    // PLAY button: solo/training queue immediately; party modes need the
    // local player ready (leader starts, members ready up).
    bool pressPlay();
    void setReady(bool ready);
    void cancelMatchmaking();
    // Host/net layer reports progress here.
    void matchmakingProgress(int playersInQueue, double estimatedSeconds);
    void matchFound();
    void matchmakingFailed(std::string reason);
    // Match over / ESC out of the map: back to showcase, queue idle.
    void returnToLobby();
    // Post-match results: store the card, apply XP/BP rewards to
    // the profile + currency exactly once per matchId (level-ups
    // included), sync the party plate, and show Screen::Results.
    // Returns true when rewards were paid by this call. Invalid
    // results just return to the showcase. BACK TO LOBBY / ESC
    // (back()) leaves Results for the showcase.
    bool showResults(ne::game::MatchResults results);
    const ne::game::MatchResults& lastResults() const {
        return lastResults_;
    }
    bool canPlay() const;

    // ---- Inventory / customize ----------------------------------------
    Slot inventorySlot() const { return inventorySlot_; }
    void setInventorySlot(Slot slot) { inventorySlot_ = slot; uiDirty_ = true; }
    bool equip(std::uint64_t uid);
    void unequipSlot(Slot slot);
    void refreshShowcaseModels();
    // Resolved outfit for the showcase / in-match mannequin.
    CosmeticLook look() const { return resolveLook(inventory_); }
    EmoteKind equippedEmoteKind() const { return equippedEmote(inventory_); }

    // ---- Emotes (showcase preview; in-match uses the same state) -----
    const EmoteState& emote() const { return emote_; }
    // Preview an emote on the showcase. Only owned emotes play
    // (buy/equip in Customize or Shop first); false = not owned.
    bool playEmote(EmoteKind kind);
    bool playEquippedEmote() { return playEmote(equippedEmoteKind()); }
    void stopEmote();

    // ---- Shop ----------------------------------------------------------
    // Buy + equip; result text lands in shopMessage() for the UI.
    // Fires onEquipChanged on success so the host saves the profile.
    BuyResult buy(const std::string& defId);
    const std::string& shopMessage() const { return shopMessage_; }

    // ---- Character presets (saved to profile) --------------------------
    const std::vector<CharacterPreset>& presets() const { return presets_; }
    int activePreset() const { return activePreset_; }
    // Snapshot the current loadout into preset slot 0..kPresetSlots-1.
    bool savePreset(int index, const std::string& name = "");
    // Wear a preset: equips every owned item it names, unequips
    // cosmetic slots it does not. False = empty/invalid slot.
    bool applyPreset(int index);
    bool clearPreset(int index);
    // Profile load: replace presets wholesale (clamped to slots).
    void setPresets(std::vector<CharacterPreset> presets, int active = -1);

    // ---- Progression: ranked / seasons / missions / pass --------------
    // State lives in progression.h; the lobby applies grants to the
    // inventory and persists via onProfileChanged. Time is injected
    // (unix seconds UTC): the host calls refreshProgression() at
    // startup and setClock() pins it (tests); unpinned, update()
    // re-checks the wall clock periodically so midnight/season
    // rollovers land while the lobby is open. A season rollover
    // pays its BP reward immediately and reports it in
    // progressionMessage().
    const ProgressionState& progression() const { return progression_; }
    // Profile load: replace wholesale, then refresh against the
    // current clock (expired boards / a finished season roll over).
    void setProgression(ProgressionState progression);
    RefreshResult refreshProgression(std::int64_t now);
    RefreshResult refreshProgressionNow() {
        return refreshProgression(clockNow());
    }
    void setClock(std::int64_t now); // pin + refresh
    std::int64_t clockNow() const;
    const ProgressionUpdate& lastProgressionUpdate() const {
        return lastProgressionUpdate_;
    }
    const std::string& progressionMessage() const {
        return progressionMessage_;
    }
    // Claim buttons (Missions / Season Pass screens). False = not
    // claimable / cannot afford; progressionMessage() says why.
    bool claimMission(const std::string& missionId);
    bool claimPassTier(int tier, bool premiumTrack);
    bool buySeasonPass(); // premium track for kPassPremiumPriceGcoin

    // ---- Story campaign (game/campaign.h) ------------------------------
    // Mission chain + difficulty + rewards; progress persists in
    // profile.txt (campaign= lines). START fires
    // onStartCampaignMission for the host to load the map and run
    // the mission; the host reports the finished run back through
    // completeCampaignMission(), which pays BP/XP/G-coin/item/
    // title exactly per ComputeReward, records best time/score,
    // unlocks the next mission and shows the Campaign screen.
    const ne::game::CampaignProgress& campaign() const {
        return campaign_;
    }
    // Profile load: replace wholesale (sanitized, selection kept
    // on the continue mission).
    void setCampaign(ne::game::CampaignProgress campaign);
    int selectedCampaignMission() const { return selectedCampaign_; }
    const ne::game::MissionDef* selectedCampaignDef() const;
    void selectCampaignMission(int index);
    void cycleCampaignDifficulty();
    // False (campaignMessage says why) when the selection is
    // locked or no host handler is wired.
    bool startSelectedCampaignMission();
    // Pay + record a completed run. Returns the grant (bp==0 and
    // no message change for an unknown mission id). Item already
    // owned / unknown converts to BP, like pass rewards.
    ne::game::RewardGrant completeCampaignMission(
        const std::string& missionId, ne::game::Difficulty difficulty,
        const ne::game::MissionStats& stats, int optionalBonusBp = 0);
    const std::string& campaignMessage() const { return campaignMessage_; }
    // Host reports a failed/abandoned/unloadable mission: show
    // the reason on the Campaign screen, no rewards paid.
    void campaignMissionFailed(const std::string& message);

    // ---- Per-frame -----------------------------------------------------
    void update(double dtSeconds);
    void dragShowcase(float deltaYawDegrees); // mouse drag on character
    void setShowcaseSpin(float degreesPerSecond) {
        showcase_.spinDegreesPerSecond = degreesPerSecond;
    }

    // Retained UI tree for the current screen; rebuilds when state that
    // affects layout changes. Caller layouts + draws it.
    ui::Node::Ptr buildUi();

    // Expression context wired to lobby state (getFPS etc. filled by host).
    ui::ExpressionContext expressionContext(double fps, double ping) const;

private:
    ItemCatalog& catalog_;
    Events events_;
    Screen screen_ = Screen::Showcase;
    CharacterProfile profile_;
    Inventory inventory_;
    Party party_;
    ShowcaseState showcase_;
    PlaySelection selection_;
    Matchmaking matchmaking_;
    LobbySettings settings_;
    std::vector<MapInfo> maps_;
    mutable std::map<std::string, ne::game::MapPreviewStats>
        mapPreviewCache_;
    bool seedEditing_ = false;
    std::string seedEditText_;
    std::string seedMessage_;
    Slot inventorySlot_ = Slot::Head;
    EmoteState emote_;
    std::string shopMessage_;
    std::vector<ServerBrowserEntry> serverEntries_;
    std::string serverBrowserStatus_ = "Press Refresh to search the LAN";
    int selectedServer_ = -1;
    std::string replayDir_;
    std::vector<ne::game::ReplayLibraryEntry> replays_;
    std::string theaterStatus_ = "No replays yet";
    int selectedReplay_ = -1;
    ne::mods::ModManager mods_;
    std::string modsDir_;
    int selectedMod_ = -1;
    std::string modsPackageStatus_;
    std::vector<MapInfo> baseMaps_; // maps_ without mod maps
    // Cosmetic defs currently injected into the catalog, plus
    // base defs they replaced (restored when the mod turns off).
    std::vector<std::string> appliedCosmeticIds_;
    std::map<std::string, ItemDef> replacedCatalogDefs_;
    ne::game::MatchResults lastResults_;
    std::uint64_t lastRewardedMatchId_ = 0;
    std::vector<CharacterPreset> presets_ =
        std::vector<CharacterPreset>(kPresetSlots);
    ProgressionState progression_;
    ne::game::CampaignProgress campaign_;
    int selectedCampaign_ = 0;
    std::string campaignMessage_;
    ProgressionUpdate lastProgressionUpdate_;
    std::string progressionMessage_;
    std::int64_t clock_ = 0;      // pinned clock (setClock), 0 = wall
    double clockCheckElapsed_ = 0.0;
    int activePreset_ = -1;
    double queueElapsed_ = 0.0;
    bool uiDirty_ = true;
    ui::Node::Ptr uiRoot_;
    Screen uiBuiltScreen_ = Screen::Showcase;
    bool uiBuiltValid_ = false;

    void setScreen(Screen screen);
    // chrome=false: backdrop+showcase only, no menu column/plate/
    // logo/top-bar. Sub-screens use it so exactly one screen's
    // controls are drawn (no stacked menus).
    ui::Node::Ptr buildShowcaseUi(bool chrome = true);
    ui::Node::Ptr buildInventoryUi();
    ui::Node::Ptr buildCustomizeUi();
    ui::Node::Ptr buildShopUi();
    ui::Node::Ptr buildPartyUi();
    ui::Node::Ptr buildPlaySelectUi();
    ui::Node::Ptr buildMatchmakingUi();
    ui::Node::Ptr buildSettingsUi();
    ui::Node::Ptr buildResultsUi();
    ui::Node::Ptr buildMissionsUi();
    ui::Node::Ptr buildSeasonPassUi();
    ui::Node::Ptr buildRankedUi();
    ui::Node::Ptr buildServerBrowserUi();
    ui::Node::Ptr buildTheaterUi();
    ui::Node::Ptr buildModsUi();
    ui::Node::Ptr buildCampaignUi();
    // Grant a pass/mission reward; item already owned or unknown
    // converts to BP so a claim is never wasted. Returns the text
    // shown to the player.
    std::string grantPassReward(const PassReward& reward);
    ui::Node::Ptr buildSimpleUi(const std::string& title);
    void clampSettings();
    void settingsChanged(); // clamp + dirty + host event
    ui::Node::Ptr menuColumn();
    ui::Node::Ptr playerPlate();
};

} // namespace engine::lobby

// lobby.cpp - PUBG-style lobby state machine + retained UI construction.
#include "lobby.h"

#include "../game/terrain.h" // measured map previews
#include "../mods/mod_package.h" // .nemod export/import

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <utility>

namespace engine::lobby {
namespace {

using namespace ui;

Color accent() { return Color::hex(0xf2a007); }        // PUBG orange
Color panelColor() { return Color::hex(0x14171c, 0.88f); }
Color panelLight() { return Color::hex(0x232830, 0.92f); }

std::string formatCount(int n) {
    if (n < 1000) return std::to_string(n);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1fk", n / 1000.0);
    return buf;
}

std::string formatClock(double seconds) {
    int total = std::max(0, (int)seconds);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%d:%02d", total / 60, total % 60);
    return buf;
}

std::string formatDuration(std::int64_t seconds) {
    if (seconds < 0) seconds = 0;
    std::int64_t days = seconds / 86400;
    std::int64_t hours = (seconds % 86400) / 3600;
    std::int64_t mins = (seconds % 3600) / 60;
    char buf[48];
    if (days > 0)
        std::snprintf(buf, sizeof(buf), "%lldd %lldh", (long long)days,
                      (long long)hours);
    else if (hours > 0)
        std::snprintf(buf, sizeof(buf), "%lldh %lldm", (long long)hours,
                      (long long)mins);
    else
        std::snprintf(buf, sizeof(buf), "%lldm", (long long)mins);
    return buf;
}

// Thin progress bar (back + accent fill), like the XP bar.
Node::Ptr progressBar(const std::string& id, float fraction, float width,
                      Color fill) {
    auto back = panel(id + "_back", Color::hex(0x2b2f36), 2.0f);
    back->size = {width, 8};
    auto bar = panel(id + "_fill", fill, 2.0f);
    bar->size = {width * std::clamp(fraction, 0.0f, 1.0f), 8};
    back->add(bar);
    return back;
}

Node::Ptr bigButton(const std::string& id, const std::string& text,
                    Node::Callback onClick, bool primary = false) {
    auto n = button(id, text, std::move(onClick));
    n->size = {240, 44};
    // Shrink font so long labels (Season Pass Lv.x, Inventory
    // (n new), Missions (n to claim)) fit inside the button:
    // ~0.55*fontSize per glyph, 16px padding each side.
    const float fit = text.empty() ? 22.0f
        : 208.0f / (float(text.size()) * 0.55f);
    n->style.fontSize = std::clamp(fit, 14.0f, 22.0f);
    if (primary) {
        n->style.background = accent();
        n->style.hoverBackground = Color::hex(0xffb52e);
        n->style.pressedBackground = Color::hex(0xc97f04);
        n->style.textColor = Color::hex(0x141414);
    }
    return n;
}

} // namespace

Lobby::Lobby(ItemCatalog& catalog, Events events)
    : catalog_(catalog), events_(std::move(events)),
      inventory_(catalog) {
    // Map cards come from the biome catalog: Erangel (temperate),
    // Miramar (desert), Sanhok (small jungle), Vikendi (snow),
    // Training (authored range). All available - each builds a
    // real island from its preset + the PLAY seed box.
    for (const ne::game::MapPreset& preset :
         ne::game::MapPresets()) {
        MapInfo info;
        info.id = preset.id;
        info.name = preset.name;
        info.image = preset.image;
        info.available = true;
        info.description = preset.description;
        info.biome = preset.biome;
        info.sizeMeters = preset.sizeMeters;
        info.seed = preset.seed;
        info.towns = ne::game::EstimateTownCount(preset);
        info.recommendedPlayers = preset.recommendedPlayers;
        info.authored = preset.authored;
        maps_.push_back(std::move(info));
    }
    PartyMember local;
    local.playerId = 1;
    local.name = profile_.name;
    local.level = profile_.level;
    local.isLeader = true;
    local.isLocal = true;
    local.ready = true;
    local.bodyModel = profile_.bodyModel;
    local.headModel = profile_.headModel;
    party_.members.push_back(std::move(local));
    baseMaps_ = maps_; // mod maps compose on top (applyMods)
    refreshShowcaseModels();
}

// ---- Screens -----------------------------------------------------------

void Lobby::setScreen(Screen screen) {
    // Boards/badges must be current when a screen opens (midnight
    // or season rollover while the lobby sat open). Idempotent.
    refreshProgression(clockNow());
    if (screen_ == screen) return;
    screen_ = screen;
    uiDirty_ = true;
    if (events_.onScreenChanged) events_.onScreenChanged(screen);
}

void Lobby::show(Screen screen) { setScreen(screen); }

void Lobby::back() {
    switch (screen_) {
        case Screen::Showcase:
            break; // home: ESC does nothing, never falls into gameplay
        case Screen::Matchmaking:
            cancelMatchmaking();
            break;
        case Screen::Loading:
            break; // committed to the match
        default:
            setScreen(Screen::Showcase);
            break;
    }
}

// ---- PLAY flow ---------------------------------------------------------

void Lobby::setMode(PlayMode mode) {
    if (mode != selection_.mode && isArcadePlayMode(mode))
        selection_.arcade =
            ne::game::DefaultModeConfig(playModeKind(mode));
    selection_.mode = mode;
    if (mode == PlayMode::Training) selection_.mapId = "training";
    if (isArcadePlayMode(mode)) selection_.ranked = false;
    uiDirty_ = true;
}

void Lobby::stepArcadeScoreLimit(int dir) {
    if (!isArcadePlayMode(selection_.mode)) return;
    const int step =
        selection_.mode == PlayMode::Domination ? 25 : 10;
    selection_.arcade.scoreLimit = std::clamp(
        selection_.arcade.scoreLimit + (dir >= 0 ? step : -step),
        step, 1000);
    uiDirty_ = true;
}
void Lobby::stepArcadeTimeLimit(int dir) {
    if (!isArcadePlayMode(selection_.mode)) return;
    selection_.arcade.timeLimitSec = std::clamp(
        selection_.arcade.timeLimitSec + (dir >= 0 ? 60.0f : -60.0f),
        60.0f, 3600.0f);
    uiDirty_ = true;
}
void Lobby::stepArcadePlayers(int dir) {
    if (!isArcadePlayMode(selection_.mode)) return;
    const int d = dir >= 0 ? 1 : -1;
    auto& arcade = selection_.arcade;
    switch (selection_.mode) {
        case PlayMode::TeamDeathmatch:
        case PlayMode::Domination:
            arcade.teamSize = std::clamp(arcade.teamSize + d, 2, 10);
            break;
        case PlayMode::GunGame:
            arcade.freeForAllPlayers =
                std::clamp(arcade.freeForAllPlayers + d, 2, 16);
            break;
        case PlayMode::Infection:
            arcade.infectionPlayers =
                std::clamp(arcade.infectionPlayers + d, 3, 20);
            break;
        default:
            break;
    }
    uiDirty_ = true;
}

bool Lobby::setMap(const std::string& mapId) {
    for (auto& map : maps_) {
        if (map.id == mapId && map.available) {
            selection_.mapId = mapId;
            // Keep the Custom terrain cycle in the same family:
            // Vikendi -> Snow Island, Miramar -> Desert Island.
            selection_.custom.mapTerrain =
                ne::game::MapTerrainKindForMapId(mapId);
            seedEditing_ = false;
            uiDirty_ = true;
            return true;
        }
    }
    return false;
}

void Lobby::setMaps(std::vector<MapInfo> maps) {
    baseMaps_ = maps; // host-authored base; mod maps re-compose
    maps_ = std::move(maps);
    mapPreviewCache_.clear();
    if (!findMap(selection_.mapId)) {
        for (const MapInfo& map : maps_)
            if (map.available) {
                selection_.mapId = map.id;
                break;
            }
    }
    uiDirty_ = true;
}
const MapInfo* Lobby::findMap(const std::string& mapId) const {
    for (const MapInfo& map : maps_)
        if (map.id == mapId) return &map;
    return nullptr;
}
const MapInfo* Lobby::selectedMap() const {
    return findMap(selection_.mapId);
}
std::uint32_t Lobby::effectiveTerrainSeed() const {
    if (selection_.terrainSeed) return selection_.terrainSeed;
    const MapInfo* map = selectedMap();
    return map ? map->seed : 1337;
}
ne::game::MapPreviewStats Lobby::mapPreview(
    const std::string& mapId) const {
    const ne::game::MapPreset* preset =
        ne::game::FindMapPreset(mapId);
    // Mod terrain maps preview from their card data.
    ne::game::MapPreset modPreset;
    if (!preset) {
        const MapInfo* info = findMap(mapId);
        if (!info || info->authored)
            return ne::game::MapPreviewStats{};
        modPreset.id = info->id.c_str();
        modPreset.name = info->name.c_str();
        modPreset.biome = info->biome;
        modPreset.seed = info->seed;
        modPreset.sizeMeters = info->sizeMeters;
        modPreset.buildingTowns = info->towns;
        modPreset.recommendedPlayers = info->recommendedPlayers;
        preset = &modPreset;
    }
    const std::uint32_t seedOverride =
        mapId == selection_.mapId ? selection_.terrainSeed : 0;
    const std::string key =
        mapId + ":" + std::to_string(seedOverride);
    auto it = mapPreviewCache_.find(key);
    if (it != mapPreviewCache_.end()) return it->second;
    ne::game::MapPreviewStats stats =
        ne::game::ComputeMapPreviewStats(*preset, seedOverride);
    mapPreviewCache_[key] = stats;
    return stats;
}

// ---- custom terrain seed ----------------------------------------------
bool Lobby::setTerrainSeedText(const std::string& text) {
    std::uint32_t seed = 0;
    std::string error;
    if (!ne::game::ParseTerrainSeed(text, seed, &error)) {
        seedMessage_ = error;
        uiDirty_ = true;
        return false;
    }
    selection_.terrainSeed = seed;
    // Keep the typed text (word seeds stay readable); a cleared
    // seed shows as empty = preset default.
    selection_.seedText = seed ? text : std::string();
    // Trim stored text like the parser does.
    const size_t begin = selection_.seedText.find_first_not_of(" \t");
    const size_t end = selection_.seedText.find_last_not_of(" \t");
    selection_.seedText =
        begin == std::string::npos
            ? std::string()
            : selection_.seedText.substr(begin, end - begin + 1);
    selection_.custom.terrainSeed = seed;
    seedMessage_ =
        seed ? "Seed " + std::to_string(seed) +
                   " - same seed, same island"
             : "Preset seed";
    uiDirty_ = true;
    return true;
}
void Lobby::clearTerrainSeed() {
    selection_.terrainSeed = 0;
    selection_.seedText.clear();
    selection_.custom.terrainSeed = 0;
    seedMessage_ = "Preset seed";
    uiDirty_ = true;
}
void Lobby::stepTerrainSeed(int dir) {
    const std::uint32_t next =
        effectiveTerrainSeed() + (dir >= 0 ? 1u : 0xFFFFFFFFu);
    setTerrainSeedText(std::to_string(next ? next : 1u));
}
void Lobby::randomizeTerrainSeed() {
    setTerrainSeedText(std::to_string(
        ne::game::NextRandomSeed(effectiveTerrainSeed())));
}
void Lobby::beginSeedEdit() {
    seedEditing_ = true;
    seedEditText_ = selection_.seedText;
    seedMessage_ = "Type a number or word, Enter to apply";
    uiDirty_ = true;
}
bool Lobby::commitSeedEdit() {
    if (!seedEditing_) return false;
    seedEditing_ = false;
    return setTerrainSeedText(seedEditText_);
}
void Lobby::cancelSeedEdit() {
    seedEditing_ = false;
    seedMessage_.clear();
    uiDirty_ = true;
}
void Lobby::seedEditInput(char c) {
    if (!seedEditing_) return;
    if (c < 32 || c > 126) return;
    if (seedEditText_.size() >= 48) return;
    seedEditText_ += c;
    uiDirty_ = true;
}
void Lobby::seedEditBackspace() {
    if (!seedEditing_ || seedEditText_.empty()) return;
    seedEditText_.pop_back();
    uiDirty_ = true;
}

// PLAY-select steppers: discrete stops from game/training.h so one
// click is one notch; cycles wrap around.
void Lobby::stepCustomBotCount(int dir) {
    selection_.custom.botCount =
        ne::game::StepBotCount(selection_.custom.botCount, dir);
    uiDirty_ = true;
}
void Lobby::cycleCustomBotSkill() {
    selection_.custom.botSkill =
        ne::game::NextBotSkill(selection_.custom.botSkill);
    uiDirty_ = true;
}
void Lobby::stepCustomZoneSpeed(int dir) {
    selection_.custom.zoneSpeed =
        ne::game::StepZoneSpeed(selection_.custom.zoneSpeed, dir);
    uiDirty_ = true;
}
void Lobby::stepCustomLootDensity(int dir) {
    selection_.custom.lootDensity =
        ne::game::StepLootDensity(selection_.custom.lootDensity, dir);
    uiDirty_ = true;
}
void Lobby::cycleCustomMapTerrain() {
    selection_.custom.mapTerrain =
        ne::game::NextMapTerrain(selection_.custom.mapTerrain);
    // Sync the map card for the catalog-backed kinds so the
    // preview panel follows the custom terrain choice.
    switch (selection_.custom.mapTerrain) {
        case ne::game::MapTerrainKind::Island:
            selection_.mapId = "erangel";
            break;
        case ne::game::MapTerrainKind::SnowIsland:
            selection_.mapId = "vikendi";
            break;
        case ne::game::MapTerrainKind::DesertIsland:
            selection_.mapId = "miramar";
            break;
        default:
            break;
    }
    uiDirty_ = true;
}
void Lobby::stepCustomTimeOfDay(int dir) {
    selection_.custom.timeOfDay =
        ne::game::StepTimeOfDay(selection_.custom.timeOfDay, dir);
    uiDirty_ = true;
}
void Lobby::cycleCustomWeather() {
    selection_.custom.weather =
        ne::game::NextWeather(selection_.custom.weather);
    uiDirty_ = true;
}
void Lobby::cycleTrainingDrill() {
    selection_.training.drill =
        ne::game::NextTrainingDrill(selection_.training.drill);
    uiDirty_ = true;
}
void Lobby::stepTrainingTargetCount(int dir) {
    selection_.training.targetCount = std::clamp(
        selection_.training.targetCount + (dir >= 0 ? 2 : -2), 4, 24);
    uiDirty_ = true;
}
void Lobby::toggleDamageNumbers() {
    const bool on = !selection_.custom.damageNumbers;
    selection_.custom.damageNumbers = on;
    selection_.training.damageNumbers = on;
    uiDirty_ = true;
}

bool Lobby::canPlay() const {
    if (matchmaking_.state == QueueState::Searching ||
        matchmaking_.state == QueueState::Loading)
        return false;
    const PartyMember* leader = party_.leader();
    if (leader && !leader->isLocal) return false; // only leader queues
    return true;
}

bool Lobby::pressPlay() {
    if (!canPlay()) return false;
    if (PartyMember* local = party_.local()) local->ready = true;
    matchmaking_.state = QueueState::Searching;
    matchmaking_.searchSeconds = 0.0;
    matchmaking_.statusText = "Searching for match...";
    matchmaking_.failureReason.clear();
    queueElapsed_ = 0.0;
    setScreen(Screen::Matchmaking);
    if (events_.onStartMatchmaking) events_.onStartMatchmaking(selection_);
    return true;
}

void Lobby::setReady(bool ready) {
    if (PartyMember* local = party_.local()) {
        local->ready = ready;
        uiDirty_ = true;
    }
}

void Lobby::cancelMatchmaking() {
    if (matchmaking_.state != QueueState::Searching) {
        setScreen(Screen::Showcase);
        return;
    }
    matchmaking_.state = QueueState::Idle;
    matchmaking_.statusText.clear();
    if (events_.onCancelMatchmaking) events_.onCancelMatchmaking();
    setScreen(Screen::Showcase);
}

void Lobby::matchmakingProgress(int playersInQueue, double estimatedSeconds) {
    matchmaking_.playersInQueue = playersInQueue;
    matchmaking_.estimatedSeconds = estimatedSeconds;
    uiDirty_ = true;
}

void Lobby::matchFound() {
    matchmaking_.state = QueueState::Loading;
    matchmaking_.statusText = "Match found. Loading...";
    setScreen(Screen::Loading);
    if (events_.onMatchReady) events_.onMatchReady(selection_);
}

void Lobby::matchmakingFailed(std::string reason) {
    matchmaking_.state = QueueState::Failed;
    matchmaking_.failureReason = std::move(reason);
    matchmaking_.statusText = matchmaking_.failureReason;
    setScreen(Screen::Showcase);
}

bool Lobby::showResults(ne::game::MatchResults results) {
    matchmaking_.state = QueueState::Idle;
    matchmaking_.searchSeconds = 0.0;
    matchmaking_.playersInQueue = 0;
    matchmaking_.statusText.clear();
    matchmaking_.failureReason.clear();
    queueElapsed_ = 0.0;
    if (!results.valid) {
        setScreen(Screen::Showcase);
        return false;
    }
    // The queue the player picked decides ranked; training/custom
    // matches feed neither ranked points nor missions/pass XP.
    results.ranked = selection_.ranked &&
                     selection_.mode != PlayMode::Training &&
                     selection_.mode != PlayMode::Custom &&
                     !isArcadePlayMode(selection_.mode);
    const bool countMissions = selection_.mode != PlayMode::Training &&
                               selection_.mode != PlayMode::Custom;
    bool paid = false;
    if (!results.rewardsApplied &&
        results.matchId != lastRewardedMatchId_) {
        // Rewards land on the profile/currency exactly once, even
        // if the host re-delivers the same results card.
        inventory_.grant("bp", results.rewards.totalBp);
        results.levelsGained = ne::game::ApplyXp(
            profile_.level, profile_.xp, profile_.xpForNextLevel,
            results.rewards.totalXp);
        if (PartyMember* local = party_.local()) {
            local->level = profile_.level;
            local->name = profile_.name;
        }
        results.rewardsApplied = true;
        lastRewardedMatchId_ = results.matchId;
        // Missions / pass XP / ranked points, deduped again inside
        // progression by matchId (survives save/load). A season
        // rollover owed from before the match pays out here too.
        lastProgressionUpdate_ = progression_.applyMatch(
            results, results.ranked, countMissions, clockNow());
        if (lastProgressionUpdate_.refresh.seasonRewardBp > 0) {
            inventory_.grant(
                "bp", lastProgressionUpdate_.refresh.seasonRewardBp);
            progressionMessage_ =
                "Season " +
                std::to_string(lastProgressionUpdate_.refresh.prevSeasonId) +
                " reward: +" +
                std::to_string(lastProgressionUpdate_.refresh.seasonRewardBp) +
                " BP (" +
                leagueName(lastProgressionUpdate_.refresh.prevSeasonLeague) +
                ")";
        }
        paid = true;
        if (events_.onProfileChanged) events_.onProfileChanged();
    }
    lastResults_ = std::move(results);
    uiDirty_ = true;
    setScreen(Screen::Results);
    return paid;
}

void Lobby::returnToLobby() {
    matchmaking_.state = QueueState::Idle;
    matchmaking_.searchSeconds = 0.0;
    matchmaking_.playersInQueue = 0;
    matchmaking_.statusText.clear();
    matchmaking_.failureReason.clear();
    queueElapsed_ = 0.0;
    setScreen(Screen::Showcase);
}

// ---- LAN server browser ------------------------------------------------

void Lobby::setServerEntries(std::vector<ServerBrowserEntry> entries,
                             std::string status) {
    // Keep the selection on the same server across refreshes.
    std::string selectedAddress;
    if (const ServerBrowserEntry* sel = selectedServer())
        selectedAddress = sel->addressText();
    serverEntries_ = std::move(entries);
    serverBrowserStatus_ = std::move(status);
    selectedServer_ = -1;
    for (int i = 0; i < int(serverEntries_.size()); ++i) {
        if (serverEntries_[size_t(i)].addressText() == selectedAddress) {
            selectedServer_ = i;
            break;
        }
    }
    if (selectedServer_ < 0 && !serverEntries_.empty()) {
        // Default to the first joinable server (list is sorted
        // best-first by the host's browser).
        selectedServer_ = 0;
        for (int i = 0; i < int(serverEntries_.size()); ++i)
            if (serverEntries_[size_t(i)].joinable()) {
                selectedServer_ = i;
                break;
            }
    }
    uiDirty_ = true;
}

const ServerBrowserEntry* Lobby::selectedServer() const {
    if (selectedServer_ < 0 ||
        selectedServer_ >= int(serverEntries_.size()))
        return nullptr;
    return &serverEntries_[size_t(selectedServer_)];
}

void Lobby::selectServer(int index) {
    if (index < 0 || index >= int(serverEntries_.size())) return;
    selectedServer_ = index;
    uiDirty_ = true;
}

bool Lobby::refreshServers() {
    serverBrowserStatus_ = "Searching LAN...";
    uiDirty_ = true;
    if (!events_.onRefreshServers) return false;
    events_.onRefreshServers();
    return true;
}

bool Lobby::joinSelectedServer() {
    const ServerBrowserEntry* entry = selectedServer();
    if (!entry || !entry->joinable() || !events_.onJoinServer)
        return false;
    ServerBrowserEntry copy = *entry; // host may rebuild the list
    events_.onJoinServer(copy);
    return true;
}

bool Lobby::hostServer() {
    if (!events_.onHostServer) return false;
    events_.onHostServer();
    return true;
}

// ---- Inventory / showcase ---------------------------------------------

bool Lobby::equip(std::uint64_t uid) {
    const ItemDef* def = inventory_.defOf(uid);
    if (!def || def->slot == Slot::None) return false;
    inventory_.equip(uid);
    refreshShowcaseModels();
    uiDirty_ = true;
    // Equipping an emote previews it on the showcase right away.
    if (def->slot == Slot::Emote && def->emote != 0)
        emote_.play(EmoteKind(def->emote));
    if (events_.onEquipChanged) events_.onEquipChanged(uid);
    return true;
}

void Lobby::unequipSlot(Slot slot) {
    inventory_.unequipSlot(slot);
    refreshShowcaseModels();
    uiDirty_ = true;
    if (events_.onEquipChanged) events_.onEquipChanged(0);
}

void Lobby::refreshShowcaseModels() {
    showcase_.bodyModel = profile_.bodyModel;
    showcase_.headModel = profile_.headModel;
    showcase_.idleAnim = profile_.idleAnim;
    if (const ItemDef* torso = inventory_.equippedDef(Slot::Torso))
        if (!torso->model.empty()) showcase_.bodyModel = torso->model;
    if (const ItemDef* head = inventory_.equippedDef(Slot::Head))
        if (!head->model.empty()) showcase_.headModel = head->model;
    showcase_.attachmentModels = inventory_.showcaseModels();
    showcase_.look = resolveLook(inventory_);
    showcase_.emote = emote_;
}

// ---- Emotes / shop / presets ------------------------------------------

bool Lobby::playEmote(EmoteKind kind) {
    if (kind == EmoteKind::None) { stopEmote(); return true; }
    // Owned check: some owned emote item must carry this kind.
    bool owned = false;
    for (const ItemInstance* item : inventory_.items(Slot::Emote)) {
        const ItemDef* def = inventory_.defOf(item->uid);
        if (def && EmoteKind(def->emote) == kind) owned = true;
    }
    if (!owned) return false;
    emote_.play(kind);
    showcase_.emote = emote_;
    uiDirty_ = true;
    return true;
}

void Lobby::stopEmote() {
    emote_.stop();
    showcase_.emote = emote_;
    uiDirty_ = true;
}

BuyResult Lobby::buy(const std::string& defId) {
    std::uint64_t uid = 0;
    BuyResult result = buyItem(inventory_, defId, &uid);
    const ItemDef* def = inventory_.catalog().find(defId);
    if (result == BuyResult::Ok && def) {
        shopMessage_ = def->name + " purchased and equipped";
        refreshShowcaseModels();
        if (def->slot == Slot::Emote && def->emote != 0)
            emote_.play(EmoteKind(def->emote));
        showcase_.emote = emote_;
        if (events_.onEquipChanged) events_.onEquipChanged(uid);
    } else if (def) {
        shopMessage_ = def->name + ": " + buyResultText(result);
        if (result == BuyResult::CantAfford)
            shopMessage_ += " (need " + std::to_string(def->price) + " " +
                            (def->currency == "gcoin" ? "G" : "BP") + ")";
    } else {
        shopMessage_ = buyResultText(result);
    }
    uiDirty_ = true;
    return result;
}

bool Lobby::savePreset(int index, const std::string& name) {
    if (index < 0 || index >= kPresetSlots) return false;
    CharacterPreset preset;
    preset.name = name.empty() ? "Preset " + std::to_string(index + 1) : name;
    for (const auto& [slot, uid] : inventory_.loadout().equipped) {
        const ItemInstance* item = inventory_.find(uid);
        if (item) preset.items[slot] = item->defId;
    }
    presets_[(size_t)index] = std::move(preset);
    activePreset_ = index;
    uiDirty_ = true;
    if (events_.onEquipChanged) events_.onEquipChanged(0); // persist
    return true;
}

bool Lobby::applyPreset(int index) {
    if (index < 0 || index >= kPresetSlots) return false;
    const CharacterPreset& preset = presets_[(size_t)index];
    if (preset.empty()) return false;
    // Cosmetic slots the preset does not name come off, so the
    // character actually matches the saved outfit.
    static constexpr Slot kCosmetic[] = {
        Slot::Head, Slot::Face, Slot::Torso, Slot::Legs, Slot::Feet,
        Slot::Hands, Slot::Backpack, Slot::Emote,
    };
    for (Slot slot : kCosmetic)
        if (!preset.items.count(slot)) inventory_.unequipSlot(slot);
    int applied = 0;
    for (const auto& [slot, defId] : preset.items) {
        for (const ItemInstance& item : inventory_.all()) {
            if (item.defId != defId) continue;
            if (inventory_.equipSlot(slot, item.uid)) ++applied;
            break;
        }
    }
    activePreset_ = index;
    refreshShowcaseModels();
    uiDirty_ = true;
    if (events_.onEquipChanged) events_.onEquipChanged(0);
    return applied > 0;
}

bool Lobby::clearPreset(int index) {
    if (index < 0 || index >= kPresetSlots) return false;
    presets_[(size_t)index] = CharacterPreset{};
    if (activePreset_ == index) activePreset_ = -1;
    uiDirty_ = true;
    if (events_.onEquipChanged) events_.onEquipChanged(0);
    return true;
}

void Lobby::setPresets(std::vector<CharacterPreset> presets, int active) {
    presets_.assign(kPresetSlots, CharacterPreset{});
    for (size_t i = 0; i < presets.size() && i < (size_t)kPresetSlots; ++i)
        presets_[i] = std::move(presets[i]);
    activePreset_ = (active >= 0 && active < kPresetSlots &&
                     !presets_[(size_t)active].empty())
                        ? active
                        : -1;
    uiDirty_ = true;
}

// ---- Progression -------------------------------------------------------

std::int64_t Lobby::clockNow() const {
    return clock_ != 0 ? clock_ : (std::int64_t)std::time(nullptr);
}

void Lobby::setClock(std::int64_t now) {
    clock_ = now;
    refreshProgression(now);
}

void Lobby::setProgression(ProgressionState progression) {
    progression_ = std::move(progression);
    progression_.sanitize();
    refreshProgression(clockNow());
    uiDirty_ = true;
}

RefreshResult Lobby::refreshProgression(std::int64_t now) {
    RefreshResult result = progression_.refresh(now);
    if (result.seasonRewardBp > 0) {
        inventory_.grant("bp", result.seasonRewardBp);
        progressionMessage_ =
            "Season " + std::to_string(result.prevSeasonId) +
            " reward: +" + std::to_string(result.seasonRewardBp) +
            " BP (" + leagueName(result.prevSeasonLeague) + ")";
        if (events_.onProfileChanged) events_.onProfileChanged();
    }
    if (result.initialized || result.dailyReset || result.weeklyReset ||
        result.seasonRolled)
        uiDirty_ = true;
    return result;
}

std::string Lobby::grantPassReward(const PassReward& reward) {
    if (reward.isItem) {
        const ItemDef* def = inventory_.catalog().find(reward.itemDefId);
        if (def && !inventory_.owns(reward.itemDefId) &&
            inventory_.add(reward.itemDefId)) {
            refreshShowcaseModels();
            return def->name + " added to inventory";
        }
        inventory_.grant("bp", kPassItemFallbackBp);
        return reward.label + " already owned: +" +
               std::to_string(kPassItemFallbackBp) + " BP instead";
    }
    inventory_.grant(reward.currency, reward.amount);
    return "+" + reward.label;
}

bool Lobby::claimMission(const std::string& missionId) {
    refreshProgression(clockNow());
    MissionDef def;
    int tiersGained = 0;
    if (!progression_.claimMission(missionId, def, tiersGained)) {
        progressionMessage_ = "Mission not claimable yet";
        uiDirty_ = true;
        return false;
    }
    inventory_.grant("bp", def.rewardBp);
    progressionMessage_ = def.title + " complete: +" +
                          std::to_string(def.rewardBp) + " BP, +" +
                          std::to_string(def.rewardPassXp) + " pass XP";
    if (tiersGained > 0)
        progressionMessage_ += " - pass tier " +
                               std::to_string(progression_.pass.tier()) +
                               " reached";
    uiDirty_ = true;
    if (events_.onProfileChanged) events_.onProfileChanged();
    return true;
}

bool Lobby::claimPassTier(int tier, bool premiumTrack) {
    refreshProgression(clockNow());
    PassReward reward;
    if (!progression_.claimPassTier(tier, premiumTrack, reward)) {
        progressionMessage_ =
            premiumTrack && !progression_.pass.premium
                ? "Premium pass required for that reward"
                : "Tier " + std::to_string(tier) + " not claimable yet";
        uiDirty_ = true;
        return false;
    }
    progressionMessage_ = "Tier " + std::to_string(tier) +
                          (premiumTrack ? " premium: " : " free: ") +
                          grantPassReward(reward);
    uiDirty_ = true;
    if (events_.onProfileChanged) events_.onProfileChanged();
    return true;
}

bool Lobby::buySeasonPass() {
    refreshProgression(clockNow());
    if (progression_.pass.premium) {
        progressionMessage_ = "Premium pass already active this season";
        uiDirty_ = true;
        return false;
    }
    if (!inventory_.spend("gcoin", kPassPremiumPriceGcoin)) {
        progressionMessage_ = "Premium pass costs " +
                              std::to_string(kPassPremiumPriceGcoin) +
                              " G - not enough G-coin";
        uiDirty_ = true;
        return false;
    }
    progression_.pass.premium = true;
    progressionMessage_ =
        "Premium pass active - premium rewards unlocked up to tier " +
        std::to_string(progression_.pass.tier());
    uiDirty_ = true;
    if (events_.onProfileChanged) events_.onProfileChanged();
    return true;
}

// ---- Story campaign -----------------------------------------------------

void Lobby::setCampaign(ne::game::CampaignProgress campaign) {
    campaign_ = std::move(campaign);
    campaign_.sanitize();
    selectedCampaign_ = std::max(0, campaign_.continueIndex());
    uiDirty_ = true;
}
const ne::game::MissionDef* Lobby::selectedCampaignDef() const {
    const auto& cat = ne::game::CampaignCatalog();
    if (selectedCampaign_ < 0 || selectedCampaign_ >= (int)cat.size())
        return nullptr;
    return &cat[size_t(selectedCampaign_)];
}
void Lobby::selectCampaignMission(int index) {
    const int n = (int)ne::game::CampaignCatalog().size();
    if (n == 0) return;
    selectedCampaign_ = std::clamp(index, 0, n - 1);
    uiDirty_ = true;
}
void Lobby::cycleCampaignDifficulty() {
    campaign_.selectedDifficulty =
        ne::game::NextDifficulty(campaign_.selectedDifficulty);
    uiDirty_ = true;
    if (events_.onProfileChanged) events_.onProfileChanged();
}
bool Lobby::startSelectedCampaignMission() {
    const ne::game::MissionDef* def = selectedCampaignDef();
    if (!def) return false;
    if (!campaign_.isUnlocked(*def)) {
        campaignMessage_ = "Locked - complete the previous mission first";
        uiDirty_ = true;
        return false;
    }
    if (!events_.onStartCampaignMission) {
        campaignMessage_ = "Campaign missions are not wired in this build";
        uiDirty_ = true;
        return false;
    }
    campaignMessage_ = "Loading " + def->title + " (" +
                       ne::game::DifficultyName(
                           campaign_.selectedDifficulty) +
                       ")...";
    uiDirty_ = true;
    events_.onStartCampaignMission(*def, campaign_.selectedDifficulty);
    return true;
}
ne::game::RewardGrant Lobby::completeCampaignMission(
    const std::string& missionId, ne::game::Difficulty difficulty,
    const ne::game::MissionStats& stats, int optionalBonusBp) {
    ne::game::RewardGrant grant;
    const ne::game::MissionDef* def = ne::game::FindMission(missionId);
    if (!def) return grant;
    ne::game::MissionRecord& record = campaign_.recordFor(missionId);
    grant = ne::game::ComputeReward(*def, difficulty, record, stats);
    grant.bp += std::max(0, optionalBonusBp);
    ne::game::ApplyCompletion(record, difficulty, stats, grant.score);
    inventory_.grant("bp", grant.bp);
    inventory_.grant("gcoin", grant.gcoin);
    const int levels = ne::game::ApplyXp(
        profile_.level, profile_.xp, profile_.xpForNextLevel, grant.xp);
    if (PartyMember* local = party_.local()) local->level = profile_.level;
    std::string extra;
    if (!grant.itemDefId.empty()) {
        const ItemDef* item = inventory_.catalog().find(grant.itemDefId);
        if (item && !inventory_.owns(grant.itemDefId) &&
            inventory_.add(grant.itemDefId)) {
            extra += "  " + item->name + " added to inventory";
            refreshShowcaseModels();
        } else {
            inventory_.grant("bp", kPassItemFallbackBp);
            extra += "  item already owned: +" +
                     std::to_string(kPassItemFallbackBp) + " BP instead";
        }
    }
    if (!grant.title.empty()) {
        profile_.title = grant.title;
        extra += "  Title earned: " + grant.title;
    }
    if (levels > 0)
        extra += "  Level " + std::to_string(profile_.level) + " reached";
    campaignMessage_ = def->title + " complete (" +
                       ne::game::DifficultyName(difficulty) + "): " +
                       grant.summary() + extra;
    // Selection follows the chain to the next mission.
    selectedCampaign_ = std::max(0, campaign_.continueIndex());
    uiDirty_ = true;
    setScreen(Screen::Campaign);
    if (events_.onProfileChanged) events_.onProfileChanged();
    return grant;
}

void Lobby::campaignMissionFailed(const std::string& message) {
    campaignMessage_ = message;
    uiDirty_ = true;
    setScreen(Screen::Campaign);
}

void Lobby::clampSettings() {
    auto clampf = [](float v, float lo, float hi) {
        return std::isfinite(v) ? std::clamp(v, lo, hi) : lo;
    };
    settings_.mouseSensitivity = clampf(settings_.mouseSensitivity, 0.01f, 1.0f);
    settings_.fov = clampf(settings_.fov, 60.0f, 110.0f);
    settings_.masterVolume = clampf(settings_.masterVolume, 0.0f, 1.0f);
    settings_.musicVolume = clampf(settings_.musicVolume, 0.0f, 1.0f);
    settings_.sfxVolume = clampf(settings_.sfxVolume, 0.0f, 1.0f);
    settings_.weaponsVolume = clampf(settings_.weaponsVolume, 0.0f, 1.0f);
    settings_.uiVolume = clampf(settings_.uiVolume, 0.0f, 1.0f);
    settings_.quality = std::clamp(settings_.quality, 0, 4);
    settings_.graphics.ClampAll();
    settings_.graphics.preset = settings_.quality;
}

void Lobby::settingsChanged() {
    clampSettings();
    uiDirty_ = true;
    if (events_.onSettingsChanged) events_.onSettingsChanged(settings_);
}

void Lobby::dragShowcase(float deltaYawDegrees) {
    showcase_.yawDegrees = std::fmod(showcase_.yawDegrees + deltaYawDegrees, 360.0f);
}

void Lobby::update(double dtSeconds) {
    if (dtSeconds < 0.0) dtSeconds = 0.0;
    showcase_.yawDegrees = std::fmod(
        showcase_.yawDegrees + showcase_.spinDegreesPerSecond * (float)dtSeconds,
        360.0f);
    showcase_.look = resolveLook(inventory_); // cheap; always current
    if (emote_.active()) {
        emote_.tick((float)dtSeconds);
        showcase_.emote = emote_;
        if (!emote_.active()) uiDirty_ = true; // preview button state
    }
    if (clock_ == 0) { // wall clock: catch midnight/season rollover
        clockCheckElapsed_ += dtSeconds;
        if (clockCheckElapsed_ >= 30.0) {
            clockCheckElapsed_ = 0.0;
            refreshProgression(clockNow());
        }
    }
    if (matchmaking_.state == QueueState::Searching) {
        queueElapsed_ += dtSeconds;
        matchmaking_.searchSeconds = queueElapsed_;
        uiDirty_ = true; // clock text ticks
    }
}

ui::ExpressionContext Lobby::expressionContext(double fps, double ping) const {
    ui::ExpressionContext ctx;
    ctx.fps = fps;
    ctx.ping = ping;
    ctx.variables["playerName"] = ui::Value(profile_.name);
    ctx.variables["playerLevel"] = ui::Value(profile_.level);
    ctx.variables["partySize"] = ui::Value((int)party_.members.size());
    ctx.variables["partyReady"] = ui::Value(party_.readyCount());
    ctx.variables["queueSeconds"] = ui::Value(matchmaking_.searchSeconds);
    ctx.variables["inventoryNew"] = ui::Value(inventory_.newCount());
    ctx.variables["bp"] = ui::Value(inventory_.currency("bp"));
    ctx.variables["gcoin"] = ui::Value(inventory_.currency("gcoin"));
    ctx.variables["rankedPoints"] =
        ui::Value(progression_.ranked.points);
    ctx.variables["league"] =
        ui::Value(leagueLabel(progression_.ranked.points));
    ctx.variables["season"] = ui::Value(progression_.season().id);
    ctx.variables["passTier"] = ui::Value(progression_.pass.tier());
    ctx.variables["missionsClaimable"] =
        ui::Value(progression_.claimableMissions());
    ctx.variables["progressionClaimable"] =
        ui::Value(progression_.claimableCount());
    return ctx;
}

// ---- UI construction ---------------------------------------------------

Node::Ptr Lobby::playerPlate() {
    auto plate = panel("player_plate", panelColor(), 4.0f);
    plate->layout = Layout::Column;
    plate->padding = Edges(14, 8);
    plate->spacing = 2.0f;
    plate->anchor = Anchor::BottomCenter;
    plate->offset = {0, -28};
    plate->size = {300, 0};

    std::string title = profile_.name + "   Lv. " + std::to_string(profile_.level);
    if (!profile_.title.empty()) title += "  |  " + profile_.title;
    auto name = label("player_name", title, 20.0f, kWhite, TextAlign::Center);
    plate->add(name);

    auto xpBack = panel("xp_back", Color::hex(0x2b2f36), 2.0f);
    xpBack->size = {272, 6};
    auto xpFill = panel("xp_fill", accent(), 2.0f);
    xpFill->size = {272.0f * std::clamp(profile_.xpFraction(), 0.0f, 1.0f), 6};
    xpBack->add(xpFill);
    plate->add(xpBack);
    plate->add(label("player_league",
                     leagueLabel(progression_.ranked.points) + "  " +
                         std::to_string(progression_.ranked.points) +
                         " RP  |  " + progression_.season().name(),
                     14.0f,
                     Color::hex(leagueColor(
                         leagueForPoints(progression_.ranked.points))),
                     TextAlign::Center));
    return plate;
}

Node::Ptr Lobby::menuColumn() {
    auto col = column("menu_column", 6.0f);
    col->anchor = Anchor::CenterRight;
    col->offset = {-48, 0};
    col->align = Align::Stretch;

    std::string playText = "PLAY";
    if (matchmaking_.state == QueueState::Searching)
        playText = "SEARCHING " + formatClock(matchmaking_.searchSeconds);
    auto play = bigButton("play", playText, [this](Node&) {
        if (matchmaking_.state == QueueState::Searching) cancelMatchmaking();
        else setScreen(Screen::PlaySelect);
    }, true);
    col->add(play);

    std::string campaignText = "Campaign  " +
        std::to_string(campaign_.completedCount()) + "/" +
        std::to_string(ne::game::CampaignCatalog().size());
    col->add(bigButton("campaign", campaignText,
                       [this](Node&) { setScreen(Screen::Campaign); }));

    std::string invText = "Inventory";
    if (inventory_.newCount() > 0)
        invText += " (" + std::to_string(inventory_.newCount()) + " new)";
    col->add(bigButton("inventory", invText,
                       [this](Node&) { setScreen(Screen::Inventory); }));
    col->add(bigButton("customize", "Customize",
                       [this](Node&) { setScreen(Screen::Customize); }));
    col->add(bigButton("shop", "Shop",
                       [this](Node&) { setScreen(Screen::Shop); }));

    std::string missionsText = "Missions";
    if (progression_.claimableMissions() > 0)
        missionsText += " (" +
                        std::to_string(progression_.claimableMissions()) +
                        " to claim)";
    col->add(bigButton("missions", missionsText,
                       [this](Node&) { setScreen(Screen::Missions); }));
    std::string passText = "Season Pass  Lv." +
                           std::to_string(progression_.pass.tier());
    if (progression_.pass.claimableCount() > 0)
        passText += " (" +
                    std::to_string(progression_.pass.claimableCount()) +
                    " to claim)";
    col->add(bigButton("season_pass", passText,
                       [this](Node&) { setScreen(Screen::SeasonPass); }));
    col->add(bigButton(
        "ranked_menu",
        "Ranked  " + leagueLabel(progression_.ranked.points),
        [this](Node&) { setScreen(Screen::Ranked); }));

    std::string partyText = "Party " + std::to_string(party_.members.size()) +
                            "/" + std::to_string(playModePartySize(selection_.mode));
    col->add(bigButton("party", partyText,
                       [this](Node&) { setScreen(Screen::Party); }));
    std::string serversText = "Servers";
    if (!serverEntries_.empty())
        serversText += " (" + std::to_string(serverEntries_.size()) +
                       " LAN)";
    col->add(bigButton("servers", serversText, [this](Node&) {
        setScreen(Screen::ServerBrowser);
        refreshServers();
    }));
    std::string theaterText = "Theater";
    if (!replays_.empty())
        theaterText += " (" + std::to_string(replays_.size()) + ")";
    col->add(bigButton("theater", theaterText, [this](Node&) {
        refreshReplays();
        setScreen(Screen::Theater);
    }));
    std::string modsText = "Mods";
    if (!mods_.mods().empty())
        modsText += " (" + std::to_string(mods_.loadedCount()) + "/" +
                    std::to_string(mods_.mods().size()) + ")";
    col->add(bigButton("mods", modsText, [this](Node&) {
        setScreen(Screen::Mods);
    }));
    col->add(bigButton("settings", "Settings",
                       [this](Node&) { setScreen(Screen::Settings); }));
    col->add(bigButton("quit", "Quit", [this](Node&) {
        if (events_.onQuit) events_.onQuit();
    }));
    return col;
}

Node::Ptr Lobby::buildShowcaseUi(bool chrome) {
    auto root = Node::make("lobby_root");
    root->anchor = Anchor::Fullscreen;

    auto backdrop = panel("backdrop", Color::hex(0x10131a, 0.0f)); // transparent: 3D showcase behind
    backdrop->anchor = Anchor::Fullscreen;
    root->add(backdrop);

    auto showcaseNode = Node::make("showcase");
    showcaseNode->anchor = Anchor::Fullscreen;
    showcaseNode->modelId = showcase_.bodyModel;
    root->add(showcaseNode);

    if (!chrome) return root; // one screen at a time

    // Top bar: currencies.
    auto topBar = row("top_bar", 18.0f);
    topBar->anchor = Anchor::TopRight;
    topBar->offset = {-32, 20};
    topBar->add(label("bp", "BP " + formatCount(inventory_.currency("bp")),
                      18.0f, Color::hex(0xd8dde6)));
    topBar->add(label("gcoin", "G " + formatCount(inventory_.currency("gcoin")),
                      18.0f, accent()));
    root->add(topBar);

    auto logo = label("logo", "BATTLEGROUNDS", 34.0f, kWhite);
    logo->anchor = Anchor::TopLeft;
    logo->offset = {40, 24};
    root->add(logo);

    root->add(menuColumn());
    root->add(playerPlate());
    return root;
}

Node::Ptr Lobby::buildInventoryUi() {
    auto root = buildShowcaseUi(false);
    auto sheet = panel("inventory_sheet", panelColor(), 6.0f);
    sheet->anchor = Anchor::CenterLeft;
    sheet->offset = {40, 0};
    sheet->size = {560, 640};
    sheet->layout = Layout::Column;
    sheet->padding = Edges(18);
    sheet->spacing = 10.0f;

    sheet->add(label("inv_title", "INVENTORY", 26.0f));

    auto tabs = row("inv_tabs", 6.0f);
    tabs->wrap = true;
    for (Slot slot : {Slot::Head, Slot::Face, Slot::Torso, Slot::Legs,
                      Slot::Feet, Slot::Hands, Slot::Backpack,
                      Slot::PrimaryWeapon, Slot::Melee, Slot::Emote}) {
        auto tab = button(std::string("tab_") + slotName(slot), slotName(slot),
                          [this, slot](Node&) {
                              inventorySlot_ = slot;
                              uiDirty_ = true;
                          });
        if (slot == inventorySlot_) tab->style.background = accent();
        tabs->add(tab);
    }
    sheet->add(tabs);

    auto grid = row("inv_grid", 8.0f);
    grid->wrap = true;
    grid->clipChildren = true;
    for (const ItemInstance* item : inventory_.items(inventorySlot_)) {
        const ItemDef* def = inventory_.defOf(item->uid);
        if (!def) continue;
        auto cell = panel("item_" + std::to_string(item->uid), panelLight(), 4.0f);
        cell->size = {118, 118};
        cell->layout = Layout::Column;
        cell->padding = Edges(8);
        cell->focusable = true;
        cell->style.borderWidth = inventory_.isEquipped(item->uid) ? 2.0f : 1.0f;
        cell->style.borderColor = Color::hex(rarityColor(def->rarity));
        if (!def->icon.empty()) cell->style.image = def->icon;
        if (def->color) { // procedural part colour swatch
            auto swatch = panel("item_swatch", Color::hex(def->color), 3.0f);
            swatch->size = {102, 26};
            if (def->accentColor) {
                swatch->style.borderWidth = 3.0f;
                swatch->style.borderColor = Color::hex(def->accentColor);
            }
            cell->add(swatch);
        }
        cell->add(label("item_name", def->name, 14.0f));
        cell->add(label("item_rarity", rarityName(def->rarity), 12.0f,
                        Color::hex(rarityColor(def->rarity))));
        if (item->isNew)
            cell->add(label("item_new", "NEW", 12.0f, accent()));
        if (inventory_.isEquipped(item->uid))
            cell->add(label("item_equipped", "EQUIPPED", 12.0f, accent()));
        std::uint64_t uid = item->uid;
        cell->onClick = [this, uid](Node&) { equip(uid); };
        grid->add(cell);
    }
    if (grid->children().empty())
        grid->add(label("inv_empty", "No items in this slot yet.", 16.0f,
                        Color::hex(0x9aa3b2)));
    sheet->add(grid);

    {
        auto actions = row("inv_actions", 8.0f);
        auto unequip = button("inv_unequip", "Unequip slot",
                              [this](Node&) { unequipSlot(inventorySlot_); });
        unequip->size = {170, 40};
        unequip->enabled = inventory_.loadout().has(inventorySlot_);
        actions->add(unequip);
        auto toShop = button("inv_shop", "Shop",
                             [this](Node&) { setScreen(Screen::Shop); });
        toShop->size = {120, 40};
        actions->add(toShop);
        sheet->add(actions);
    }
    sheet->add(bigButton("inv_back", "Back",
                         [this](Node&) { setScreen(Screen::Showcase); }));
    root->add(sheet);
    return root;
}


Node::Ptr Lobby::buildCustomizeUi() {
    auto root = buildShowcaseUi(false);
    auto sheet = panel("customize_sheet", panelColor(), 6.0f);
    sheet->anchor = Anchor::CenterLeft;
    sheet->offset = {40, 0};
    sheet->size = {660, 840};
    sheet->layout = Layout::Column;
    sheet->padding = Edges(18);
    sheet->spacing = 10.0f;
    sheet->add(label("customize_title", "CUSTOMIZE", 26.0f));
    sheet->add(label("customize_hint",
                     "Click an item to wear it. The showcase updates live.",
                     14.0f, Color::hex(0x9aa3b2)));

    auto tabs = row("customize_tabs", 6.0f);
    tabs->wrap = true;
    for (Slot slot : {Slot::Head, Slot::Torso, Slot::Legs, Slot::Feet,
                      Slot::Backpack, Slot::Emote}) {
        auto tab = button(std::string("ctab_") + slotName(slot),
                          slotName(slot), [this, slot](Node&) {
                              inventorySlot_ = slot;
                              uiDirty_ = true;
                          });
        if (slot == inventorySlot_) tab->style.background = accent();
        tabs->add(tab);
    }
    sheet->add(tabs);

    auto grid = row("customize_grid", 8.0f);
    grid->wrap = true;
    grid->clipChildren = true;
    for (const ItemInstance* item : inventory_.items(inventorySlot_)) {
        const ItemDef* def = inventory_.defOf(item->uid);
        if (!def) continue;
        auto cell = panel("citem_" + std::to_string(item->uid),
                          panelLight(), 4.0f);
        cell->size = {140, 118};
        cell->layout = Layout::Column;
        cell->padding = Edges(8);
        cell->focusable = true;
        cell->style.borderWidth = inventory_.isEquipped(item->uid) ? 3.0f : 1.0f;
        cell->style.borderColor = Color::hex(rarityColor(def->rarity));
        if (def->color) {
            auto swatch = panel("citem_swatch", Color::hex(def->color), 3.0f);
            swatch->size = {124, 28};
            if (def->accentColor) {
                swatch->style.borderWidth = 3.0f;
                swatch->style.borderColor = Color::hex(def->accentColor);
            }
            cell->add(swatch);
        }
        cell->add(label("citem_name", def->name, 14.0f));
        cell->add(label("citem_rarity", rarityName(def->rarity), 12.0f,
                        Color::hex(rarityColor(def->rarity))));
        if (inventory_.isEquipped(item->uid))
            cell->add(label("citem_equipped", "EQUIPPED", 12.0f, accent()));
        std::uint64_t uid = item->uid;
        cell->onClick = [this, uid](Node&) { equip(uid); };
        grid->add(cell);
    }
    if (grid->children().empty())
        grid->add(label("customize_empty",
                        "Nothing owned here yet - check the Shop.", 16.0f,
                        Color::hex(0x9aa3b2)));
    sheet->add(grid);

    // Emote preview: owned emotes only; T plays the equipped one
    // in a match.
    sheet->add(label("emote_title", "EMOTE PREVIEW", 16.0f, accent()));
    auto emotes = row("emote_row", 8.0f);
    for (EmoteKind kind :
         {EmoteKind::Wave, EmoteKind::Dance, EmoteKind::Sit}) {
        bool owned = false;
        for (const ItemInstance* item : inventory_.items(Slot::Emote)) {
            const ItemDef* def = inventory_.defOf(item->uid);
            if (def && EmoteKind(def->emote) == kind) owned = true;
        }
        auto b = button(std::string("emote_") + emoteName(kind),
                        emoteName(kind),
                        [this, kind](Node&) { playEmote(kind); });
        b->size = {110, 40};
        b->enabled = owned;
        if (emote_.kind == kind) b->style.background = accent();
        emotes->add(b);
    }
    auto stop = button("emote_stop", "Stop",
                       [this](Node&) { stopEmote(); });
    stop->size = {90, 40};
    stop->enabled = emote_.active();
    emotes->add(stop);
    sheet->add(emotes);

    // Character presets: save the current outfit, re-apply anytime.
    sheet->add(label("preset_title", "CHARACTER PRESETS", 16.0f, accent()));
    for (int i = 0; i < kPresetSlots; ++i) {
        const CharacterPreset& preset = presets_[(size_t)i];
        auto line = row("preset_" + std::to_string(i), 8.0f);
        line->align = Align::Center;
        std::string text = preset.empty()
                               ? "Preset " + std::to_string(i + 1) + " (empty)"
                               : preset.name;
        if (i == activePreset_) text += "  [wearing]";
        auto name = label("preset_name", text, 16.0f);
        name->size = {250, 0};
        line->add(name);
        auto apply = button("preset_apply_" + std::to_string(i), "Wear",
                            [this, i](Node&) { applyPreset(i); });
        apply->size = {90, 36};
        apply->enabled = !preset.empty();
        line->add(apply);
        auto save = button("preset_save_" + std::to_string(i), "Save",
                           [this, i](Node&) { savePreset(i); });
        save->size = {90, 36};
        line->add(save);
        auto clear = button("preset_clear_" + std::to_string(i), "Clear",
                            [this, i](Node&) { clearPreset(i); });
        clear->size = {90, 36};
        clear->enabled = !preset.empty();
        line->add(clear);
        sheet->add(line);
    }

    auto actions = row("customize_actions", 8.0f);
    actions->add(bigButton("customize_shop", "Shop",
                           [this](Node&) { setScreen(Screen::Shop); }));
    actions->add(bigButton("customize_back", "Back",
                           [this](Node&) { setScreen(Screen::Showcase); }));
    sheet->add(actions);
    root->add(sheet);
    return root;
}

Node::Ptr Lobby::buildShopUi() {
    auto root = buildShowcaseUi(false);
    auto sheet = panel("shop_sheet", panelColor(), 6.0f);
    sheet->anchor = Anchor::CenterLeft;
    sheet->offset = {40, 0};
    sheet->size = {800, 840};
    sheet->layout = Layout::Column;
    sheet->padding = Edges(18);
    sheet->spacing = 10.0f;
    sheet->add(label("shop_title", "SHOP", 26.0f));
    sheet->add(label(
        "shop_balances",
        "BP " + formatCount(inventory_.currency("bp")) + "    G " +
            formatCount(inventory_.currency("gcoin")) +
            "    Click to buy - purchases are equipped immediately.",
        15.0f, Color::hex(0xd8dde6)));
    if (!shopMessage_.empty())
        sheet->add(label("shop_message", shopMessage_, 15.0f, accent()));

    auto grid = row("shop_grid", 8.0f);
    grid->wrap = true;
    grid->clipChildren = true;
    for (const ItemDef* def : shopOffers(inventory_.catalog())) {
        bool owned = def->stackMax <= 1 && inventory_.owns(def->id);
        bool afford = inventory_.currency(def->currency) >= def->price;
        auto cell = panel("shop_" + def->id, panelLight(), 4.0f);
        cell->size = {178, 138};
        cell->layout = Layout::Column;
        cell->padding = Edges(8);
        cell->focusable = true;
        cell->style.borderWidth = 2.0f;
        cell->style.borderColor = Color::hex(rarityColor(def->rarity));
        if (def->color) {
            auto swatch = panel("shop_swatch", Color::hex(def->color), 3.0f);
            swatch->size = {162, 30};
            if (def->accentColor) {
                swatch->style.borderWidth = 3.0f;
                swatch->style.borderColor = Color::hex(def->accentColor);
            }
            cell->add(swatch);
        }
        cell->add(label("shop_name", def->name, 14.0f));
        cell->add(label("shop_rarity",
                        std::string(rarityName(def->rarity)) + " " +
                            slotName(def->slot),
                        12.0f, Color::hex(rarityColor(def->rarity))));
        std::string price = owned
                                ? "OWNED"
                                : (def->currency == "gcoin" ? "G " : "BP ") +
                                      formatCount(def->price);
        cell->add(label("shop_price", price, 15.0f,
                        owned ? Color::hex(0x5da85d)
                              : afford ? accent()
                                       : Color::hex(0xe5484d)));
        std::string id = def->id;
        cell->onClick = [this, id](Node&) { buy(id); };
        grid->add(cell);
    }
    if (grid->children().empty())
        grid->add(label("shop_empty", "Nothing for sale.", 16.0f,
                        Color::hex(0x9aa3b2)));
    sheet->add(grid);
    auto actions = row("shop_actions", 8.0f);
    actions->add(bigButton("shop_customize", "Customize",
                           [this](Node&) { setScreen(Screen::Customize); }));
    actions->add(bigButton("shop_back", "Back",
                           [this](Node&) { setScreen(Screen::Showcase); }));
    sheet->add(actions);
    root->add(sheet);
    return root;
}

Node::Ptr Lobby::buildPartyUi() {
    auto root = buildShowcaseUi(false);
    auto sheet = panel("party_sheet", panelColor(), 6.0f);
    sheet->anchor = Anchor::Center;
    sheet->size = {520, 0};
    sheet->layout = Layout::Column;
    sheet->padding = Edges(20);
    sheet->spacing = 10.0f;
    sheet->add(label("party_title", "PARTY", 26.0f));

    for (auto& member : party_.members) {
        auto line = row("member_" + std::to_string(member.playerId), 12.0f);
        line->align = Align::Center;
        std::string text = member.name + "  Lv. " + std::to_string(member.level);
        if (member.isLeader) text += "  [Leader]";
        if (!member.connected) text += "  (disconnected)";
        line->add(label("member_name", text, 18.0f));
        line->add(label("member_ready", member.ready ? "READY" : "Not ready",
                        16.0f, member.ready ? accent() : Color::hex(0x9aa3b2)));
        sheet->add(line);
    }
    int seats = playModePartySize(selection_.mode) - (int)party_.members.size();
    for (int i = 0; i < seats; ++i)
        sheet->add(label("empty_seat", party_.fillSquad ? "Empty seat (fills on matchmaking)"
                                                        : "Empty seat",
                         16.0f, Color::hex(0x6b7280)));

    auto fill = button("fill_toggle",
                       std::string("Fill squad: ") + (party_.fillSquad ? "ON" : "OFF"),
                       [this](Node&) {
                           party_.fillSquad = !party_.fillSquad;
                           uiDirty_ = true;
                       });
    sheet->add(fill);
    sheet->add(bigButton("party_back", "Back",
                         [this](Node&) { setScreen(Screen::Showcase); }));
    root->add(sheet);
    return root;
}

Node::Ptr Lobby::buildPlaySelectUi() {
    auto root = buildShowcaseUi(false);
    auto sheet = panel("play_sheet", panelColor(), 6.0f);
    sheet->anchor = Anchor::Center;
    sheet->size = {840, 0};
    sheet->layout = Layout::Column;
    sheet->align = Align::Center;
    sheet->padding = Edges(22);
    sheet->spacing = 12.0f;
    sheet->add(label("play_title", "PLAY", 30.0f));

    auto modes = row("modes", 8.0f);
    for (PlayMode mode : {PlayMode::Solo, PlayMode::Duo, PlayMode::Squad,
                          PlayMode::Training, PlayMode::Custom}) {
        auto b = button(std::string("mode_") + playModeName(mode),
                        playModeName(mode), [this, mode](Node&) { setMode(mode); });
        b->size = {112, 40};
        if (mode == selection_.mode) b->style.background = accent();
        modes->add(b);
    }
    sheet->add(modes);

    // Arcade modes: TDM / Domination / Gun Game / Infection.
    auto arcadeModes = row("arcade_modes", 8.0f);
    for (PlayMode mode : {PlayMode::TeamDeathmatch,
                          PlayMode::Domination, PlayMode::GunGame,
                          PlayMode::Infection, PlayMode::Horde}) {
        auto b = button(std::string("mode_") + playModeShortName(mode),
                        playModeShortName(mode),
                        [this, mode](Node&) { setMode(mode); });
        b->size = {140, 40};
        if (mode == selection_.mode) b->style.background = accent();
        arcadeModes->add(b);
    }
    sheet->add(arcadeModes);

    // Map cards: name button + biome/size + towns/players, tinted
    // by biome (snow pale blue, desert sand, temperate green).
    // Clicking a card selects the island the match will build.
    auto mapsRow = row("maps", 8.0f);
    mapsRow->wrap = true;
    for (auto& map : maps_) {
        auto card = panel("map_card_" + map.id, panelLight(), 6.0f);
        card->size = {150, 104};
        card->layout = Layout::Column;
        card->align = Align::Center;
        card->padding = Edges(7);
        card->spacing = 4.0f;
        if (map.id == selection_.mapId) {
            card->style.borderWidth = 2.0f;
            card->style.borderColor = accent();
        }
        auto b = button("map_" + map.id, map.name,
                        [this, id = map.id](Node&) { setMap(id); });
        b->size = {136, 38};
        b->style.fontSize = 17.0f;
        b->enabled = map.available;
        if (!map.image.empty()) b->style.image = map.image;
        if (map.id == selection_.mapId)
            b->style.background = accent();
        card->add(b);
        char line[96];
        if (map.authored) {
            std::snprintf(line, sizeof(line), "Authored range");
        } else {
            std::snprintf(line, sizeof(line), "%s - %.0f m",
                          ne::game::BiomeName(map.biome),
                          double(map.sizeMeters));
        }
        Color biomeTint = map.biome == ne::game::BiomeKind::Snow
                              ? Color::hex(0xbcd6f2)
                          : map.biome == ne::game::BiomeKind::Desert
                              ? Color::hex(0xe8c98a)
                              : Color::hex(0xa8d49a);
        card->add(label("map_" + map.id + "_biome", line, 14.0f,
                        biomeTint, TextAlign::Center));
        if (map.authored) {
            std::snprintf(line, sizeof(line), "No zone - drills");
        } else {
            std::snprintf(line, sizeof(line), "%d towns - %dP",
                          map.towns, map.recommendedPlayers);
        }
        card->add(label("map_" + map.id + "_stats", line, 13.0f,
                        Color::hex(0x9aa3b2), TextAlign::Center));
        mapsRow->add(card);
    }
    sheet->add(mapsRow);

    // Selected-map preview: description + measured stats for the
    // effective seed (custom seed re-previews the island).
    if (const MapInfo* map = selectedMap()) {
        const ne::game::MapPreset* preset =
            ne::game::FindMapPreset(map->id);
        const ne::game::MapPreviewStats preview =
            selectedMapPreview();
        auto previewPanel =
            panel("map_preview", panelLight(), 6.0f);
        previewPanel->size = {796, 0};
        previewPanel->layout = Layout::Column;
        previewPanel->align = Align::Center;
        previewPanel->padding = Edges(10);
        previewPanel->spacing = 3.0f;
        previewPanel->add(label(
            "map_preview_title",
            map->name + " - " +
                (map->authored
                     ? std::string("Authored")
                     : std::string(
                           ne::game::BiomeName(map->biome))),
            19.0f, accent(), TextAlign::Center));
        if (!map->description.empty())
            previewPanel->add(label("map_preview_desc",
                                    map->description, 14.0f,
                                    Color::hex(0xd8dde6),
                                    TextAlign::Center));
        previewPanel->add(label("map_preview_stats",
                                preview.SummaryLine(), 15.0f,
                                kWhite, TextAlign::Center));
        if (preset && !map->authored)
            previewPanel->add(label("map_preview_detail",
                                    preview.DetailLine(*preset),
                                    13.0f, Color::hex(0x9aa3b2),
                                    TextAlign::Center));
        sheet->add(previewPanel);

        // Custom terrain seed entry: click the box and type
        // (number / 0x hex / word), Enter applies; steppers,
        // shuffle and preset-default beside it.
        auto seedRow = row("seed_row", 8.0f);
        seedRow->align = Align::Center;
        auto seedLabel = label("seed_name", "Terrain Seed", 16.0f);
        seedLabel->size = {130, 0};
        seedRow->add(seedLabel);
        std::string seedValue;
        if (seedEditing_) {
            seedValue = seedEditText_ + "_";
        } else if (selection_.terrainSeed) {
            seedValue = selection_.seedText + " (" +
                        std::to_string(selection_.terrainSeed) + ")";
        } else {
            seedValue = "Default (" + std::to_string(map->seed) + ")";
        }
        auto seedBox = button("seed_value", seedValue,
                              [this](Node&) { beginSeedEdit(); });
        seedBox->size = {300, 36};
        seedBox->enabled = !map->authored;
        if (seedEditing_) {
            seedBox->style.borderWidth = 2.0f;
            seedBox->style.borderColor = accent();
        }
        seedRow->add(seedBox);
        auto seedDown = button("seed_down", "-",
                               [this](Node&) { stepTerrainSeed(-1); });
        seedDown->size = {40, 36};
        seedDown->enabled = !map->authored;
        seedRow->add(seedDown);
        auto seedUp = button("seed_up", "+",
                             [this](Node&) { stepTerrainSeed(1); });
        seedUp->size = {40, 36};
        seedUp->enabled = !map->authored;
        seedRow->add(seedUp);
        auto seedShuffle =
            button("seed_random", "Shuffle",
                   [this](Node&) { randomizeTerrainSeed(); });
        seedShuffle->size = {104, 36};
        seedShuffle->enabled = !map->authored;
        seedRow->add(seedShuffle);
        auto seedClear = button("seed_clear", "Default",
                                [this](Node&) { clearTerrainSeed(); });
        seedClear->size = {104, 36};
        seedClear->enabled = !map->authored;
        seedRow->add(seedClear);
        if (seedEditing_) {
            auto seedApply =
                button("seed_apply", "Apply",
                       [this](Node&) { commitSeedEdit(); });
            seedApply->size = {84, 36};
            seedApply->style.background = accent();
            seedRow->add(seedApply);
        }
        sheet->add(seedRow);
        if (!seedMessage_.empty())
            sheet->add(label("seed_message", seedMessage_, 13.0f,
                             Color::hex(0x9aa3b2),
                             TextAlign::Center));
    }

    auto options = row("play_options", 8.0f);
    auto perspective = button(
        "perspective",
        selection_.perspective == Perspective::ThirdPerson ? "TPP" : "FPP",
        [this](Node&) {
            setPerspective(selection_.perspective == Perspective::ThirdPerson
                               ? Perspective::FirstPerson
                               : Perspective::ThirdPerson);
            uiDirty_ = true;
        });
    options->add(perspective);
    auto ranked = button("ranked",
                         std::string("Ranked: ") + (selection_.ranked ? "ON" : "OFF"),
                         [this](Node&) {
                             setRanked(!selection_.ranked);
                             uiDirty_ = true;
                         });
    options->add(ranked);
    sheet->add(options);

    // Custom match options / training drill: stepper rows shown
    // only for those modes (bot count, bot skill, zone speed,
    // loot density, map/terrain, time, weather / drill, targets).
    // One row: name | [-] value [+] (cycle rows use a single
    // value button that advances on click).
    auto stepperRow = [&](const std::string& id,
                          const std::string& name,
                          const std::string& value,
                          Node::Callback down, Node::Callback up) {
        auto line = row(id, 10.0f);
        line->align = Align::Center;
        auto nameLabel = label(id + "_name", name, 17.0f);
        nameLabel->size = {210, 0};
        line->add(nameLabel);
        auto minus = button(id + "_down", "-", std::move(down));
        minus->size = {44, 34};
        line->add(minus);
        auto valueLabel = label(id + "_value", value, 17.0f,
                                accent(), TextAlign::Center);
        valueLabel->size = {170, 0};
        line->add(valueLabel);
        auto plus = button(id + "_up", "+", std::move(up));
        plus->size = {44, 34};
        line->add(plus);
        sheet->add(line);
    };
    auto cycleRow = [&](const std::string& id,
                        const std::string& name,
                        const std::string& value,
                        Node::Callback onClick) {
        auto line = row(id, 10.0f);
        line->align = Align::Center;
        auto nameLabel = label(id + "_name", name, 17.0f);
        nameLabel->size = {210, 0};
        line->add(nameLabel);
        auto valueButton = button(id + "_value", value,
                                  std::move(onClick));
        valueButton->size = {278, 34};
        line->add(valueButton);
        sheet->add(line);
    };
    if (selection_.mode == PlayMode::Custom) {
        const auto& custom = selection_.custom;
        sheet->add(label("custom_title", "CUSTOM MATCH", 20.0f,
                         accent()));
        stepperRow("custom_bots", "Bots",
                   std::to_string(custom.botCount),
                   [this](Node&) { stepCustomBotCount(-1); },
                   [this](Node&) { stepCustomBotCount(1); });
        cycleRow("custom_bot_skill", "Bot Difficulty",
                 ne::game::BotSkillName(custom.botSkill),
                 [this](Node&) { cycleCustomBotSkill(); });
        stepperRow("custom_zone", "Zone Speed",
                   custom.ZoneSpeedLabel(),
                   [this](Node&) { stepCustomZoneSpeed(-1); },
                   [this](Node&) { stepCustomZoneSpeed(1); });
        stepperRow("custom_loot", "Loot Density",
                   custom.LootDensityLabel(),
                   [this](Node&) { stepCustomLootDensity(-1); },
                   [this](Node&) { stepCustomLootDensity(1); });
        cycleRow("custom_map", "Map / Terrain",
                 ne::game::MapTerrainName(custom.mapTerrain),
                 [this](Node&) { cycleCustomMapTerrain(); });
        stepperRow("custom_time", "Time of Day", custom.TimeLabel(),
                   [this](Node&) { stepCustomTimeOfDay(-1); },
                   [this](Node&) { stepCustomTimeOfDay(1); });
        cycleRow("custom_weather", "Weather",
                 ne::game::WeatherName(custom.weather),
                 [this](Node&) { cycleCustomWeather(); });
        cycleRow("custom_damage_numbers", "Damage Numbers",
                 custom.damageNumbers ? "ON" : "OFF",
                 [this](Node&) { toggleDamageNumbers(); });
        sheet->add(label("custom_summary", custom.Summary(), 14.0f,
                         Color::hex(0x9aa3b2)));
    } else if (selection_.mode == PlayMode::Training) {
        const auto& training = selection_.training;
        sheet->add(label("training_title", "FIRING RANGE", 20.0f,
                         accent()));
        cycleRow("training_drill", "Aim Trainer Drill",
                 ne::game::TrainingDrillName(training.drill),
                 [this](Node&) { cycleTrainingDrill(); });
        stepperRow("training_targets", "Targets",
                   std::to_string(training.targetCount),
                   [this](Node&) { stepTrainingTargetCount(-1); },
                   [this](Node&) { stepTrainingTargetCount(1); });
        cycleRow("training_damage_numbers", "Damage Numbers",
                 training.damageNumbers ? "ON" : "OFF",
                 [this](Node&) { toggleDamageNumbers(); });
        sheet->add(label(
            "training_note",
            "Static / moving / pop-up targets, bullseye = headshot "
            "bonus. No zone, no bots, ammo refills.",
            14.0f, Color::hex(0x9aa3b2)));
    }

    if (selection_.mode == PlayMode::Horde) {
        sheet->add(label("horde_title", "Horde", 20.0f, accent()));
        sheet->add(label(
            "horde_rules",
            "Endless escalating waves (brute every 5th). Cash per "
            "kill, shop between waves: arrows select, Enter buys, "
            "B ready. Downed teammates can be revived; dead return "
            "at the shop. Solo or LAN host - joiners spawn in.",
            14.0f, Color::hex(0x9aa3b2)));
    }
    if (isArcadePlayMode(selection_.mode)) {
        const auto& arcade = selection_.arcade;
        const ne::game::ModeKind kind = playModeKind(selection_.mode);
        sheet->add(label("arcade_title",
                         ne::game::ModeKindName(kind), 20.0f,
                         accent()));
        sheet->add(label("arcade_rules",
                         ne::game::ModeDescription(kind), 14.0f,
                         Color::hex(0x9aa3b2)));
        const bool teamMode = selection_.mode == PlayMode::TeamDeathmatch ||
                              selection_.mode == PlayMode::Domination;
        stepperRow("arcade_players",
                   teamMode ? "Team Size" : "Players",
                   teamMode
                       ? std::to_string(arcade.teamSize) + "v" +
                             std::to_string(arcade.teamSize)
                       : std::to_string(arcade.RosterSize(kind)),
                   [this](Node&) { stepArcadePlayers(-1); },
                   [this](Node&) { stepArcadePlayers(1); });
        if (teamMode)
            stepperRow("arcade_score", "Score Limit",
                       std::to_string(arcade.scoreLimit),
                       [this](Node&) { stepArcadeScoreLimit(-1); },
                       [this](Node&) { stepArcadeScoreLimit(1); });
        stepperRow("arcade_time", "Time Limit",
                   formatClock(arcade.timeLimitSec),
                   [this](Node&) { stepArcadeTimeLimit(-1); },
                   [this](Node&) { stepArcadeTimeLimit(1); });
        sheet->add(label("arcade_summary", arcade.Summary(kind),
                         14.0f, Color::hex(0x9aa3b2)));
    }

    auto actions = row("play_actions", 10.0f);
    actions->add(bigButton("start", "START", [this](Node&) { pressPlay(); }, true));
    actions->add(bigButton("play_back", "Back",
                           [this](Node&) { setScreen(Screen::Showcase); }));
    sheet->add(actions);
    root->add(sheet);
    return root;
}

Node::Ptr Lobby::buildMatchmakingUi() {
    auto root = buildShowcaseUi(false);
    auto sheet = panel("queue_sheet", panelColor(), 6.0f);
    sheet->anchor = Anchor::Center;
    sheet->size = {480, 0};
    sheet->layout = Layout::Column;
    sheet->padding = Edges(22);
    sheet->spacing = 10.0f;
    sheet->align = Align::Center;

    if (screen_ == Screen::Loading) {
        sheet->add(label("queue_title", "MATCH FOUND", 28.0f, accent(),
                         TextAlign::Center));
        sheet->add(label("queue_status", matchmaking_.statusText, 18.0f,
                         kWhite, TextAlign::Center));
    } else {
        sheet->add(label("queue_title", "MATCHMAKING", 28.0f, kWhite,
                         TextAlign::Center));
        const MapInfo* queueMap = selectedMap();
        std::string line = std::string(playModeName(selection_.mode)) + " - " +
                           (queueMap ? queueMap->name
                                     : selection_.mapId) +
                           (selection_.terrainSeed
                                ? " seed " +
                                      std::to_string(
                                          selection_.terrainSeed)
                                : std::string()) +
                           " - " +
                           (selection_.perspective == Perspective::ThirdPerson
                                ? "TPP" : "FPP");
        if (isArcadePlayMode(selection_.mode))
            line += " - " +
                    selection_.arcade.Summary(
                        playModeKind(selection_.mode));
        else if (selection_.mode == PlayMode::Custom)
            line += " - " + selection_.custom.Summary();
        else if (selection_.mode == PlayMode::Training)
            line += std::string(" - ") +
                    ne::game::TrainingDrillName(
                        selection_.training.drill) +
                    " drill, " +
                    std::to_string(selection_.training.targetCount) +
                    " targets";
        sheet->add(label("queue_mode", line, 18.0f, Color::hex(0xd8dde6),
                         TextAlign::Center));
        sheet->add(label("queue_clock", formatClock(matchmaking_.searchSeconds),
                         40.0f, accent(), TextAlign::Center));
        std::string estimate = "Estimated " +
                               formatClock(matchmaking_.estimatedSeconds);
        if (matchmaking_.playersInQueue > 0)
            estimate += "  |  " + std::to_string(matchmaking_.playersInQueue) +
                        " in queue";
        sheet->add(label("queue_estimate", estimate, 16.0f,
                         Color::hex(0x9aa3b2), TextAlign::Center));
        sheet->add(bigButton("queue_cancel", "CANCEL",
                             [this](Node&) { cancelMatchmaking(); }));
    }
    root->add(sheet);
    return root;
}

Node::Ptr Lobby::buildSimpleUi(const std::string& title) {
    auto root = buildShowcaseUi(false);
    auto sheet = panel("simple_sheet", panelColor(), 6.0f);
    sheet->anchor = Anchor::Center;
    sheet->size = {520, 0};
    sheet->layout = Layout::Column;
    sheet->padding = Edges(22);
    sheet->spacing = 12.0f;
    sheet->add(label("simple_title", title, 28.0f));
    sheet->add(bigButton("simple_back", "Back",
                         [this](Node&) { setScreen(Screen::Showcase); }));
    root->add(sheet);
    return root;
}

Node::Ptr Lobby::buildSettingsUi() {
    auto root = buildShowcaseUi(false);
    auto sheet = panel("settings_sheet", panelColor(), 6.0f);
    sheet->anchor = Anchor::Center;
    sheet->size = {620, 0};
    sheet->layout = Layout::Column;
    sheet->padding = Edges(22);
    sheet->spacing = 8.0f;
    sheet->add(label("settings_title", "SETTINGS", 28.0f));

    auto fmt = [](const char* pattern, double v) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), pattern, v);
        return std::string(buf);
    };
    // One row: name | [-] value [+]. Buttons fire settingsChanged,
    // host persists to Config and applies live.
    auto sliderRow = [&](const std::string& id, const std::string& name,
                         const std::string& value,
                         Node::Callback down, Node::Callback up) {
        auto line = row("set_" + id, 10.0f);
        line->align = Align::Center;
        auto nameLabel = label("set_" + id + "_name", name, 18.0f);
        nameLabel->size = {240, 0};
        line->add(nameLabel);
        auto minus = button("set_" + id + "_down", "-", std::move(down));
        minus->size = {44, 36};
        line->add(minus);
        auto valueLabel = label("set_" + id + "_value", value, 18.0f,
                                accent(), TextAlign::Center);
        valueLabel->size = {120, 0};
        line->add(valueLabel);
        auto plus = button("set_" + id + "_up", "+", std::move(up));
        plus->size = {44, 36};
        line->add(plus);
        sheet->add(line);
    };
    auto pct = [&](float v) { return fmt("%.0f%%", v * 100.0); };

    sliderRow("sens", "Mouse Sensitivity",
              fmt("%.2f", settings_.mouseSensitivity),
              [this](Node&) { settings_.mouseSensitivity -= 0.01f; settingsChanged(); },
              [this](Node&) { settings_.mouseSensitivity += 0.01f; settingsChanged(); });
    sliderRow("fov", "Field of View", fmt("%.0f", settings_.fov),
              [this](Node&) { settings_.fov -= 1.0f; settingsChanged(); },
              [this](Node&) { settings_.fov += 1.0f; settingsChanged(); });
    sliderRow("master", "Master Volume", pct(settings_.masterVolume),
              [this](Node&) { settings_.masterVolume -= 0.05f; settingsChanged(); },
              [this](Node&) { settings_.masterVolume += 0.05f; settingsChanged(); });
    sliderRow("music", "Music Volume", pct(settings_.musicVolume),
              [this](Node&) { settings_.musicVolume -= 0.05f; settingsChanged(); },
              [this](Node&) { settings_.musicVolume += 0.05f; settingsChanged(); });
    sliderRow("sfx", "Effects Volume", pct(settings_.sfxVolume),
              [this](Node&) { settings_.sfxVolume -= 0.05f; settingsChanged(); },
              [this](Node&) { settings_.sfxVolume += 0.05f; settingsChanged(); });
    sliderRow("weapons", "Weapons Volume", pct(settings_.weaponsVolume),
              [this](Node&) { settings_.weaponsVolume -= 0.05f; settingsChanged(); },
              [this](Node&) { settings_.weaponsVolume += 0.05f; settingsChanged(); });
    sliderRow("ui", "UI Volume", pct(settings_.uiVolume),
              [this](Node&) { settings_.uiVolume -= 0.05f; settingsChanged(); },
              [this](Node&) { settings_.uiVolume += 0.05f; settingsChanged(); });
    // Preset row: applying a preset overwrites every graphics row
    // below (host applies live). From Custom, - lands on Ultra and
    // + wraps to Low, so the row never gets stuck.
    auto presetStep = [this](int dir) {
        int q = settings_.quality;
        int next = q >= 4 ? (dir < 0 ? 3 : 0)
                          : std::clamp(q + dir, 0, 3);
        settings_.applyQualityPreset(next);
        settingsChanged();
    };
    sliderRow("quality", "Graphics Quality", qualityName(settings_.quality),
              [presetStep](Node&) { presetStep(-1); },
              [presetStep](Node&) { presetStep(+1); });
    // Individual rows: any edit marks the preset Custom.
    auto& gfx = settings_.graphics;
    sliderRow("shadow", "Shadow Quality",
              ne::ShadowQualityName(gfx.shadowQuality),
              [this](Node&) { settings_.graphics.shadowQuality -= 1;
                               settings_.markGraphicsCustom();
                               settingsChanged(); },
              [this](Node&) { settings_.graphics.shadowQuality += 1;
                               settings_.markGraphicsCustom();
                               settingsChanged(); });
    sliderRow("ssao", "SSAO / Contact Shadows", ne::SsaoName(gfx.ssao),
              [this](Node&) { settings_.graphics.ssao -= 1;
                               settings_.markGraphicsCustom();
                               settingsChanged(); },
              [this](Node&) { settings_.graphics.ssao += 1;
                               settings_.markGraphicsCustom();
                               settingsChanged(); });
    sliderRow("bloomIntensity", "Bloom Intensity", pct(gfx.bloomIntensity),
              [this](Node&) { settings_.graphics.bloomIntensity -= 0.05f;
                               settings_.markGraphicsCustom();
                               settingsChanged(); },
              [this](Node&) { settings_.graphics.bloomIntensity += 0.05f;
                               settings_.markGraphicsCustom();
                               settingsChanged(); });
    sliderRow("motionBlurStrength", "Motion Blur Strength",
              pct(gfx.motionBlurStrength),
              [this](Node&) { settings_.graphics.motionBlurStrength -= 0.05f;
                               settings_.markGraphicsCustom();
                               settingsChanged(); },
              [this](Node&) { settings_.graphics.motionBlurStrength += 0.05f;
                               settings_.markGraphicsCustom();
                               settingsChanged(); });
    sliderRow("resScale", "Resolution Scale", pct(gfx.resolutionScale),
              [this](Node&) { settings_.graphics.resolutionScale -= 0.05f;
                               settings_.markGraphicsCustom();
                               settingsChanged(); },
              [this](Node&) { settings_.graphics.resolutionScale += 0.05f;
                               settings_.markGraphicsCustom();
                               settingsChanged(); });

    auto toggles = row("set_toggles", 10.0f);
    auto fs = button("set_fullscreen",
                     std::string("Fullscreen: ") +
                         (settings_.fullscreen ? "ON" : "OFF"),
                     [this](Node&) {
                         settings_.fullscreen = !settings_.fullscreen;
                         settingsChanged();
                     });
    fs->size = {220, 40};
    toggles->add(fs);
    auto vs = button("set_vsync",
                     std::string("VSync: ") + (settings_.vsync ? "ON" : "OFF"),
                     [this](Node&) {
                         settings_.vsync = !settings_.vsync;
                         settingsChanged();
                     });
    vs->size = {220, 40};
    toggles->add(vs);
    sheet->add(toggles);
    auto toggles2 = row("set_toggles2", 10.0f);
    auto toggleBtn = [&](const std::string& id, const std::string& name,
                         bool on, Node::Callback cb) {
        auto b = button(id, name + (on ? ": ON" : ": OFF"), std::move(cb));
        b->size = {220, 40};
        toggles2->add(b);
    };
    toggleBtn("set_bloom", "Bloom", gfx.bloom, [this](Node&) {
        settings_.graphics.bloom = !settings_.graphics.bloom;
        settings_.markGraphicsCustom();
        settingsChanged();
    });
    toggleBtn("set_motionBlur", "Motion Blur", gfx.motionBlur,
              [this](Node&) {
                  settings_.graphics.motionBlur =
                      !settings_.graphics.motionBlur;
                  settings_.markGraphicsCustom();
                  settingsChanged();
              });
    sheet->add(toggles2);
    auto toggles3 = row("set_toggles3", 10.0f);
    auto fpsBtn = button(
        "set_frameStats",
        std::string("FPS Overlay (F4): ") +
            (gfx.showFrameStats ? "ON" : "OFF"),
        [this](Node&) {
            settings_.graphics.showFrameStats =
                !settings_.graphics.showFrameStats;
            settingsChanged(); // pref, not quality: stays on preset
        });
    fpsBtn->size = {300, 40};
    toggles3->add(fpsBtn);
    sheet->add(toggles3);
    sheet->add(label("settings_note",
                     "Graphics + FOV apply live. MSAA: next launch.",
                     14.0f, Color::hex(0x9aa3b2)));
    sheet->add(bigButton("settings_back", "Back",
                         [this](Node&) { setScreen(Screen::Showcase); }));
    root->add(sheet);
    return root;
}

Node::Ptr Lobby::buildResultsUi() {
    auto root = buildShowcaseUi(false);
    auto sheet = panel("results_sheet", panelColor(), 6.0f);
    sheet->anchor = Anchor::Center;
    sheet->size = {680, 0};
    sheet->layout = Layout::Column;
    sheet->padding = Edges(26);
    sheet->spacing = 8.0f;

    const auto& r = lastResults_;
    sheet->add(label("results_title",
                     r.valid ? r.Headline() : "MATCH RESULTS", 34.0f,
                     accent(), TextAlign::Center));
    if (r.quitEarly)
        sheet->add(label("results_quit", "LEFT MATCH EARLY", 15.0f,
                         Color::hex(0x9aa3b2), TextAlign::Center));
    if (r.recap.valid) {
        for (const std::string& line : r.recap.Lines())
            sheet->add(label("results_recap", line, 18.0f,
                             Color::hex(0xe5484d), TextAlign::Center));
    }
    for (const std::string& line : r.StatLines()) {
        if (line == r.Headline()) continue; // already the title
        sheet->add(label("results_stat", line, 20.0f, kWhite,
                         TextAlign::Center));
    }
    if (!r.squad.empty()) {
        sheet->add(label("results_squad_title",
                         r.modeName.empty() ? "SQUAD" : "SCOREBOARD",
                         16.0f, Color::hex(0x9aa3b2)));
        for (const std::string& line : r.SquadLines())
            sheet->add(label("results_squad_row", line, 18.0f));
    }
    sheet->add(label("results_rewards_title", "REWARDS", 16.0f,
                     Color::hex(0x9aa3b2)));
    for (const std::string& line : r.rewards.Lines())
        sheet->add(label("results_reward_row", line, 18.0f, accent()));
    if (r.levelsGained > 0)
        sheet->add(label("results_levelup",
                         "LEVEL UP! NOW LV. " +
                             std::to_string(profile_.level),
                         20.0f, accent(), TextAlign::Center));
    if (lastProgressionUpdate_.applied) {
        const auto& up = lastProgressionUpdate_;
        if (up.ranked) {
            char buf[128];
            std::snprintf(buf, sizeof(buf), "RANKED %+d RP  ->  %s (%d RP)%s",
                          up.rankedDelta.pointsAfter -
                              up.rankedDelta.pointsBefore,
                          leagueLabel(up.rankedDelta.pointsAfter).c_str(),
                          up.rankedDelta.pointsAfter,
                          up.rankedDelta.promoted ? "  PROMOTED"
                          : up.rankedDelta.demoted ? "  DEMOTED" : "");
            sheet->add(label("results_ranked", buf, 18.0f,
                             Color::hex(leagueColor(leagueForPoints(
                                 up.rankedDelta.pointsAfter))),
                             TextAlign::Center));
        }
        if (up.passXpGained > 0)
            sheet->add(label(
                "results_pass",
                "SEASON PASS +" + std::to_string(up.passXpGained) +
                    " XP  (tier " +
                    std::to_string(progression_.pass.tier()) + ")",
                16.0f, Color::hex(0xd8dde6), TextAlign::Center));
        for (const std::string& id : up.missionsCompleted)
            sheet->add(label("results_mission",
                             "MISSION COMPLETE: " + id +
                                 " - claim it in Missions",
                             16.0f, accent(), TextAlign::Center));
    }
    sheet->add(label("results_balance",
                     "BP BALANCE " +
                         formatCount(inventory_.currency("bp")) +
                         "   |   LV. " + std::to_string(profile_.level) +
                         "  XP " + std::to_string(profile_.xp) + "/" +
                         std::to_string(profile_.xpForNextLevel),
                     15.0f, Color::hex(0x9aa3b2), TextAlign::Center));
    auto buttons = row("results_buttons", 12.0f);
    buttons->add(bigButton("results_lobby", "BACK TO LOBBY",
                           [this](Node&) {
                               setScreen(Screen::Showcase);
                           },
                           true));
    buttons->add(bigButton("results_again", "PLAY AGAIN",
                           [this](Node&) {
                               setScreen(Screen::PlaySelect);
                           }));
    sheet->add(buttons);
    root->add(sheet);
    return root;
}

Node::Ptr Lobby::buildMissionsUi() {
    auto root = buildShowcaseUi(false);
    auto sheet = panel("missions_sheet", panelColor(), 6.0f);
    sheet->anchor = Anchor::CenterLeft;
    sheet->offset = {40, 0};
    sheet->size = {820, 900};
    sheet->layout = Layout::Column;
    sheet->padding = Edges(18);
    sheet->spacing = 8.0f;
    sheet->add(label("missions_title", "MISSIONS", 26.0f));
    if (!progressionMessage_.empty())
        sheet->add(label("missions_message", progressionMessage_, 15.0f,
                         accent()));

    const std::int64_t now = clockNow();
    for (MissionCadence cadence :
         {MissionCadence::Daily, MissionCadence::Weekly}) {
        const bool daily = cadence == MissionCadence::Daily;
        const std::int64_t period =
            daily ? progression_.dailyPeriod : progression_.weeklyPeriod;
        std::string header = daily ? "DAILY" : "WEEKLY";
        header += "  -  resets in " +
                  formatDuration(daily ? secondsUntilDailyReset(now)
                                       : secondsUntilWeeklyReset(now));
        sheet->add(label(daily ? "missions_daily_title"
                               : "missions_weekly_title",
                         header, 18.0f, accent()));
        if (period < 0) continue;
        for (const MissionDef& def : missionsFor(cadence, period)) {
            MissionState state = progression_.missionState(def.id);
            auto line = row("mission_" + def.id, 10.0f);
            line->align = Align::Center;
            auto title = label("mission_title", def.title, 16.0f);
            title->size = {300, 0};
            line->add(title);
            float fraction = def.target > 0
                                 ? float(state.progress) / float(def.target)
                                 : 1.0f;
            line->add(progressBar("mission_bar_" + def.id, fraction, 150,
                                  state.complete(def)
                                      ? Color::hex(0x5da85d)
                                      : accent()));
            auto progress = label(
                "mission_progress",
                std::to_string(state.progress) + "/" +
                    std::to_string(def.target),
                15.0f, Color::hex(0xd8dde6));
            progress->size = {90, 0};
            line->add(progress);
            auto reward = label("mission_reward",
                                "+" + std::to_string(def.rewardBp) +
                                    " BP  +" +
                                    std::to_string(def.rewardPassXp) +
                                    " pass XP",
                                14.0f, Color::hex(0x9aa3b2));
            reward->size = {170, 0};
            line->add(reward);
            std::string id = def.id;
            auto claim = button(
                "claim_" + def.id,
                state.claimed ? "Claimed" : "Claim",
                [this, id](Node&) { claimMission(id); });
            claim->size = {110, 38};
            claim->enabled = state.claimable(def);
            if (state.claimable(def)) claim->style.background = accent();
            line->add(claim);
            sheet->add(line);
        }
    }
    auto actions = row("missions_actions", 8.0f);
    actions->add(bigButton("missions_pass", "Season Pass",
                           [this](Node&) { setScreen(Screen::SeasonPass); }));
    actions->add(bigButton("missions_back", "Back",
                           [this](Node&) { setScreen(Screen::Showcase); }));
    sheet->add(actions);
    root->add(sheet);
    return root;
}

Node::Ptr Lobby::buildSeasonPassUi() {
    auto root = buildShowcaseUi(false);
    auto sheet = panel("pass_sheet", panelColor(), 6.0f);
    sheet->anchor = Anchor::CenterLeft;
    sheet->offset = {40, 0};
    sheet->size = {900, 940};
    sheet->layout = Layout::Column;
    sheet->padding = Edges(18);
    sheet->spacing = 8.0f;

    const SeasonInfo season = progression_.season();
    const PassState& pass = progression_.pass;
    sheet->add(label("pass_title",
                     "SEASON PASS  -  " + season.name(), 26.0f));
    sheet->add(label(
        "pass_status",
        "Tier " + std::to_string(pass.tier()) + "/" +
            std::to_string(kPassTiers) + "   " +
            std::to_string(pass.xpIntoTier()) + "/" +
            std::to_string(kPassXpPerTier) + " XP   |   " +
            std::to_string(season.daysRemaining(clockNow())) +
            " days left   |   " +
            (pass.premium ? "PREMIUM ACTIVE" : "Free track"),
        16.0f, Color::hex(0xd8dde6)));
    sheet->add(progressBar(
        "pass_bar",
        float(pass.xpIntoTier()) / float(kPassXpPerTier), 500, accent()));
    if (!progressionMessage_.empty())
        sheet->add(label("pass_message", progressionMessage_, 15.0f,
                         accent()));
    if (!pass.premium) {
        auto buy = bigButton(
            "pass_buy",
            "Unlock Premium - " +
                std::to_string(kPassPremiumPriceGcoin) + " G",
            [this](Node&) { buySeasonPass(); }, true);
        buy->size = {340, 44};
        sheet->add(buy);
    }
    if (pass.claimableCount() > 0) {
        auto claimAll = button("pass_claim_all",
                               "Claim all (" +
                                   std::to_string(pass.claimableCount()) +
                                   ")",
                               [this](Node&) {
                                   // Snapshot first: claiming mutates
                                   // the masks (and the message line).
                                   std::vector<std::pair<int, bool>> due;
                                   for (int t = 1; t <= kPassTiers; ++t) {
                                       if (progression_.pass.claimable(t, false))
                                           due.push_back({t, false});
                                       if (progression_.pass.claimable(t, true))
                                           due.push_back({t, true});
                                   }
                                   for (auto [t, premium] : due)
                                       claimPassTier(t, premium);
                               });
        claimAll->size = {220, 40};
        claimAll->style.background = accent();
        sheet->add(claimAll);
    }

    // Window of tiers around the current one (all 50 never fit).
    const int first = std::max(1, pass.tier() - 2);
    const int last = std::min(kPassTiers, first + 9);
    for (int tier = first; tier <= last; ++tier) {
        auto line = row("pass_tier_" + std::to_string(tier), 10.0f);
        line->align = Align::Center;
        auto name = label("pass_tier_name",
                          "Tier " + std::to_string(tier), 16.0f,
                          tier <= pass.tier() ? kWhite
                                              : Color::hex(0x6b7280));
        name->size = {90, 0};
        line->add(name);
        for (bool premiumTrack : {false, true}) {
            PassReward reward = passReward(tier, premiumTrack);
            auto rewardLabel = label(
                premiumTrack ? "pass_premium_reward" : "pass_free_reward",
                std::string(premiumTrack ? "Premium: " : "Free: ") +
                    reward.label,
                14.0f,
                premiumTrack ? accent() : Color::hex(0xd8dde6));
            rewardLabel->size = {230, 0};
            line->add(rewardLabel);
            auto claim = button(
                std::string(premiumTrack ? "pass_premium_" : "pass_free_") +
                    std::to_string(tier),
                pass.claimed(tier, premiumTrack) ? "Claimed" : "Claim",
                [this, tier, premiumTrack](Node&) {
                    claimPassTier(tier, premiumTrack);
                });
            claim->size = {100, 36};
            claim->enabled = pass.claimable(tier, premiumTrack);
            if (pass.claimable(tier, premiumTrack))
                claim->style.background = accent();
            line->add(claim);
        }
        sheet->add(line);
    }
    sheet->add(label("pass_hint",
                     "Earn pass XP from matches and missions. Premium "
                     "rewards unlock retroactively for tiers reached.",
                     14.0f, Color::hex(0x9aa3b2)));
    auto actions = row("pass_actions", 8.0f);
    actions->add(bigButton("pass_missions", "Missions",
                           [this](Node&) { setScreen(Screen::Missions); }));
    actions->add(bigButton("pass_back", "Back",
                           [this](Node&) { setScreen(Screen::Showcase); }));
    sheet->add(actions);
    root->add(sheet);
    return root;
}

Node::Ptr Lobby::buildRankedUi() {
    auto root = buildShowcaseUi(false);
    auto sheet = panel("ranked_sheet", panelColor(), 6.0f);
    sheet->anchor = Anchor::Center;
    sheet->size = {680, 0};
    sheet->layout = Layout::Column;
    sheet->padding = Edges(22);
    sheet->spacing = 8.0f;

    const RankedState& ranked = progression_.ranked;
    const LeagueInfo info = leagueInfo(ranked.points);
    const SeasonInfo season = progression_.season();
    sheet->add(label("ranked_title", "RANKED  -  " + season.name(),
                     26.0f));
    sheet->add(label("ranked_league", leagueLabel(ranked.points), 40.0f,
                     Color::hex(leagueColor(info.league)),
                     TextAlign::Center));
    std::string pointsLine = std::to_string(ranked.points) + " RP";
    if (info.hasNext)
        pointsLine += "   |   " +
                      std::to_string(info.pointsToNextLeague) +
                      " RP to " + leagueName(info.nextLeague);
    if (ranked.lastDelta != 0) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "   |   last match %+d RP",
                      ranked.lastDelta);
        pointsLine += buf;
    }
    sheet->add(label("ranked_points", pointsLine, 17.0f,
                     Color::hex(0xd8dde6), TextAlign::Center));
    sheet->add(progressBar("ranked_bar", info.fractionToNext, 560,
                           Color::hex(leagueColor(info.league))));
    sheet->add(label(
        "ranked_season",
        std::to_string(season.daysRemaining(clockNow())) +
            " days left this season   |   season best " +
            leagueLabel(ranked.seasonBestPoints) + " (" +
            std::to_string(ranked.seasonBestPoints) + " RP)" +
            (progression_.prevSeasonId > 0
                 ? "   |   last season " +
                       leagueLabel(progression_.prevSeasonPoints)
                 : ""),
        15.0f, Color::hex(0x9aa3b2), TextAlign::Center));
    sheet->add(label(
        "ranked_stats",
        "Ranked matches " + std::to_string(ranked.matches) +
            "   Wins " + std::to_string(ranked.wins) + "   Top 10 " +
            std::to_string(ranked.top10s) + "   Kills " +
            std::to_string(ranked.kills),
        16.0f, kWhite, TextAlign::Center));
    if (!progressionMessage_.empty())
        sheet->add(label("ranked_message", progressionMessage_, 15.0f,
                         accent(), TextAlign::Center));

    // The ladder, current league highlighted.
    for (int i = kLeagueCount - 1; i >= 0; --i) {
        League league = League(i);
        bool current = league == info.league;
        auto line = row(std::string("ladder_") + leagueName(league), 12.0f);
        auto name = label("ladder_name",
                          std::string(current ? "> " : "  ") +
                              leagueName(league),
                          16.0f, Color::hex(leagueColor(league)));
        name->size = {220, 0};
        line->add(name);
        line->add(label("ladder_points",
                        std::to_string(kLeagueThresholds[i]) + " RP  |  " +
                            "season reward " +
                            formatCount(seasonRewardBp(league)) + " BP",
                        15.0f,
                        current ? kWhite : Color::hex(0x9aa3b2)));
        sheet->add(line);
    }
    sheet->add(label("ranked_hint",
                     "Placement, kills and damage move your points. "
                     "Turn Ranked on in PLAY to queue ranked.",
                     14.0f, Color::hex(0x9aa3b2)));
    auto actions = row("ranked_actions", 8.0f);
    auto toggle = bigButton(
        "ranked_toggle",
        std::string("Ranked queue: ") + (selection_.ranked ? "ON" : "OFF"),
        [this](Node&) {
            setRanked(!selection_.ranked);
            uiDirty_ = true;
        },
        selection_.ranked);
    actions->add(toggle);
    actions->add(bigButton("ranked_back", "Back",
                           [this](Node&) { setScreen(Screen::Showcase); }));
    sheet->add(actions);
    root->add(sheet);
    return root;
}

Node::Ptr Lobby::buildServerBrowserUi() {
    auto root = buildShowcaseUi(false);
    auto sheet = panel("servers_sheet", panelColor(), 6.0f);
    sheet->anchor = Anchor::CenterLeft;
    sheet->offset = {40, 0};
    sheet->size = {780, 0};
    sheet->layout = Layout::Column;
    sheet->padding = Edges(20);
    sheet->spacing = 10.0f;

    sheet->add(label("servers_title", "LAN SERVERS", 28.0f));
    sheet->add(label("servers_status", serverBrowserStatus_, 15.0f,
                     Color::hex(0x9aa3b2)));

    auto header = row("servers_header", 10.0f);
    auto headerCell = [&](const char* id, const char* text, float w) {
        auto cell = label(id, text, 14.0f, accent());
        cell->size = {w, 0};
        header->add(cell);
    };
    headerCell("servers_h_name", "SERVER", 240);
    headerCell("servers_h_map", "MAP", 170);
    headerCell("servers_h_players", "PLAYERS", 90);
    headerCell("servers_h_ping", "PING", 80);
    headerCell("servers_h_addr", "ADDRESS", 160);
    sheet->add(header);

    if (serverEntries_.empty()) {
        sheet->add(label("servers_empty",
                         "No servers found yet. A friend hosts with "
                         "HOST GAME (or -set net.mode host + PLAY), "
                         "then Refresh here.",
                         16.0f, Color::hex(0x9aa3b2)));
    }
    // Cap rows so the sheet stays on screen; the list is sorted
    // best-first, so the top rows are the ones worth joining.
    const int kMaxRows = 10;
    int rows = std::min(int(serverEntries_.size()), kMaxRows);
    for (int i = 0; i < rows; ++i) {
        const ServerBrowserEntry& entry = serverEntries_[size_t(i)];
        std::string name = entry.name;
        if (!entry.compatible) name += "  [version mismatch]";
        else if (entry.full()) name += "  [FULL]";
        else if (entry.password) name += "  [password]";
        if (entry.modCount > 0)
            name += entry.modMismatch
                        ? "  [MOD MISMATCH x" +
                              std::to_string(entry.modCount) + "]"
                        : "  [mods x" +
                              std::to_string(entry.modCount) + "]";
        std::string ping = entry.pingMs < 0
                               ? "-"
                               : std::to_string(entry.pingMs) + " ms";
        std::string text = name + "    " + entry.map + "    " +
                           std::to_string(entry.players) + "/" +
                           std::to_string(entry.maxPlayers) + "    " +
                           ping + "    " + entry.addressText();
        auto rowButton = button(
            "server_row_" + std::to_string(i), text,
            [this, i](Node&) {
                if (selectedServer_ == i) joinSelectedServer();
                else selectServer(i);
            });
        rowButton->size = {740, 38};
        rowButton->style.fontSize = 16.0f;
        rowButton->style.textAlign = TextAlign::Left;
        if (i == selectedServer_) {
            rowButton->style.background = panelLight();
            rowButton->style.borderWidth = 2.0f;
            rowButton->style.borderColor = accent();
        }
        if (!entry.joinable())
            rowButton->style.textColor = Color::hex(0x6b7280);
        sheet->add(rowButton);
    }
    if (int(serverEntries_.size()) > rows)
        sheet->add(label("servers_more",
                         "+ " +
                             std::to_string(int(serverEntries_.size()) -
                                            rows) +
                             " more (showing best " +
                             std::to_string(rows) + ")",
                         14.0f, Color::hex(0x9aa3b2)));
    sheet->add(label("servers_hint",
                     "Click a server to select, click again (or JOIN) "
                     "to connect. [MOD MISMATCH] = the host runs "
                     "different mods than you; joining warns with "
                     "the exact list.",
                     13.0f, Color::hex(0x6b7280)));

    auto actions = row("servers_actions", 10.0f);
    const ServerBrowserEntry* sel = selectedServer();
    auto join = bigButton("servers_join", "JOIN",
                          [this](Node&) { joinSelectedServer(); },
                          true);
    join->enabled = sel && sel->joinable();
    actions->add(join);
    actions->add(bigButton("servers_refresh", "Refresh",
                           [this](Node&) { refreshServers(); }));
    actions->add(bigButton("servers_host", "HOST GAME",
                           [this](Node&) { hostServer(); }));
    actions->add(bigButton("servers_back", "Back",
                           [this](Node&) {
                               setScreen(Screen::Showcase);
                           }));
    sheet->add(actions);
    root->add(sheet);
    return root;
}


// ---- Replay theater ---------------------------------------------------

void Lobby::refreshReplays() {
    std::string selectedPath;
    if (const auto* sel = selectedReplay()) selectedPath = sel->path;
    replays_ = ne::game::ListReplays(replayDir_);
    selectedReplay_ = -1;
    for (int i = 0; i < int(replays_.size()); ++i) {
        if (replays_[size_t(i)].path == selectedPath) {
            selectedReplay_ = i;
            break;
        }
    }
    if (selectedReplay_ < 0 && !replays_.empty()) selectedReplay_ = 0;
    theaterStatus_ =
        replays_.empty()
            ? "No saved replays yet - finish a match and it lands here"
            : std::to_string(replays_.size()) +
                  " saved replay(s), newest first";
    uiDirty_ = true;
}

const ne::game::ReplayLibraryEntry* Lobby::selectedReplay() const {
    if (selectedReplay_ < 0 ||
        selectedReplay_ >= int(replays_.size()))
        return nullptr;
    return &replays_[size_t(selectedReplay_)];
}

void Lobby::selectReplay(int index) {
    if (index < 0 || index >= int(replays_.size())) return;
    selectedReplay_ = index;
    uiDirty_ = true;
}

bool Lobby::playSelectedReplay() {
    const auto* entry = selectedReplay();
    if (!entry || !events_.onPlayReplay) return false;
    ne::game::ReplayLibraryEntry copy = *entry; // host may refresh
    events_.onPlayReplay(copy);
    return true;
}

bool Lobby::deleteSelectedReplay() {
    const auto* entry = selectedReplay();
    if (!entry) return false;
    std::string path = entry->path;
    if (!ne::game::DeleteReplayFile(path)) {
        theaterStatus_ = "Delete failed: " + path;
        uiDirty_ = true;
        return false;
    }
    refreshReplays();
    return true;
}

Node::Ptr Lobby::buildTheaterUi() {
    auto root = buildShowcaseUi(false);
    auto sheet = panel("theater_sheet", panelColor(), 6.0f);
    sheet->anchor = Anchor::CenterLeft;
    sheet->offset = {40, 0};
    sheet->size = {820, 0};
    sheet->layout = Layout::Column;
    sheet->padding = Edges(20);
    sheet->spacing = 10.0f;

    sheet->add(label("theater_title", "REPLAY THEATER", 28.0f));
    sheet->add(label("theater_status", theaterStatus_, 15.0f,
                     Color::hex(0x9aa3b2)));

    if (replays_.empty()) {
        sheet->add(label(
            "theater_empty",
            "Play a match to the end (win, squad wipe, or ESC out) "
            "and the full-match replay is saved here automatically.",
            16.0f, Color::hex(0x9aa3b2)));
    }
    const int kMaxRows = 9;
    int rows = std::min(int(replays_.size()), kMaxRows);
    for (int i = 0; i < rows; ++i) {
        const auto& entry = replays_[size_t(i)];
        const auto& meta = entry.meta;
        std::string text =
            ne::game::ReplayDateText(meta.recordedAtUnix) + "   " +
            (meta.mapName.empty() ? "unknown map" : meta.mapName) +
            "   " + meta.modeName + "   " + meta.SummaryLine();
        auto rowButton = button(
            "theater_row_" + std::to_string(i), text,
            [this, i](Node&) {
                if (selectedReplay_ == i) playSelectedReplay();
                else selectReplay(i);
            });
        rowButton->size = {780, 38};
        rowButton->style.fontSize = 16.0f;
        rowButton->style.textAlign = TextAlign::Left;
        if (i == selectedReplay_) {
            rowButton->style.background = panelLight();
            rowButton->style.borderWidth = 2.0f;
            rowButton->style.borderColor = accent();
        }
        sheet->add(rowButton);
    }
    if (int(replays_.size()) > rows)
        sheet->add(label("theater_more",
                         "+ " +
                             std::to_string(int(replays_.size()) - rows) +
                             " older replay(s) in " + replayDir_,
                         14.0f, Color::hex(0x9aa3b2)));
    if (const auto* sel = selectedReplay()) {
        char detail[256];
        std::snprintf(
            detail, sizeof(detail),
            "%s as %s - %d players - %.1f MB - click again or WATCH",
            sel->meta.modeName.c_str(), sel->meta.playerName.c_str(),
            sel->meta.totalPlayers,
            double(sel->fileSize) / (1024.0 * 1024.0));
        sheet->add(label("theater_detail", detail, 14.0f,
                         Color::hex(0x9aa3b2)));
    }
    sheet->add(label(
        "theater_hint",
        "In playback: Space pause, Left/Right seek, hold A/D or "
        "click timeline to scrub, Z/X speed, C camera, Q/E player, "
        "N next death, ESC back.",
        13.0f, Color::hex(0x6b7280)));

    auto actions = row("theater_actions", 10.0f);
    auto watch = bigButton("theater_watch", "WATCH",
                           [this](Node&) { playSelectedReplay(); },
                           true);
    watch->enabled = selectedReplay() != nullptr;
    actions->add(watch);
    auto del = bigButton("theater_delete", "Delete",
                         [this](Node&) { deleteSelectedReplay(); });
    del->enabled = selectedReplay() != nullptr;
    actions->add(del);
    actions->add(bigButton("theater_refresh", "Refresh",
                           [this](Node&) { refreshReplays(); }));
    actions->add(bigButton("theater_back", "Back", [this](Node&) {
        setScreen(Screen::Showcase);
    }));
    sheet->add(actions);
    root->add(sheet);
    return root;
}

// ---- Mods ------------------------------------------------------------------
//
// Data-only mods (mods/mods.h): the manager scans/validates/
// resolves; the lobby applies the merged content. Mod maps join
// (or replace, via replaces=) the PLAY cards, mod cosmetics join
// the catalog and are granted free, mod weapons stay in the
// manager registry for the host (loot-catalog overrides).

void Lobby::refreshMods() {
    std::string selectedId;
    if (const auto* sel = selectedMod()) selectedId = sel->manifest.id;
    mods_.Scan(modsDir_.empty() ? ne::mods::kDefaultModsDir : modsDir_);
    selectedMod_ = -1;
    for (int i = 0; i < int(mods_.mods().size()); ++i)
        if (mods_.mods()[size_t(i)].manifest.id == selectedId)
            selectedMod_ = i;
    if (selectedMod_ < 0 && !mods_.mods().empty()) selectedMod_ = 0;
    applyMods();
    uiDirty_ = true;
    if (events_.onModsChanged) events_.onModsChanged(mods_);
}

void Lobby::applyMods() {
    // Maps: base cards + mod maps (replace in place on id clash,
    // e.g. replaces=erangel, else append as a new card).
    std::vector<MapInfo> composed = baseMaps_;
    for (const ne::mods::ModMapDef& def : mods_.content().maps) {
        MapInfo info;
        info.id = def.id;
        info.name = def.name;
        info.image = def.image;
        info.available = true;
        info.description = def.description;
        info.biome = def.biome;
        info.sizeMeters = def.sizeMeters;
        info.seed = def.seed;
        info.towns = def.towns;
        info.recommendedPlayers = def.recommendedPlayers;
        info.authored = def.authored;
        info.sourceMod = def.sourceMod;
        bool replaced = false;
        for (MapInfo& existing : composed)
            if (existing.id == info.id) {
                existing = info;
                replaced = true;
                break;
            }
        if (!replaced) composed.push_back(std::move(info));
    }
    maps_ = std::move(composed);
    mapPreviewCache_.clear();
    if (!findMap(selection_.mapId))
        for (const MapInfo& map : maps_)
            if (map.available) {
                selection_.mapId = map.id;
                break;
            }
    // Cosmetics: undo the previous injection first (restoring
    // any base def a mod replaced), then inject + grant current.
    for (const std::string& id : appliedCosmeticIds_) {
        auto it = replacedCatalogDefs_.find(id);
        if (it != replacedCatalogDefs_.end()) {
            catalog_.add(it->second);
            replacedCatalogDefs_.erase(it);
        } else {
            catalog_.remove(id);
        }
    }
    appliedCosmeticIds_.clear();
    for (const ne::mods::ModCosmeticDef& def :
         mods_.content().cosmetics) {
        if (const ItemDef* existing = catalog_.find(def.id))
            replacedCatalogDefs_[def.id] = *existing;
        catalog_.add(def.item);
        appliedCosmeticIds_.push_back(def.id);
        if (!inventory_.owns(def.id)) inventory_.add(def.id);
    }
    refreshShowcaseModels();
    uiDirty_ = true;
}

const ne::mods::ModInfo* Lobby::selectedMod() const {
    if (selectedMod_ < 0 || selectedMod_ >= int(mods_.mods().size()))
        return nullptr;
    return &mods_.mods()[size_t(selectedMod_)];
}
void Lobby::selectMod(int index) {
    if (index < 0 || index >= int(mods_.mods().size())) return;
    selectedMod_ = index;
    uiDirty_ = true;
}
bool Lobby::toggleSelectedMod() {
    const auto* sel = selectedMod();
    if (!sel) return false;
    std::string id = sel->manifest.id;
    if (!mods_.ToggleEnabled(id)) return false;
    applyMods();
    if (events_.onModsChanged) events_.onModsChanged(mods_);
    return true;
}
bool Lobby::moveSelectedMod(int dir) {
    const auto* sel = selectedMod();
    if (!sel) return false;
    std::string id = sel->manifest.id;
    if (!mods_.MoveInLoadOrder(id, dir)) return false;
    // Selection follows the moved mod.
    for (int i = 0; i < int(mods_.mods().size()); ++i)
        if (mods_.mods()[size_t(i)].manifest.id == id) selectedMod_ = i;
    applyMods();
    if (events_.onModsChanged) events_.onModsChanged(mods_);
    return true;
}

bool Lobby::exportSelectedMod() {
    const auto* sel = selectedMod();
    if (!sel) {
        modsPackageStatus_ = "Select a mod to export.";
        uiDirty_ = true;
        return false;
    }
    std::string dir = modsDir_.empty() ? ne::mods::kDefaultModsDir
                                       : modsDir_;
    std::string outPath = dir + "/" + sel->manifest.id + "-" +
                          sel->manifest.version.ToString() +
                          ne::mods::kModPackageExtension;
    ne::mods::ModPackageInfo info;
    std::string error;
    if (!ne::mods::ExportModPackage(sel->rootPath, outPath, &info,
                                    error)) {
        modsPackageStatus_ = "Export failed: " + error;
        uiDirty_ = true;
        return false;
    }
    modsPackageStatus_ = "Exported " + info.id + " " + info.version +
                         " to " + outPath + " - share that file; "
                         "friends drop it in their mods folder and "
                         "press Import .nemod.";
    uiDirty_ = true;
    return true;
}

int Lobby::importModPackages() {
    std::string dir = modsDir_.empty() ? ne::mods::kDefaultModsDir
                                       : modsDir_;
    std::vector<std::string> packages =
        ne::mods::ListModPackages(dir);
    if (packages.empty()) {
        modsPackageStatus_ =
            "No .nemod packages in " + dir +
            "/ - drop one there, then Import.";
        uiDirty_ = true;
        return 0;
    }
    int installed = 0;
    std::string summary;
    for (const std::string& package : packages) {
        ne::mods::ModPackageInfo info;
        std::string error;
        // Overwrite = update flow for a newer build of a mod the
        // player already has (old folder kept until verified).
        if (ne::mods::ImportModPackage(package, dir, true, &info,
                                       error)) {
            ++installed;
            if (!summary.empty()) summary += ", ";
            summary += info.id + " " + info.version;
        } else {
            if (!summary.empty()) summary += "; ";
            summary += "failed: " + error;
        }
    }
    modsPackageStatus_ =
        installed > 0 ? "Imported " + summary + "."
                      : "Import failed: " + summary;
    if (installed > 0) refreshMods(); // load the new content now
    uiDirty_ = true;
    return installed;
}

Node::Ptr Lobby::buildModsUi() {
    auto root = buildShowcaseUi(false);
    auto sheet = panel("mods_sheet", panelColor(), 6.0f);
    sheet->anchor = Anchor::CenterLeft;
    sheet->offset = {40, 0};
    sheet->size = {900, 0};
    sheet->layout = Layout::Column;
    sheet->padding = Edges(20);
    sheet->spacing = 10.0f;

    sheet->add(label("mods_title", "MODS", 28.0f));
    sheet->add(label("mods_status", mods_.StatusLine(), 15.0f,
                     Color::hex(0x9aa3b2)));
    if (mods_.mods().empty()) {
        sheet->add(label(
            "mods_empty",
            "Drop a mod folder into " +
                (modsDir_.empty() ? std::string("mods") : modsDir_) +
                "/ (mod.txt manifest + maps/weapons/cosmetics data "
                "files), then Refresh. Mods are data only - no code "
                "ever runs. See docs/MODS.md.",
            16.0f, Color::hex(0x9aa3b2)));
    }
    const int kMaxRows = 8;
    int rows = std::min(int(mods_.mods().size()), kMaxRows);
    // Keep the selection visible when the list is longer.
    int first = 0;
    if (selectedMod_ >= kMaxRows)
        first = std::min(selectedMod_ - kMaxRows + 1,
                         int(mods_.mods().size()) - kMaxRows);
    for (int r = 0; r < rows; ++r) {
        int i = first + r;
        const ne::mods::ModInfo& mod = mods_.mods()[size_t(i)];
        std::string text = mod.manifest.name + "  v" +
                           mod.manifest.version.ToString();
        if (!mod.manifest.author.empty())
            text += "  by " + mod.manifest.author;
        text += "  [" + std::string(ne::mods::ModStatusName(mod.status));
        if (mod.loadIndex >= 0)
            text += " #" + std::to_string(mod.loadIndex + 1);
        text += "]  " + std::to_string(mod.mapCount) + " map " +
                std::to_string(mod.weaponCount) + " wpn " +
                std::to_string(mod.cosmeticCount) + " cos";
        if (mod.HasErrors() && mod.Loaded()) text += "  (!)";
        auto rowNode = row("mods_row_" + std::to_string(i), 8.0f);
        auto main = button("mods_select_" + std::to_string(i), text,
                           [this, i](Node&) { selectMod(i); });
        main->size = {600, 38};
        main->style.fontSize = 16.0f;
        main->style.textAlign = TextAlign::Left;
        if (i == selectedMod_) {
            main->style.background = panelLight();
            main->style.borderWidth = 2.0f;
            main->style.borderColor = accent();
        }
        if (!mod.Loaded())
            main->style.textColor = Color::hex(0x6b7280);
        rowNode->add(main);
        auto toggle = button(
            "mods_toggle_" + std::to_string(i),
            mod.enabled ? "Disable" : "Enable",
            [this, i](Node&) {
                selectMod(i);
                toggleSelectedMod();
            });
        toggle->size = {104, 38};
        toggle->style.fontSize = 15.0f;
        rowNode->add(toggle);
        auto up = button("mods_up_" + std::to_string(i), "Up",
                         [this, i](Node&) {
                             selectMod(i);
                             moveSelectedMod(-1);
                         });
        up->size = {56, 38};
        up->style.fontSize = 15.0f;
        up->enabled = i > 0;
        rowNode->add(up);
        auto down = button("mods_down_" + std::to_string(i), "Down",
                           [this, i](Node&) {
                               selectMod(i);
                               moveSelectedMod(1);
                           });
        down->size = {64, 38};
        down->style.fontSize = 15.0f;
        down->enabled = i + 1 < int(mods_.mods().size());
        rowNode->add(down);
        sheet->add(rowNode);
    }
    if (int(mods_.mods().size()) > rows)
        sheet->add(label("mods_more",
                         std::to_string(mods_.mods().size()) +
                             " mods installed (showing " +
                             std::to_string(rows) + ")",
                         14.0f, Color::hex(0x9aa3b2)));
    if (const auto* sel = selectedMod()) {
        std::string detail = sel->manifest.id + "  -  " +
                             sel->rootPath;
        if (!sel->manifest.description.empty())
            detail += "  -  " + sel->manifest.description;
        sheet->add(label("mods_detail", detail, 14.0f,
                         Color::hex(0x9aa3b2)));
        std::string problem = sel->FirstProblem();
        if (problem.rfind("[resolve] ", 0) == 0)
            problem = problem.substr(10);
        if (!problem.empty())
            sheet->add(label("mods_problem", problem, 14.0f,
                             sel->HasErrors()
                                 ? Color::hex(0xe5484d)
                                 : Color::hex(0xe8a33d)));
    }
    if (!mods_.content().overrides.empty())
        sheet->add(label("mods_overrides",
                         mods_.content().overrides.back(), 13.0f,
                         Color::hex(0x6b7280)));
    sheet->add(label(
        "mods_hint",
        "Load order top to bottom; later mods win content "
        "conflicts (dependencies always load first). Changes "
        "apply immediately; new mod weapons join the loot pool "
        "next match. Export shares a .nemod package; Import "
        "installs .nemod files dropped in the mods folder.",
        13.0f, Color::hex(0x6b7280)));
    if (!modsPackageStatus_.empty())
        sheet->add(label("mods_package_status", modsPackageStatus_,
                         14.0f, Color::hex(0xf2a007)));
    auto actions = row("mods_actions", 10.0f);
    actions->add(bigButton("mods_refresh", "Refresh",
                           [this](Node&) { refreshMods(); }));
    actions->add(bigButton("mods_export", "Export .nemod",
                           [this](Node&) { exportSelectedMod(); }));
    actions->add(bigButton("mods_import", "Import .nemod",
                           [this](Node&) { importModPackages(); }));
    actions->add(bigButton("mods_back", "Back", [this](Node&) {
        setScreen(Screen::Showcase);
    }));
    sheet->add(actions);
    root->add(sheet);
    return root;
}

Node::Ptr Lobby::buildCampaignUi() {
    using namespace ne::game;
    auto root = buildShowcaseUi(false);
    auto sheet = panel("campaign_sheet", panelColor(), 6.0f);
    sheet->anchor = Anchor::CenterLeft;
    sheet->offset = {40, 0};
    sheet->size = {900, 940};
    sheet->layout = Layout::Column;
    sheet->padding = Edges(18);
    sheet->spacing = 8.0f;
    sheet->add(label("campaign_title", "CAMPAIGN", 26.0f));
    const Difficulty diff = campaign_.selectedDifficulty;
    const DifficultyParams params = ParamsFor(diff);
    auto diffRow = row("campaign_difficulty_row", 10.0f);
    diffRow->align = Align::Center;
    auto diffButton = bigButton(
        "campaign_difficulty",
        std::string("Difficulty: ") + DifficultyName(diff),
        [this](Node&) { cycleCampaignDifficulty(); });
    diffButton->size = {300, 42};
    diffRow->add(diffButton);
    char buf[160];
    std::snprintf(buf, sizeof(buf),
                  "Enemies x%.2f HP / x%.2f dmg  |  Rewards x%.2f  |  %s",
                  params.enemyHealthMul, params.enemyDamageMul,
                  params.rewardMul,
                  params.maxRespawns < 0
                      ? "unlimited respawns"
                      : (std::to_string(params.maxRespawns) + " respawns")
                            .c_str());
    diffRow->add(label("campaign_difficulty_info", buf, 14.0f,
                       Color::hex(0x9aa3b2)));
    sheet->add(diffRow);
    if (!campaignMessage_.empty())
        sheet->add(label("campaign_message", campaignMessage_, 15.0f,
                         accent()));

    const auto& catalog = CampaignCatalog();
    for (int i = 0; i < (int)catalog.size(); ++i) {
        const ne::game::MissionDef& def = catalog[size_t(i)];
        const ne::game::MissionRecord* record = campaign_.record(def.id);
        const bool unlocked = campaign_.isUnlocked(def);
        std::string text = "Ch." + std::to_string(def.chapter) + "  " +
                           def.title;
        if (!unlocked) {
            text += "   [LOCKED]";
        } else if (record && record->completed()) {
            text += "   ";
            for (int star = 0; star < 3; ++star)
                text += star < record->stars(def) ? "*" : "-";
            text += "  best " + formatClock(record->bestTimeSec) + " (" +
                    DifficultyName(ClampDifficulty(
                        record->bestDifficulty)) +
                    ")  score " + std::to_string(record->bestScore);
        } else {
            text += "   not completed";
        }
        auto rowButton = button("campaign_mission_" + def.id, text,
                                [this, i](Node&) {
                                    selectCampaignMission(i);
                                });
        rowButton->size = {860, 38};
        rowButton->style.fontSize = 16.0f;
        rowButton->style.textAlign = TextAlign::Left;
        if (i == selectedCampaign_) {
            rowButton->style.background = panelLight();
            rowButton->style.borderWidth = 2.0f;
            rowButton->style.borderColor = accent();
        }
        if (!unlocked) rowButton->style.textColor = Color::hex(0x6b7280);
        sheet->add(rowButton);
    }

    if (const ne::game::MissionDef* def = selectedCampaignDef()) {
        const bool unlocked = campaign_.isUnlocked(*def);
        sheet->add(label("campaign_briefing",
                         unlocked ? def->briefing
                                  : "Complete the previous mission to "
                                    "unlock this chapter.",
                         15.0f, Color::hex(0xd8dde6)));
        std::snprintf(buf, sizeof(buf),
                      "Map %s  |  Recommended Lv.%d  |  Par %s  |  "
                      "%d objectives%s",
                      def->mapId.c_str(), def->recommendedLevel,
                      formatClock(def->parTimeSec).c_str(),
                      (int)def->objectives.size(),
                      def->optionalObjectives.empty() ? "" : " + optional");
        sheet->add(label("campaign_meta", buf, 14.0f,
                         Color::hex(0x9aa3b2)));
        for (const ne::game::ObjectiveDef& o : def->objectives)
            sheet->add(label("campaign_objective_" + o.id,
                             std::string("  - ") + o.title + " (" +
                                 ObjectiveKindName(o.kind) + ")",
                             14.0f, Color::hex(0xd8dde6)));
        for (const ne::game::ObjectiveDef& o : def->optionalObjectives)
            sheet->add(label("campaign_optional_" + o.id,
                             "  - Optional: " + o.title + " (+" +
                                 std::to_string(o.bonusBp) + " BP)",
                             14.0f, Color::hex(0x9aa3b2)));
        const ne::game::MissionRecord empty;
        const ne::game::MissionRecord* record = campaign_.record(def->id);
        ne::game::RewardGrant preview = ComputeReward(
            *def, diff, record ? *record : empty, ne::game::MissionStats{});
        std::string rewardLine = "Rewards (" +
            std::string(DifficultyName(diff)) + "): +" +
            std::to_string(preview.bp) + " BP  +" +
            std::to_string(preview.xp) + " XP";
        if (preview.gcoin > 0)
            rewardLine += "  +" + std::to_string(preview.gcoin) + " G";
        if (!preview.itemDefId.empty())
            rewardLine += "  + first-clear item";
        if (!preview.title.empty())
            rewardLine += "  + title \"" + preview.title + "\"";
        if (preview.repeatRate) rewardLine += "  (repeat rate)";
        sheet->add(label("campaign_rewards", rewardLine, 15.0f, accent()));
        auto actions = row("campaign_actions", 8.0f);
        auto start = bigButton("campaign_start", "START MISSION",
                               [this](Node&) {
                                   startSelectedCampaignMission();
                               },
                               true);
        start->size = {260, 44};
        start->enabled = unlocked;
        actions->add(start);
        actions->add(bigButton("campaign_back", "Back",
                               [this](Node&) {
                                   setScreen(Screen::Showcase);
                               }));
        sheet->add(actions);
    }
    root->add(sheet);
    return root;
}

Node::Ptr Lobby::buildUi() {
    // Cache is keyed by screen: a screen change always rebuilds,
    // even if some path forgot uiDirty_, so a stale sheet from
    // the previous screen can never draw over the current one.
    if (uiRoot_ && !uiDirty_ && uiBuiltValid_ &&
        uiBuiltScreen_ == screen_)
        return uiRoot_;
    switch (screen_) {
        case Screen::Showcase: uiRoot_ = buildShowcaseUi(); break;
        case Screen::Inventory: uiRoot_ = buildInventoryUi(); break;
        case Screen::Party: uiRoot_ = buildPartyUi(); break;
        case Screen::PlaySelect: uiRoot_ = buildPlaySelectUi(); break;
        case Screen::Matchmaking:
        case Screen::Loading: uiRoot_ = buildMatchmakingUi(); break;
        case Screen::Customize: uiRoot_ = buildCustomizeUi(); break;
        case Screen::Shop: uiRoot_ = buildShopUi(); break;
        case Screen::Settings: uiRoot_ = buildSettingsUi(); break;
        case Screen::Results: uiRoot_ = buildResultsUi(); break;
        case Screen::Missions: uiRoot_ = buildMissionsUi(); break;
        case Screen::SeasonPass: uiRoot_ = buildSeasonPassUi(); break;
        case Screen::Ranked: uiRoot_ = buildRankedUi(); break;
        case Screen::ServerBrowser:
            uiRoot_ = buildServerBrowserUi();
            break;
        case Screen::Theater: uiRoot_ = buildTheaterUi(); break;
        case Screen::Mods: uiRoot_ = buildModsUi(); break;
        case Screen::Campaign: uiRoot_ = buildCampaignUi(); break;
    }
    uiDirty_ = false;
    uiBuiltScreen_ = screen_;
    uiBuiltValid_ = true;
    return uiRoot_;
}

} // namespace engine::lobby

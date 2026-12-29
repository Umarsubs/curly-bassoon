// biome.h - map/biome presets: the second-island variants.
//
// One catalog drives everything map-shaped so the PLAY cards, the
// custom-match terrain cycle, config (game.mapPreset) and the
// terrain generator can never disagree about what "the snow map"
// or "the desert map" is:
//
//   MapPreset (id/name/description)
//     -> terrain shape   (seed/size/height/noise/falloff/dunes)
//     -> TerrainPalette  (ground + prop colours, snow line, beach)
//     -> PropProfile     (caps/spacing/weights per prop type)
//     -> towns / players / loot hints for the preview card
//
// Header-only and dependency-light (core/math + environment for
// the suggested weather) so lobby/training can include it without
// pulling the terrain/buildings/physics stack; game/terrain.h
// consumes TerrainPalette/PropProfile when it builds the island.
//
// Determinism: a preset + seed fully determines the island (see
// terrain.h). ParseTerrainSeed accepts what a player would type
// into the PLAY seed box: a decimal number, 0x hex, or any word /
// phrase (hashed FNV-1a, so "snowy" is a stable shareable seed).
// Empty text = the preset's own seed (seed override 0).
#pragma once

#include <core/math.h>
#include "environment.h" // WeatherKind (suggested match weather)

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace ne::game {

enum class BiomeKind : uint8_t { Temperate, Snow, Desert };

inline const char* BiomeName(BiomeKind biome) {
    switch (biome) {
        case BiomeKind::Snow: return "Snow";
        case BiomeKind::Desert: return "Desert";
        default: return "Temperate";
    }
}
inline const char* BiomeConfigName(BiomeKind biome) {
    switch (biome) {
        case BiomeKind::Snow: return "snow";
        case BiomeKind::Desert: return "desert";
        default: return "temperate";
    }
}
// "temperate|snow|desert" (+ green/arctic/winter/sand aliases,
// case-insensitive). Unknown text keeps the fallback.
inline BiomeKind ParseBiome(const std::string& text,
                            BiomeKind fallback = BiomeKind::Temperate) {
    std::string t;
    for (char c : text) t += (char)std::tolower((unsigned char)c);
    if (t == "snow" || t == "arctic" || t == "winter" || t == "ice")
        return BiomeKind::Snow;
    if (t == "desert" || t == "sand" || t == "arid" || t == "dune")
        return BiomeKind::Desert;
    if (t == "temperate" || t == "green" || t == "grass" ||
        t == "island")
        return BiomeKind::Temperate;
    return fallback;
}

// ---- palette ---------------------------------------------------------------
// Every colour the terrain/prop mesher needs, in one place. The
// material-bucket names stay terrain/sand|grass|dirt|rock|snow|
// seabed + props/* regardless of biome (renderer + surface types
// key off the names); the palette recolours the buckets, so a
// desert "grass" bucket is dry scrub sand and a snow "grass"
// bucket is packed snow. Vertex colours blend the same palette.
struct TerrainPalette {
    Color seabed{0.30f, 0.34f, 0.28f, 1};
    Color deepBed{0.10f, 0.16f, 0.18f, 1};
    Color sand{0.76f, 0.68f, 0.48f, 1};     // beach / shore
    Color ground{0.28f, 0.46f, 0.20f, 1};   // grass bucket, lowland
    Color groundDry{0.52f, 0.52f, 0.26f, 1}; // dry patches
    Color dirt{0.40f, 0.30f, 0.19f, 1};     // mid slopes
    Color rock{0.45f, 0.42f, 0.38f, 1};     // steep / cliffs
    Color snow{0.90f, 0.92f, 0.95f, 1};     // above the snow line
    Color water{0.13f, 0.32f, 0.48f, 0.78f};
    // Props (props/* buckets).
    Color trunk{0.36f, 0.25f, 0.15f, 1};
    Color canopy{0.20f, 0.40f, 0.16f, 1};   // broadleaf
    Color pine{0.13f, 0.30f, 0.17f, 1};
    Color propRock{0.48f, 0.46f, 0.43f, 1};
    Color bush{0.24f, 0.42f, 0.18f, 1};
    Color grassTuft{0.34f, 0.50f, 0.22f, 1};
    Color cactus{0.22f, 0.45f, 0.26f, 1};
    Color deadwood{0.55f, 0.48f, 0.40f, 1}; // dead tree / snag
    // Classification thresholds (fractions/metres, see terrain.cpp).
    float snowLineFraction = 0.55f; // of maxHeight above water;
                                    // <=0 = snow everywhere on land,
                                    // >1 = effectively no snow
    float beachHeight = 1.2f;       // sand bucket up to this height
    float treeLineFraction = 1.0f;  // trees thin out above
                                    // snowLine*this + 4 m
};

inline TerrainPalette TemperatePalette() { return TerrainPalette{}; }

inline TerrainPalette SnowPalette() {
    TerrainPalette p;
    p.seabed = {0.42f, 0.48f, 0.50f, 1};
    p.deepBed = {0.12f, 0.20f, 0.26f, 1};
    p.sand = {0.82f, 0.84f, 0.86f, 1};       // icy shore
    p.ground = {0.86f, 0.89f, 0.93f, 1};     // packed snow fields
    p.groundDry = {0.74f, 0.79f, 0.85f, 1};  // wind-scoured patches
    p.dirt = {0.55f, 0.52f, 0.48f, 1};       // exposed frozen earth
    p.rock = {0.40f, 0.42f, 0.46f, 1};       // blue-grey cliffs
    p.snow = {0.94f, 0.96f, 0.99f, 1};
    p.water = {0.16f, 0.34f, 0.50f, 0.80f};  // cold steel-blue
    p.trunk = {0.30f, 0.22f, 0.16f, 1};
    p.canopy = {0.30f, 0.42f, 0.34f, 1};     // frosted broadleaf (rare)
    p.pine = {0.16f, 0.34f, 0.28f, 1};       // snow pines
    p.propRock = {0.52f, 0.55f, 0.60f, 1};
    p.bush = {0.38f, 0.46f, 0.40f, 1};       // snow-dusted scrub
    p.grassTuft = {0.62f, 0.68f, 0.62f, 1};  // pale winter grass
    p.cactus = {0.30f, 0.42f, 0.34f, 1};     // unused on snow
    p.deadwood = {0.48f, 0.46f, 0.44f, 1};
    p.snowLineFraction = 0.10f; // snow almost to the shore
    p.beachHeight = 0.7f;
    p.treeLineFraction = 0.55f; // pines give up part-way up
    return p;
}

inline TerrainPalette DesertPalette() {
    TerrainPalette p;
    p.seabed = {0.55f, 0.48f, 0.34f, 1};
    p.deepBed = {0.16f, 0.30f, 0.34f, 1};
    p.sand = {0.84f, 0.70f, 0.45f, 1};       // pale shore sand
    p.ground = {0.78f, 0.62f, 0.38f, 1};     // dune sand (grass bucket)
    p.groundDry = {0.70f, 0.52f, 0.30f, 1};  // redder sand patches
    p.dirt = {0.62f, 0.44f, 0.28f, 1};       // packed earth / mesa skirts
    p.rock = {0.58f, 0.42f, 0.30f, 1};       // sandstone cliffs
    p.snow = {0.92f, 0.88f, 0.78f, 1};       // bleached summit (rare)
    p.water = {0.14f, 0.42f, 0.52f, 0.78f};  // oasis turquoise
    p.trunk = {0.45f, 0.34f, 0.22f, 1};
    p.canopy = {0.42f, 0.48f, 0.24f, 1};     // dry acacia (rare)
    p.pine = {0.36f, 0.44f, 0.26f, 1};       // unused-ish on desert
    p.propRock = {0.62f, 0.48f, 0.34f, 1};
    p.bush = {0.50f, 0.48f, 0.26f, 1};       // dry scrub
    p.grassTuft = {0.66f, 0.60f, 0.34f, 1};  // straw tufts
    p.cactus = {0.24f, 0.48f, 0.28f, 1};
    p.deadwood = {0.60f, 0.52f, 0.42f, 1};   // bleached snags
    p.snowLineFraction = 1.60f; // no snow; summits bleach instead
    p.beachHeight = 2.4f;       // sand climbs higher off the shore
    p.treeLineFraction = 1.0f;
    return p;
}

inline TerrainPalette PaletteForBiome(BiomeKind biome) {
    switch (biome) {
        case BiomeKind::Snow: return SnowPalette();
        case BiomeKind::Desert: return DesertPalette();
        default: return TemperatePalette();
    }
}

// ---- prop profile ------------------------------------------------------------
// Caps + spacing + relative weights for the scatter. Weights are
// relative pick probabilities inside the forest-cluster mask (see
// ScatterProps); 0 removes a type from the biome entirely (no
// cacti in the snow, no pines in the desert).
struct PropProfile {
    int maxTrees = 700;    // broadleaf
    int maxPines = 500;
    int maxCacti = 0;
    int maxDeadTrees = 60;
    int maxRocks = 400;
    int maxBushes = 700;
    int maxGrass = 3500;
    float spacing = 9.0f;       // jittered-grid cell, woody props
    float grassSpacing = 3.5f;  // jittered-grid cell, grass tufts
    float forestNoiseScale = 90.0f; // metres per cluster cell
    float treeWeight = 1.5f;
    float pineWeight = 0.75f;
    float cactusWeight = 0.0f;
    float deadTreeWeight = 0.08f;
    float rockWeight = 0.35f;
    float bushWeight = 0.55f;
    float grassDensity = 1.0f; // multiplier on the tuft keep-rate
    int TotalCap() const {
        return maxTrees + maxPines + maxCacti + maxDeadTrees +
               maxRocks + maxBushes + maxGrass;
    }
};

inline PropProfile PropProfileForBiome(BiomeKind biome) {
    PropProfile p;
    switch (biome) {
        case BiomeKind::Snow:
            // Pine forest + rock, almost no broadleaf, sparse
            // pale grass, dead snags on the tree line.
            p.maxTrees = 60; p.maxPines = 1100; p.maxCacti = 0;
            p.maxDeadTrees = 160; p.maxRocks = 650;
            p.maxBushes = 320; p.maxGrass = 1200;
            p.spacing = 8.0f; p.grassSpacing = 4.5f;
            p.forestNoiseScale = 110.0f;
            p.treeWeight = 0.08f; p.pineWeight = 1.5f;
            p.cactusWeight = 0.0f; p.deadTreeWeight = 0.16f;
            p.rockWeight = 0.40f; p.bushWeight = 0.35f;
            p.grassDensity = 0.45f;
            break;
        case BiomeKind::Desert:
            // Open dunes: cacti + snags + sandstone rocks, dry
            // scrub, rare acacia in the cluster mask (oases).
            p.maxTrees = 90; p.maxPines = 0; p.maxCacti = 650;
            p.maxDeadTrees = 220; p.maxRocks = 700;
            p.maxBushes = 800; p.maxGrass = 1600;
            p.spacing = 11.0f; p.grassSpacing = 4.0f;
            p.forestNoiseScale = 130.0f;
            p.treeWeight = 0.12f; p.pineWeight = 0.0f;
            p.cactusWeight = 1.70f; p.deadTreeWeight = 0.55f;
            p.rockWeight = 0.45f; p.bushWeight = 0.80f;
            p.grassDensity = 0.55f;
            break;
        default:
            break; // temperate defaults above
    }
    return p;
}

// ---- map presets -------------------------------------------------------------
struct MapPreset {
    const char* id = "erangel";       // stable id (PLAY mapId)
    const char* name = "Erangel";     // card title
    const char* description = "";     // one-line card flavour
    const char* image = "";           // UI image/material name
    BiomeKind biome = BiomeKind::Temperate;
    bool authored = false; // true = .map file, no terrain build
    // Terrain shape (ignored when authored).
    uint32_t seed = 1337;       // the map's own seed
    float sizeMeters = 800.0f;  // square island
    float maxHeight = 60.0f;    // peak above water
    float noiseFeatures = 5.0f; // noise cells across 800 m
    int octaves = 5;
    float falloffStart = 0.45f; // island edge falloff begins
    float falloffPower = 2.0f;
    float ridgeMix = 0.35f;     // 0 rolling, 1 sharp ridges
    float seaFloorDepth = 10.0f;
    float elevationPower = 1.7f; // lowland/peak balance
    float duneAmplitude = 0.0f;  // metres of dune ridging (desert)
    float duneWavelength = 46.0f;
    float centrePlateauRadius = 0.0f;
    int buildingTowns = -1; // -1 auto, 0 off, N towns
    // Preview / match hints.
    int recommendedPlayers = 32;
    float lootMultiplier = 1.0f;
    float suggestedTimeOfDay = 10.5f;
    WeatherKind suggestedWeather = WeatherKind::Clear;

    TerrainPalette Palette() const { return PaletteForBiome(biome); }
    PropProfile Props() const { return PropProfileForBiome(biome); }
    float AreaKm2() const {
        return sizeMeters * sizeMeters / 1.0e6f;
    }
    // Seed actually built: a custom seed (non-zero) overrides.
    uint32_t EffectiveSeed(uint32_t seedOverride) const {
        return seedOverride ? seedOverride : seed;
    }
};

// The PLAY map catalog. Erangel/Miramar/Sanhok/Vikendi keep their
// familiar names; each is a real generated island now (Vikendi =
// the snow map, Miramar = the desert map), Sanhok is the small
// dense jungle island, Training stays the authored range.
inline const std::vector<MapPreset>& MapPresets() {
    static const std::vector<MapPreset> kPresets = {
        {"erangel", "Erangel",
         "Temperate island - towns, fields and pine hills",
         "map_erangel", BiomeKind::Temperate, false,
         1337, 800.0f, 60.0f, 5.0f, 5, 0.45f, 2.0f, 0.35f, 10.0f,
         1.7f, 0.0f, 46.0f, 0.0f, -1, 32, 1.0f, 10.5f,
         WeatherKind::Clear},
        {"miramar", "Miramar",
         "Desert island - dunes, mesas, cacti and long sightlines",
         "map_miramar", BiomeKind::Desert, false,
         2718, 1000.0f, 72.0f, 4.2f, 4, 0.52f, 1.7f, 0.22f, 8.0f,
         1.45f, 3.2f, 52.0f, 0.0f, -1, 32, 0.9f, 13.0f,
         WeatherKind::Clear},
        {"sanhok", "Sanhok",
         "Small jungle island - dense cover, fast circles",
         "map_sanhok", BiomeKind::Temperate, false,
         555, 500.0f, 42.0f, 6.5f, 5, 0.40f, 2.2f, 0.28f, 9.0f,
         1.55f, 0.0f, 40.0f, 0.0f, -1, 24, 1.25f, 9.0f,
         WeatherKind::Overcast},
        {"vikendi", "Vikendi",
         "Snow island - pine forest, frozen shore, white peaks",
         "map_vikendi", BiomeKind::Snow, false,
         1917, 800.0f, 84.0f, 4.6f, 5, 0.46f, 2.0f, 0.48f, 11.0f,
         1.8f, 0.0f, 46.0f, 0.0f, -1, 32, 1.0f, 11.5f,
         WeatherKind::Overcast},
        {"training", "Training Ground",
         "Authored firing range - drills, no zone",
         "map_training", BiomeKind::Temperate, true,
         777, 400.0f, 14.0f, 3.0f, 3, 0.55f, 1.6f, 0.10f, 6.0f,
         1.7f, 0.0f, 46.0f, 60.0f, 0, 1, 0.5f, 10.5f,
         WeatherKind::Clear},
    };
    return kPresets;
}

inline const MapPreset* FindMapPreset(const std::string& id) {
    std::string t;
    for (char c : id) t += (char)std::tolower((unsigned char)c);
    for (const MapPreset& preset : MapPresets())
        if (t == preset.id) return &preset;
    // Friendly aliases for config / seed-box typing.
    if (t == "snow" || t == "arctic" || t == "winter")
        return FindMapPreset("vikendi");
    if (t == "desert" || t == "sand")
        return FindMapPreset("miramar");
    if (t == "island" || t == "temperate" || t == "green")
        return FindMapPreset("erangel");
    if (t == "jungle" || t == "small") return FindMapPreset("sanhok");
    if (t == "range" || t == "flat") return FindMapPreset("training");
    return nullptr;
}

// ---- custom terrain seeds ----------------------------------------------------
// FNV-1a over the trimmed, lower-cased text: the same word always
// builds the same island, on every machine, forever.
inline uint32_t HashSeedText(const std::string& text) {
    uint32_t h = 2166136261u;
    for (char c : text) {
        h ^= (uint32_t)(unsigned char)std::tolower((unsigned char)c);
        h *= 16777619u;
    }
    return h ? h : 0x9E3779B9u;
}

// Parse PLAY seed-box text. Returns false only for text that is
// neither empty, a number, nor a usable word (control chars /
// overlong). Empty (or "default"/"auto"/"0") = no override:
// outSeed = 0 and the preset seed is used. Numbers wrap modulo
// 2^32; a leading '-' is accepted (two's complement) so seeds
// copied from signed config values round-trip.
inline bool ParseTerrainSeed(const std::string& text,
                             uint32_t& outSeed,
                             std::string* error = nullptr) {
    outSeed = 0;
    // Trim.
    size_t begin = 0, end = text.size();
    while (begin < end &&
           std::isspace((unsigned char)text[begin]))
        ++begin;
    while (end > begin &&
           std::isspace((unsigned char)text[end - 1]))
        --end;
    const std::string t = text.substr(begin, end - begin);
    if (t.empty()) return true;
    std::string lower;
    for (char c : t) lower += (char)std::tolower((unsigned char)c);
    if (lower == "default" || lower == "auto" || lower == "preset")
        return true; // outSeed stays 0 = preset seed
    if (t.size() > 48) {
        if (error) *error = "seed too long (48 chars max)";
        return false;
    }
    for (char c : t) {
        if ((unsigned char)c < 32 || (unsigned char)c == 127) {
            if (error) *error = "seed has control characters";
            return false;
        }
    }
    // Numeric? [+-]? (0x hex | decimal), whole string.
    size_t i = 0;
    bool negative = false;
    if (t[i] == '+' || t[i] == '-') {
        negative = t[i] == '-';
        ++i;
    }
    const bool hex = i + 2 < t.size() && t[i] == '0' &&
                     (t[i + 1] == 'x' || t[i + 1] == 'X');
    bool numeric = i < t.size();
    uint64_t value = 0;
    for (size_t k = hex ? i + 2 : i; k < t.size() && numeric; ++k) {
        const char c = t[k];
        int digit = -1;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (hex && c >= 'a' && c <= 'f') digit = 10 + c - 'a';
        else if (hex && c >= 'A' && c <= 'F') digit = 10 + c - 'A';
        if (digit < 0) numeric = false;
        else value = value * (hex ? 16u : 10u) + (uint64_t)digit;
    }
    if (numeric && !(hex && t.size() == i + 2)) {
        uint32_t seed = (uint32_t)(value & 0xFFFFFFFFull);
        if (negative) seed = (uint32_t)(0u - seed);
        outSeed = seed; // 0 stays 0 = preset seed, documented above
        return true;
    }
    // A word / phrase seed.
    outSeed = HashSeedText(t);
    return true;
}

// Canonical text for a seed override ("" = preset default).
inline std::string FormatTerrainSeed(uint32_t seedOverride) {
    return seedOverride ? std::to_string(seedOverride) : std::string();
}

// "Shuffle" for the seed box: splitmix64 step from the current
// effective seed, so repeated clicks walk a deterministic chain
// (same start = same sequence, handy for sharing a good island).
inline uint32_t NextRandomSeed(uint32_t current) {
    uint64_t z = (uint64_t)current + 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    uint32_t out = (uint32_t)((z ^ (z >> 31)) & 0xFFFFFFFFull);
    return out ? out : 0x9E3779B9u;
}

// ---- preview stats -------------------------------------------------------------
// What the PLAY card shows under the selected map. landFraction /
// peak / mean / slope are measured on a low-res build of the real
// heightfield (terrain.cpp ComputeMapPreviewStats), so a custom
// seed's preview is honest; prop/town counts are profile estimates
// scaled by land area (the real scatter caps at those numbers).
struct MapPreviewStats {
    bool authored = false;
    uint32_t seed = 0;          // effective seed previewed
    float sizeMeters = 0.0f;
    float landFraction = 0.0f;  // 0..1 of the square above water
    float peakMeters = 0.0f;    // highest land, above water
    float meanLandMeters = 0.0f;
    float maxSlopeDeg = 0.0f;
    int estimatedProps = 0;
    int estimatedTowns = 0;
    int recommendedPlayers = 0;
    // "800 m - land 46% - peak 54 m - 5 towns - seed 1337"
    std::string SummaryLine() const {
        char buf[192];
        if (authored) {
            std::snprintf(buf, sizeof(buf),
                          "Authored map - %d player%s", recommendedPlayers,
                          recommendedPlayers == 1 ? "" : "s");
            return buf;
        }
        std::snprintf(
            buf, sizeof(buf),
            "%.0f m - land %.0f%% - peak %.0f m - %d towns - seed %u",
            double(sizeMeters), double(landFraction * 100.0f),
            double(peakMeters), estimatedTowns, seed);
        return buf;
    }
    // Second card line: biome flavour + density hints.
    std::string DetailLine(const MapPreset& preset) const {
        char buf[224];
        std::snprintf(
            buf, sizeof(buf),
            "%s - %.2f km2 - mean %.0f m - slope %.0f deg - "
            "~%d props - loot %.2gx",
            BiomeName(preset.biome), double(preset.AreaKm2()),
            double(meanLandMeters), double(maxSlopeDeg),
            estimatedProps, double(preset.lootMultiplier));
        return buf;
    }
};

// Town estimate mirroring buildings auto-count (~1 per 160 m of
// width, clamped 2..8; explicit preset count wins, 0 = none).
inline int EstimateTownCount(const MapPreset& preset) {
    if (preset.authored || preset.buildingTowns == 0) return 0;
    if (preset.buildingTowns > 0) return preset.buildingTowns;
    return std::clamp(int(preset.sizeMeters / 160.0f + 0.5f), 2, 8);
}

} // namespace ne::game

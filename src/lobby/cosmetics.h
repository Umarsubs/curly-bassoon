#pragma once

// Character customization + cosmetics: the procedural "look" resolved
// from equipped items, emotes, character presets and shop rules.
// Pure data + rules (like inventory.h); the lobby UI, the showcase
// renderer and the in-match mannequin all consume this so an outfit
// looks the same in the lobby, on bots/remotes and on the player.
//
// ItemDef carries the cosmetic payload: color/accentColor (0xRRGGBB,
// 0 = use the slot default), style (procedural part variant for the
// slot: helmet 0 cap / 1 MICH / 2 spetsnaz / 3 crown / 4 hood,
// backpack 0 pack / 1 medic / 2 dragon / 3 neon, outfit 0 jacket /
// 1 vest / 2 coat / 3 neon rig), price+currency for the shop, and
// emote (EmoteKind) for Slot::Emote items.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "inventory.h"

namespace engine::lobby {

// ---- emotes ----------------------------------------------------------

enum class EmoteKind { None = 0, Wave = 1, Dance = 2, Sit = 3 };

inline const char* emoteName(EmoteKind e) {
    switch (e) {
        case EmoteKind::Wave: return "Wave";
        case EmoteKind::Dance: return "Dance";
        case EmoteKind::Sit: return "Sit";
        default: return "None";
    }
}
inline EmoteKind emoteFromName(const std::string& name) {
    if (name == "wave" || name == "Wave") return EmoteKind::Wave;
    if (name == "dance" || name == "Dance") return EmoteKind::Dance;
    if (name == "sit" || name == "Sit") return EmoteKind::Sit;
    return EmoteKind::None;
}
// Seconds before the emote ends by itself; 0 = hold until cancelled
// (sit). Dance loops for its duration, wave plays once.
inline float emoteDuration(EmoteKind e) {
    switch (e) {
        case EmoteKind::Wave: return 2.4f;
        case EmoteKind::Dance: return 6.0f;
        default: return 0.0f;
    }
}

// One playing emote. Tick returns true while still active.
struct EmoteState {
    EmoteKind kind = EmoteKind::None;
    float time = 0.0f;
    bool active() const { return kind != EmoteKind::None; }
    void play(EmoteKind e) { kind = e; time = 0.0f; }
    void stop() { kind = EmoteKind::None; time = 0.0f; }
    bool tick(float dt) {
        if (!active()) return false;
        time += dt > 0.0f ? dt : 0.0f;
        float dur = emoteDuration(kind);
        if (dur > 0.0f && time >= dur) { stop(); return false; }
        return true;
    }
};

// Whole-body pose offsets for the box mannequin (in-match player /
// bots / remotes). The showcase uses real skeletal clips instead
// (app/lobby_app MakeEmoteClip); both read the same EmoteState.
// Angles in degrees, bob/drop in metres. armL/armR/legsPitch are
// shoulder/hip pitch (negative = raise forward/up).
struct MannequinPose {
    float bob = 0.0f;       // vertical bounce (walk + dance)
    float drop = 0.0f;      // origin lowered (sit)
    float pitchDeg = 0.0f;  // lean forward (+) / back (-)
    float rollDeg = 0.0f;   // side sway
    float yawDeg = 0.0f;    // extra facing spin (dance)
    float armLDeg = 0.0f, armRDeg = 0.0f;
    float legsDeg = 0.0f;   // hip pitch (sit: legs forward)
    bool hideGun = false;
};

inline MannequinPose mannequinPose(EmoteKind e, float t,
                                   float walkPhase = 0.0f) {
    MannequinPose p;
    p.bob = std::fabs(std::sin(walkPhase)) * 0.045f;
    float swing = std::sin(walkPhase) * 14.0f;
    p.armLDeg = swing;
    p.armRDeg = -swing;
    if (e == EmoteKind::None) return p;
    p.hideGun = true;
    p.bob = 0.0f;
    // Ease in over the first 0.25 s so the pose never snaps.
    float in = t < 0.25f ? t / 0.25f : 1.0f;
    in = in * in * (3.0f - 2.0f * in);
    switch (e) {
        case EmoteKind::Wave:
            p.armRDeg = in * (-118.0f + std::sin(t * 9.0f) * 22.0f);
            p.armLDeg = in * 12.0f;
            p.rollDeg = in * std::sin(t * 4.5f) * 3.0f;
            break;
        case EmoteKind::Dance: {
            float beat = t * 6.28318f * 1.6f; // ~96 BPM bounce
            p.bob = std::fabs(std::sin(beat)) * 0.09f * in;
            p.yawDeg = std::sin(beat * 0.5f) * 38.0f * in;
            p.rollDeg = std::sin(beat) * 9.0f * in;
            p.pitchDeg = (4.0f + std::sin(beat * 2.0f) * 4.0f) * in;
            p.armLDeg = in * (-95.0f + std::sin(beat) * 55.0f);
            p.armRDeg = in * (-95.0f - std::sin(beat) * 55.0f);
            break;
        }
        case EmoteKind::Sit:
            p.drop = 0.46f * in;
            p.legsDeg = -82.0f * in;
            p.pitchDeg = -6.0f * in;
            p.armLDeg = p.armRDeg = 28.0f * in; // hands to knees
            break;
        default: break;
    }
    return p;
}

// ---- procedural look -------------------------------------------------

// Resolved colours + part variants for one character. Defaults are
// the olive-drab starter outfit; equipped items override per slot.
struct CosmeticLook {
    std::uint32_t torso = 0x525c40;
    std::uint32_t legs = 0x454a38;
    std::uint32_t helmet = 0x38422e;
    std::uint32_t backpack = 0x2e3328;
    std::uint32_t accent = 0xf2a007; // straps / trim / glow strips
    std::uint32_t skin = 0xb88566;
    int outfitStyle = 1;   // vest
    int helmetStyle = 1;   // MICH
    int backpackStyle = 0; // pack
    bool hasHelmet = true;
    bool hasBackpack = true;
};

inline void hexToRgb(std::uint32_t hex, float& r, float& g, float& b) {
    r = float((hex >> 16) & 0xFF) / 255.0f;
    g = float((hex >> 8) & 0xFF) / 255.0f;
    b = float(hex & 0xFF) / 255.0f;
}

// Equipped cosmetics -> look. An empty slot keeps the default part
// for helmet/backpack only when nothing was ever equipped there is
// indistinguishable from unequipped, so empty = default starter part
// (the showcase/mannequin always reads as a dressed character);
// colour/style come from the equipped item when present.
inline CosmeticLook resolveLook(const Inventory& inv) {
    CosmeticLook look;
    if (const ItemDef* d = inv.equippedDef(Slot::Torso)) {
        if (d->color) look.torso = d->color;
        if (d->accentColor) look.accent = d->accentColor;
        look.outfitStyle = d->style;
    }
    if (const ItemDef* d = inv.equippedDef(Slot::Legs)) {
        if (d->color) look.legs = d->color;
        if (d->accentColor) look.accent = d->accentColor;
    }
    if (const ItemDef* d = inv.equippedDef(Slot::Feet)) {
        if (d->accentColor) look.accent = d->accentColor;
    }
    if (const ItemDef* d = inv.equippedDef(Slot::Head)) {
        if (d->color) look.helmet = d->color;
        look.helmetStyle = d->style;
    }
    if (const ItemDef* d = inv.equippedDef(Slot::Backpack)) {
        if (d->color) look.backpack = d->color;
        if (d->accentColor) look.accent = d->accentColor;
        look.backpackStyle = d->style;
    }
    return look;
}

inline EmoteKind equippedEmote(const Inventory& inv) {
    const ItemDef* d = inv.equippedDef(Slot::Emote);
    return d ? EmoteKind(d->emote) : EmoteKind::None;
}

// Deterministic outfit for bots / remote players: same seed, same
// look on every client, no net traffic. Palettes span the shop's
// rarity range so a lobby of bots reads varied at a glance.
inline CosmeticLook lookForSeed(std::uint32_t seed) {
    struct Palette {
        std::uint32_t torso, legs, helmet, backpack, accent;
        int outfit, helmetStyle, backpackStyle;
    };
    static constexpr Palette kPalettes[] = {
        {0x525c40, 0x454a38, 0x38422e, 0x2e3328, 0xf2a007, 1, 1, 0}, // olive
        {0x8a6b42, 0x6b5433, 0x5c4a2e, 0x4a3a24, 0xd8c9a3, 0, 0, 0}, // desert
        {0x3a4a5c, 0x2e3a47, 0x24303d, 0x1f2933, 0x7fb2d9, 1, 1, 0}, // slate
        {0xd9dee2, 0xb9c2c9, 0xe8edf0, 0x9fb0ba, 0x4a90d9, 0, 1, 1}, // arctic
        {0x7a1f24, 0x3a3a40, 0x2a2a2e, 0x4d1418, 0xe8a33d, 2, 2, 0}, // crimson
        {0x2e5c3a, 0x24382a, 0x1f4029, 0x2e4a33, 0x9fd97f, 0, 0, 0}, // forest
        {0x23242e, 0x1a1b22, 0x14151c, 0x1c1e2e, 0x37e0c8, 3, 2, 3}, // neon
        {0x5c2e6b, 0x3d2447, 0x47245c, 0x33203f, 0xe548c8, 2, 4, 2}, // violet
        {0xb8860b, 0x6b5433, 0xd4af37, 0x8a6b1f, 0xfff2b0, 2, 3, 2}, // gold
        {0x707880, 0x565d63, 0x494f54, 0x3f454b, 0xe5484d, 1, 1, 1}, // urban
    };
    std::uint32_t h = seed * 2654435761u;
    h ^= h >> 13;
    const Palette& p = kPalettes[h % (sizeof(kPalettes) / sizeof(kPalettes[0]))];
    CosmeticLook look;
    look.torso = p.torso; look.legs = p.legs; look.helmet = p.helmet;
    look.backpack = p.backpack; look.accent = p.accent;
    look.outfitStyle = p.outfit;
    look.helmetStyle = p.helmetStyle;
    look.backpackStyle = p.backpackStyle;
    return look;
}

// Bots also get a signature emote (played after a kill / on patrol
// pauses); deterministic from the same seed.
inline EmoteKind emoteForSeed(std::uint32_t seed) {
    switch ((seed * 2654435761u >> 16) % 3) {
        case 0: return EmoteKind::Wave;
        case 1: return EmoteKind::Dance;
        default: return EmoteKind::Sit;
    }
}

// ---- character presets ------------------------------------------------

inline constexpr int kPresetSlots = 4;

// A saved outfit: slot -> item def id (only owned items apply).
struct CharacterPreset {
    std::string name;
    std::map<Slot, std::string> items;
    bool empty() const { return items.empty(); }
};

// ---- shop --------------------------------------------------------------

enum class BuyResult {
    Ok, UnknownItem, NotForSale, AlreadyOwned, CantAfford, BagFull,
};
inline const char* buyResultText(BuyResult r) {
    switch (r) {
        case BuyResult::Ok: return "Purchased";
        case BuyResult::UnknownItem: return "Unknown item";
        case BuyResult::NotForSale: return "Not for sale";
        case BuyResult::AlreadyOwned: return "Already owned";
        case BuyResult::CantAfford: return "Not enough currency";
        case BuyResult::BagFull: return "Inventory full";
    }
    return "";
}

// Shop offers: every priced catalog item, best rarity first, then
// cheapest. Unpriced items (starter gear) never appear.
inline std::vector<const ItemDef*> shopOffers(const ItemCatalog& catalog) {
    std::vector<const ItemDef*> out;
    for (const ItemDef* def : catalog.all())
        if (def->price > 0) out.push_back(def);
    std::sort(out.begin(), out.end(), [](const ItemDef* a, const ItemDef* b) {
        if (a->rarity != b->rarity) return a->rarity > b->rarity;
        if (a->currency != b->currency) return a->currency < b->currency;
        if (a->price != b->price) return a->price < b->price;
        return a->name < b->name;
    });
    return out;
}

// Buy one copy: checks ownership/balance first, spends, adds, and
// equips it (shop purchases are worn immediately, PUBG-style; an
// emote purchase also becomes the equipped emote). On any failure
// nothing is spent. uidOut receives the new instance uid.
inline BuyResult buyItem(Inventory& inv, const std::string& defId,
                         std::uint64_t* uidOut = nullptr,
                         std::int64_t now = 0) {
    const ItemDef* def = inv.catalog().find(defId);
    if (!def) return BuyResult::UnknownItem;
    if (def->price <= 0) return BuyResult::NotForSale;
    if (def->stackMax <= 1 && inv.owns(defId))
        return BuyResult::AlreadyOwned;
    if (inv.currency(def->currency) < def->price)
        return BuyResult::CantAfford;
    if (inv.full()) return BuyResult::BagFull;
    if (!inv.spend(def->currency, def->price))
        return BuyResult::CantAfford;
    std::uint64_t uid = inv.add(defId, 1, now);
    if (!uid) { // bag filled between check and add: refund
        inv.grant(def->currency, def->price);
        return BuyResult::BagFull;
    }
    if (def->slot != Slot::None) inv.equip(uid);
    if (uidOut) *uidOut = uid;
    return BuyResult::Ok;
}

} // namespace engine::lobby

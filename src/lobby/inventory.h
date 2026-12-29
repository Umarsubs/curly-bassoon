#pragma once

// Lobby inventory: item definitions, owned instances, equip slots and
// the character loadout. Pure data + rules; UI and persistence sit on top.

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace engine::lobby {

enum class Rarity { Common, Uncommon, Rare, Epic, Legendary, Mythic };

inline const char* rarityName(Rarity r) {
    switch (r) {
        case Rarity::Common: return "Common";
        case Rarity::Uncommon: return "Uncommon";
        case Rarity::Rare: return "Rare";
        case Rarity::Epic: return "Epic";
        case Rarity::Legendary: return "Legendary";
        case Rarity::Mythic: return "Mythic";
    }
    return "Common";
}

// PUBG-style rarity colours as 0xRRGGBB.
inline std::uint32_t rarityColor(Rarity r) {
    switch (r) {
        case Rarity::Common: return 0xb8bcc2;
        case Rarity::Uncommon: return 0x5da85d;
        case Rarity::Rare: return 0x4a90d9;
        case Rarity::Epic: return 0x9b59d0;
        case Rarity::Legendary: return 0xe8a33d;
        case Rarity::Mythic: return 0xe5484d;
    }
    return 0xb8bcc2;
}

enum class Slot {
    None,
    Head, Face, Torso, Legs, Feet, Hands, Backpack,
    PrimaryWeapon, SecondaryWeapon, Melee, Throwable,
    WeaponSkin, VehicleSkin, Emote, Spray, Banner, Title,
};

inline const char* slotName(Slot s) {
    switch (s) {
        case Slot::Head: return "Head";
        case Slot::Face: return "Face";
        case Slot::Torso: return "Torso";
        case Slot::Legs: return "Legs";
        case Slot::Feet: return "Feet";
        case Slot::Hands: return "Hands";
        case Slot::Backpack: return "Backpack";
        case Slot::PrimaryWeapon: return "Primary";
        case Slot::SecondaryWeapon: return "Secondary";
        case Slot::Melee: return "Melee";
        case Slot::Throwable: return "Throwable";
        case Slot::WeaponSkin: return "Weapon Skin";
        case Slot::VehicleSkin: return "Vehicle Skin";
        case Slot::Emote: return "Emote";
        case Slot::Spray: return "Spray";
        case Slot::Banner: return "Banner";
        case Slot::Title: return "Title";
        default: return "None";
    }
}

enum class ItemKind { Cosmetic, Weapon, Attachment, Consumable, Currency, Crate };

struct ItemDef {
    std::string id;           // stable catalog id, e.g. "head_tactical_mich"
    std::string name;         // display name
    std::string description;
    ItemKind kind = ItemKind::Cosmetic;
    Slot slot = Slot::None;   // equip slot; None = not equippable
    Rarity rarity = Rarity::Common;
    std::string model;        // xmodel/asset shown in the showcase
    std::string icon;         // UI image name
    int stackMax = 1;
    int sellValue = 0;        // soft-currency scrap value
    bool tradable = false;
    // Cosmetics + shop payload (see cosmetics.h): procedural part
    // colours/variant, shop price (0 = not for sale), emote kind.
    int price = 0;
    std::string currency = "bp"; // "bp" soft, "gcoin" premium
    std::uint32_t color = 0;       // 0xRRGGBB main part colour, 0=default
    std::uint32_t accentColor = 0; // trim/straps colour, 0=keep current
    int style = 0;                 // procedural part variant for the slot
    int emote = 0;                 // EmoteKind for Slot::Emote items
};

struct ItemInstance {
    std::uint64_t uid = 0;    // unique per owned copy; 0 = invalid
    std::string defId;
    int count = 1;
    bool favorite = false;
    bool isNew = true;
    std::int64_t acquiredAt = 0; // unix seconds
};

class ItemCatalog {
public:
    void add(ItemDef def) { defs_[def.id] = std::move(def); }
    // Remove a def (mod disabled/uninstalled). Owned instances
    // keep their defId and resolve again if the def returns.
    bool remove(const std::string& id) { return defs_.erase(id) != 0; }
    const ItemDef* find(const std::string& id) const {
        auto it = defs_.find(id);
        return it == defs_.end() ? nullptr : &it->second;
    }
    std::vector<const ItemDef*> bySlot(Slot slot) const {
        std::vector<const ItemDef*> out;
        for (auto& [id, def] : defs_)
            if (def.slot == slot) out.push_back(&def);
        return out;
    }
    size_t size() const { return defs_.size(); }
    // Every def, id order (shop grid, preset validation).
    std::vector<const ItemDef*> all() const {
        std::vector<const ItemDef*> out;
        out.reserve(defs_.size());
        for (auto& [id, def] : defs_) out.push_back(&def);
        return out;
    }

private:
    std::map<std::string, ItemDef> defs_;
};

// What the character is wearing/holding right now: slot -> instance uid.
struct Loadout {
    std::map<Slot, std::uint64_t> equipped;

    std::uint64_t get(Slot slot) const {
        auto it = equipped.find(slot);
        return it == equipped.end() ? 0 : it->second;
    }
    bool has(Slot slot) const { return get(slot) != 0; }
    void clear() { equipped.clear(); }
};

class Inventory {
public:
    explicit Inventory(const ItemCatalog& catalog) : catalog_(catalog) {}

    // Adds count copies (stacking where allowed). Returns the uid of the
    // first affected instance, or 0 if the def is unknown / bag is full.
    std::uint64_t add(const std::string& defId, int count = 1,
                      std::int64_t now = 0) {
        const ItemDef* def = catalog_.find(defId);
        if (!def || count <= 0) return 0;
        std::uint64_t firstUid = 0;
        if (def->stackMax > 1) {
            for (auto& item : items_) {
                if (item.defId != defId || item.count >= def->stackMax) continue;
                int moved = std::min(count, def->stackMax - item.count);
                item.count += moved;
                count -= moved;
                if (!firstUid) firstUid = item.uid;
                if (count == 0) return firstUid;
            }
        }
        while (count > 0) {
            if ((int)items_.size() >= capacity_) return firstUid;
            ItemInstance item;
            item.uid = nextUid_++;
            item.defId = defId;
            item.count = std::min(count, def->stackMax);
            item.acquiredAt = now;
            count -= item.count;
            if (!firstUid) firstUid = item.uid;
            items_.push_back(std::move(item));
        }
        return firstUid;
    }

    bool remove(std::uint64_t uid, int count = 1) {
        auto it = findIt(uid);
        if (it == items_.end() || count <= 0) return false;
        if (it->count > count) {
            it->count -= count;
            return true;
        }
        unequip(uid);
        items_.erase(it);
        return true;
    }

    const ItemInstance* find(std::uint64_t uid) const {
        for (auto& item : items_)
            if (item.uid == uid) return &item;
        return nullptr;
    }
    const ItemDef* defOf(std::uint64_t uid) const {
        const ItemInstance* item = find(uid);
        return item ? catalog_.find(item->defId) : nullptr;
    }
    bool owns(const std::string& defId) const {
        return std::any_of(items_.begin(), items_.end(),
                           [&](const ItemInstance& i) { return i.defId == defId; });
    }
    int countOf(const std::string& defId) const {
        int total = 0;
        for (auto& item : items_)
            if (item.defId == defId) total += item.count;
        return total;
    }

    std::vector<const ItemInstance*> items(Slot slot) const {
        std::vector<const ItemInstance*> out;
        for (auto& item : items_) {
            const ItemDef* def = catalog_.find(item.defId);
            if (def && def->slot == slot) out.push_back(&item);
        }
        return out;
    }
    const std::vector<ItemInstance>& all() const { return items_; }
    size_t size() const { return items_.size(); }
    int capacity() const { return capacity_; }
    void setCapacity(int capacity) { capacity_ = std::max(0, capacity); }
    bool full() const { return (int)items_.size() >= capacity_; }

    void setFavorite(std::uint64_t uid, bool favorite) {
        if (auto it = findIt(uid); it != items_.end()) it->favorite = favorite;
    }
    void markSeen(std::uint64_t uid) {
        if (auto it = findIt(uid); it != items_.end()) it->isNew = false;
    }
    // Persistence counterpart of markSeen: equip() marks seen, so a
    // loader restoring an equipped-but-new item sets the flag back.
    void setNew(std::uint64_t uid, bool isNew) {
        if (auto it = findIt(uid); it != items_.end()) it->isNew = isNew;
    }
    int newCount() const {
        return (int)std::count_if(items_.begin(), items_.end(),
                                  [](const ItemInstance& i) { return i.isNew; });
    }

    // ---- Equip ---------------------------------------------------------
    // Equips into the item's slot, replacing whatever was there.
    // Returns the previously equipped uid (0 if the slot was empty or
    // the item cannot be equipped).
    std::uint64_t equip(std::uint64_t uid) {
        const ItemDef* def = defOf(uid);
        if (!def || def->slot == Slot::None) return 0;
        std::uint64_t previous = loadout_.get(def->slot);
        loadout_.equipped[def->slot] = uid;
        markSeen(uid);
        return previous;
    }

    bool equipSlot(Slot slot, std::uint64_t uid) {
        const ItemDef* def = defOf(uid);
        if (!def || def->slot != slot) return false;
        loadout_.equipped[slot] = uid;
        markSeen(uid);
        return true;
    }

    void unequipSlot(Slot slot) { loadout_.equipped.erase(slot); }

    void unequip(std::uint64_t uid) {
        for (auto it = loadout_.equipped.begin(); it != loadout_.equipped.end();) {
            if (it->second == uid) it = loadout_.equipped.erase(it);
            else ++it;
        }
    }

    bool isEquipped(std::uint64_t uid) const {
        for (auto& [slot, equippedUid] : loadout_.equipped)
            if (equippedUid == uid) return true;
        return false;
    }

    const Loadout& loadout() const { return loadout_; }
    const ItemDef* equippedDef(Slot slot) const {
        return defOf(loadout_.get(slot));
    }

    // Model names for the showcase, in draw order (body pieces, weapon).
    std::vector<std::string> showcaseModels() const {
        static constexpr Slot order[] = {
            Slot::Torso, Slot::Legs, Slot::Feet, Slot::Hands,
            Slot::Head, Slot::Face, Slot::Backpack,
            Slot::PrimaryWeapon, Slot::Melee,
        };
        std::vector<std::string> out;
        for (Slot slot : order) {
            const ItemDef* def = equippedDef(slot);
            if (def && !def->model.empty()) out.push_back(def->model);
        }
        return out;
    }

    // Sort for display: equipped first, then rarity, then newest.
    void sortForDisplay() {
        std::sort(items_.begin(), items_.end(),
                  [&](const ItemInstance& a, const ItemInstance& b) {
                      bool ea = isEquipped(a.uid), eb = isEquipped(b.uid);
                      if (ea != eb) return ea;
                      const ItemDef* da = catalog_.find(a.defId);
                      const ItemDef* db = catalog_.find(b.defId);
                      Rarity ra = da ? da->rarity : Rarity::Common;
                      Rarity rb = db ? db->rarity : Rarity::Common;
                      if (ra != rb) return ra > rb;
                      return a.acquiredAt > b.acquiredAt;
                  });
    }

    // ---- Currency ------------------------------------------------------
    int currency(const std::string& id) const {
        auto it = currencies_.find(id);
        return it == currencies_.end() ? 0 : it->second;
    }
    bool spend(const std::string& id, int amount) {
        if (amount < 0 || currency(id) < amount) return false;
        currencies_[id] -= amount;
        return true;
    }
    void grant(const std::string& id, int amount) {
        if (amount > 0) currencies_[id] += amount;
    }
    const std::map<std::string, int>& currencies() const { return currencies_; }

    // ---- Persistence (profile save/load) -------------------------------
    const ItemCatalog& catalog() const { return catalog_; }

    // Empties items, loadout and currencies and restarts uid allocation.
    // Capacity is kept. Callers restoring saved uids use restore() next,
    // which advances nextUid_ past every restored uid.
    void clear() {
        items_.clear();
        loadout_.clear();
        currencies_.clear();
        nextUid_ = 1;
    }

    // Inserts an instance exactly as saved (uid, count, favorite, isNew,
    // acquiredAt), bypassing add()'s stacking. Count is clamped to the
    // def's stackMax. Returns false for an unknown def, uid 0 (or the
    // uint64 max, which would overflow uid allocation), a duplicate uid,
    // count <= 0, or a full bag.
    bool restore(const ItemInstance& item) {
        const ItemDef* def = catalog_.find(item.defId);
        if (!def || item.uid == 0 ||
            item.uid == std::numeric_limits<std::uint64_t>::max() ||
            item.count <= 0 || find(item.uid) ||
            (int)items_.size() >= capacity_)
            return false;
        ItemInstance copy = item;
        copy.count = std::min(copy.count, std::max(1, def->stackMax));
        items_.push_back(std::move(copy));
        if (item.uid >= nextUid_) nextUid_ = item.uid + 1;
        return true;
    }

    // Sets a balance outright (grant/spend are deltas). Negative amounts
    // clamp to 0; a zero balance stays in the map so save/load round-trips
    // the exact currency set.
    void setCurrency(const std::string& id, int amount) {
        if (!id.empty()) currencies_[id] = std::max(0, amount);
    }

private:
    const ItemCatalog& catalog_;
    std::vector<ItemInstance> items_;
    Loadout loadout_;
    std::map<std::string, int> currencies_;
    std::uint64_t nextUid_ = 1;
    int capacity_ = 300;

    std::vector<ItemInstance>::iterator findIt(std::uint64_t uid) {
        return std::find_if(items_.begin(), items_.end(),
                            [&](const ItemInstance& i) { return i.uid == uid; });
    }
};

} // namespace engine::lobby

#include "game/inventory.hpp"

#include "net/chat_json.hpp"

#include <algorithm>
#include <cstdio>

namespace ss {

namespace {

constexpr uint32_t kWoolColors[16] = {
    0xFFEEEEEEu, 0xFFD87F33u, 0xFFB24CD8u, 0xFF6699D8u,
    0xFFE5E533u, 0xFF7FCC19u, 0xFFF27FA5u, 0xFF4C4C4Cu,
    0xFF999999u, 0xFF4C7F99u, 0xFF7F3FB2u, 0xFF334CB2u,
    0xFF664C33u, 0xFF667F33u, 0xFF993333u, 0xFF191919u,
};

struct RawItemEntry {
    int16_t id;
    const char* name;
    const char* tag;
    uint32_t rgba;
    uint8_t max_stack;
};

constexpr RawItemEntry kKnownItems[] = {
    {1, "Stone", "STN", 0xFF888888u, 64},
    {2, "Grass Block", "GRS", 0xFF55AA44u, 64},
    {3, "Dirt", "DRT", 0xFF8B5A2Bu, 64},
    {4, "Cobblestone", "COB", 0xFF707070u, 64},
    {5, "Oak Planks", "PLK", 0xFFB8945Fu, 64},
    {17, "Log", "LOG", 0xFF6B4C2Cu, 64},
    {20, "Glass", "GLS", 0xFFAADDF0u, 64},
    {24, "Sandstone", "SND", 0xFFD8C894u, 64},
    {30, "Cobweb", "WEB", 0xFFDDDDDDu, 64},
    {35, "Wool", "WOL", 0xFFEEEEEEu, 64},
    {46, "TNT", "TNT", 0xFFDD3333u, 64},
    {49, "Obsidian", "OBS", 0xFF2B1F3Du, 64},
    {50, "Torch", "TRC", 0xFFFFCC33u, 64},
    {54, "Chest", "CHT", 0xFFC08838u, 64},
    {58, "Crafting Table", "CRF", 0xFF9E6B38u, 64},
    {95, "Stained Glass", "SGL", 0xFF99CCE0u, 64},
    {121, "End Stone", "EST", 0xFFDDDDAAu, 64},
    {130, "Ender Chest", "ECH", 0xFF203838u, 64},
    {159, "Stained Clay", "CLY", 0xFFC29078u, 64},
    {256, "Iron Shovel", "ISH", 0xFFD8D8D8u, 1},
    {257, "Iron Pickaxe", "IPK", 0xFFD8D8D8u, 1},
    {258, "Iron Axe", "IAX", 0xFFD8D8D8u, 1},
    {259, "Flint & Steel", "F&S", 0xFF888888u, 1},
    {260, "Apple", "APL", 0xFFE03333u, 64},
    {261, "Bow", "BOW", 0xFFA67B48u, 1},
    {262, "Arrow", "ARW", 0xFFD0D0B8u, 64},
    {263, "Coal", "COL", 0xFF2A2A2Au, 64},
    {264, "Diamond", "DIA", 0xFF4AEDD9u, 64},
    {265, "Iron Ingot", "IRN", 0xFFE0E0E0u, 64},
    {266, "Gold Ingot", "GLD", 0xFFFCEE4Bu, 64},
    {267, "Iron Sword", "ISW", 0xFFE8E8E8u, 1},
    {268, "Wooden Sword", "WSW", 0xFFA67B48u, 1},
    {272, "Stone Sword", "SSW", 0xFF909090u, 1},
    {276, "Diamond Sword", "DSW", 0xFF4AEDD9u, 1},
    {278, "Diamond Pickaxe", "DPK", 0xFF4AEDD9u, 1},
    {279, "Diamond Axe", "DAX", 0xFF4AEDD9u, 1},
    {280, "Stick", "STK", 0xFF8C6434u, 64},
    {282, "Mushroom Stew", "SOU", 0xFFC07050u, 1},
    {283, "Golden Sword", "GSW", 0xFFFCEE4Bu, 1},
    {297, "Bread", "BRD", 0xFFD09848u, 64},
    {298, "Leather Helmet", "LHM", 0xFF8B5A2Bu, 1},
    {299, "Leather Chestplate", "LCH", 0xFF8B5A2Bu, 1},
    {300, "Leather Leggings", "LLG", 0xFF8B5A2Bu, 1},
    {301, "Leather Boots", "LBT", 0xFF8B5A2Bu, 1},
    {302, "Chain Helmet", "CHM", 0xFF9E9E9Eu, 1},
    {303, "Chain Chestplate", "CCH", 0xFF9E9E9Eu, 1},
    {304, "Chain Leggings", "CLG", 0xFF9E9E9Eu, 1},
    {305, "Chain Boots", "CBT", 0xFF9E9E9Eu, 1},
    {306, "Iron Helmet", "IHM", 0xFFE0E0E0u, 1},
    {307, "Iron Chestplate", "ICH", 0xFFE0E0E0u, 1},
    {308, "Iron Leggings", "ILG", 0xFFE0E0E0u, 1},
    {309, "Iron Boots", "IBT", 0xFFE0E0E0u, 1},
    {310, "Diamond Helmet", "DHM", 0xFF4AEDD9u, 1},
    {311, "Diamond Chestplate", "DCH", 0xFF4AEDD9u, 1},
    {312, "Diamond Leggings", "DLG", 0xFF4AEDD9u, 1},
    {313, "Diamond Boots", "DBT", 0xFF4AEDD9u, 1},
    {320, "Cooked Porkchop", "PRK", 0xFFE88A78u, 64},
    {322, "Golden Apple", "GAP", 0xFFFFD833u, 64},
    {325, "Bucket", "BCK", 0xFFB8B8B8u, 16},
    {326, "Water Bucket", "WTR", 0xFF3388FFu, 1},
    {327, "Lava Bucket", "LAV", 0xFFFF6611u, 1},
    {332, "Snowball", "SNW", 0xFFF4F8FFu, 16},
    {339, "Paper", "PAP", 0xFFF2F2E8u, 64},
    {340, "Book", "BOK", 0xFF9E6B38u, 64},
    {341, "Slimeball", "SLM", 0xFF77DD55u, 64},
    {344, "Egg", "EGG", 0xFFF0E4C0u, 16},
    {345, "Compass", "CMP", 0xFFEE5544u, 64},
    {346, "Fishing Rod", "ROD", 0xFF9E7040u, 1},
    {347, "Clock", "CLK", 0xFFFCEE4Bu, 64},
    {351, "Dye", "DYE", 0xFF88AAEEu, 64},
    {354, "Cake", "CAK", 0xFFF8E8D8u, 1},
    {355, "Bed", "BED", 0xFFDD3333u, 1},
    {359, "Shears", "SHR", 0xFFD0D0D0u, 1},
    {364, "Steak", "STK", 0xFFB05838u, 64},
    {368, "Ender Pearl", "PRL", 0xFF1A9E8Eu, 16},
    {373, "Potion", "POT", 0xFFD455EEu, 1},
    {377, "Blaze Powder", "BLZ", 0xFFFFAA22u, 64},
    {384, "Bottle o' Enchanting", "XPB", 0xFF99FF55u, 64},
    {385, "Fire Charge", "FBL", 0xFFFF7722u, 64},
    {388, "Emerald", "EMR", 0xFF33DD66u, 64},
    {397, "Head", "HED", 0xFFDDDDAAu, 64},
    {399, "Nether Star", "STR", 0xFFFFFFCCu, 64},
    {403, "Enchanted Book", "EBK", 0xFFCC77FFu, 1},
};

void parse_display_compound(ByteReader& r, std::string& out_name, std::vector<std::string>& out_lore) {
    for (;;) {
        uint8_t ct = 0;
        if (!r.read_u8(ct) || ct == 0) break;
        std::string key;
        if (!r.read_nbt_string(key)) break;
        if (ct == 8 && key == "Name") {
            std::string raw;
            if (!r.read_nbt_string(raw)) break;
            out_name = strip_mc_formatting(raw);
        } else if (ct == 9 && key == "Lore") {
            uint8_t elem = 0;
            int32_t cnt = 0;
            if (!r.read_u8(elem) || !r.read_i32(cnt) || cnt < 0 || cnt > 4096) break;
            for (int32_t i = 0; i < cnt; ++i) {
                if (elem == 8) {
                    std::string line;
                    if (!r.read_nbt_string(line)) return;
                    if (out_lore.size() < 4u) {
                        std::string clean = strip_mc_formatting(line);
                        if (!clean.empty()) out_lore.push_back(std::move(clean));
                    }
                } else {
                    if (!r.skip_nbt_payload(elem, 2)) return;
                }
            }
        } else {
            if (!r.skip_nbt_payload(ct, 2)) break;
        }
    }
}

void extract_display_meta(const uint8_t* nbt_data, size_t nbt_len,
                          std::string& out_name, std::vector<std::string>& out_lore) {
    out_name.clear();
    out_lore.clear();
    if (!nbt_data || nbt_len <= 1u) return;
    ByteReader r(nbt_data, nbt_len);
    uint8_t root_type = 0;
    if (!r.read_u8(root_type) || root_type != 10u) return;
    std::string root_name;
    if (!r.read_nbt_string(root_name)) return;

    for (;;) {
        uint8_t ct = 0;
        if (!r.read_u8(ct) || ct == 0) break;
        std::string key;
        if (!r.read_nbt_string(key)) break;
        if (ct == 10 && key == "display") {
            parse_display_compound(r, out_name, out_lore);
        } else {
            if (!r.skip_nbt_payload(ct, 1)) break;
        }
    }
}

bool nbt_is_trivial_empty(const std::vector<uint8_t>& nbt) {
    return nbt.empty() || (nbt.size() == 1u && nbt[0] == 0u);
}

}  // namespace

ItemMeta item_meta_for(int16_t id, int16_t damage) {
    for (const RawItemEntry& e : kKnownItems) {
        if (e.id == id) {
            ItemMeta m{e.name, e.tag, e.rgba, e.max_stack};
            if (id == 35 || id == 95 || id == 159) {
                m.rgba = kWoolColors[static_cast<uint16_t>(damage) & 15u];
            } else if (id == 373 && (damage & 0x4000) != 0) {
                m.name = "Splash Potion";
                m.tag = "SPL";
            }
            return m;
        }
    }
    static thread_local char fallback_name[24];
    std::snprintf(fallback_name, sizeof(fallback_name), "Item#%d", static_cast<int>(id));
    const uint32_t h = static_cast<uint32_t>(id) * 2654435761u;
    const uint32_t col = 0xFF000000u | ((0x55u + (h & 0x7Fu)) << 16) |
                         ((0x55u + ((h >> 8) & 0x7Fu)) << 8) | (0x55u + ((h >> 16) & 0x7Fu));
    return ItemMeta{fallback_name, "ITM", col, 64};
}

bool ItemStack::can_stack_with(const ItemStack& o) const {
    if (empty() || o.empty()) return false;
    if (id != o.id || damage != o.damage) return false;
    if (nbt_is_trivial_empty(raw_nbt) && nbt_is_trivial_empty(o.raw_nbt)) return true;
    return raw_nbt == o.raw_nbt;
}

void ItemStack::write_wire(ByteWriter& w) const {
    if (empty()) {
        w.write_i16(-1);
        return;
    }
    w.write_i16(id);
    w.write_i8(count);
    w.write_i16(damage);
    if (raw_nbt.empty()) {
        w.write_u8(0);
    } else {
        w.write_bytes(raw_nbt.data(), raw_nbt.size());
    }
}

std::vector<uint8_t> ItemStack::encode_wire() const {
    ByteWriter w;
    write_wire(w);
    return std::move(w.buf);
}

bool ItemStack::read_wire(ByteReader& r, ItemStack& out) {
    out.clear();
    int16_t item_id = -1;
    if (!r.read_i16(item_id)) return false;
    if (item_id < 0) return true;
    int8_t cnt = 0;
    int16_t dmg = 0;
    if (!r.read_i8(cnt) || !r.read_i16(dmg)) return false;
    const size_t nbt_start = r.offset();
    const uint8_t* nbt_ptr = r.cursor();
    if (!r.skip_nbt(0)) return false;
    const size_t nbt_len = r.offset() - nbt_start;

    out.id = item_id;
    out.count = cnt;
    out.damage = dmg;
    out.raw_nbt.assign(nbt_ptr, nbt_ptr + nbt_len);
    extract_display_meta(out.raw_nbt.data(), out.raw_nbt.size(), out.display_name, out.lore);
    return true;
}

void InventoryState::reset_all() {
    for (auto& s : player_slots) s.clear();
    player_inv_open = false;
    container_window_id = 0;
    container_type.clear();
    container_title.clear();
    container_slot_count = 0;
    container_slots.clear();
    cursor_item.clear();
    selected_hotbar = 0;
    next_action_num = 1;
    scroller_queue.clear();
    scroller_cooldown_ticks = 0;
    last_scrolled_slot = -999;
}

int16_t InventoryState::total_view_slots() const {
    if (container_window_id != 0) {
        return static_cast<int16_t>(container_slot_count + 36);
    }
    return static_cast<int16_t>(kPlayerSlotCount);
}

const ItemStack* InventoryState::view_slot(int16_t window_slot) const {
    return const_cast<InventoryState*>(this)->view_slot_mut(window_slot);
}

ItemStack* InventoryState::view_slot_mut(int16_t window_slot) {
    if (window_slot < 0) return nullptr;
    if (container_window_id != 0) {
        const int16_t cs = static_cast<int16_t>(container_slot_count);
        if (window_slot < cs && static_cast<size_t>(window_slot) < container_slots.size()) {
            return &container_slots[static_cast<size_t>(window_slot)];
        }
        const int16_t player_idx = static_cast<int16_t>(9 + (window_slot - cs));
        if (player_idx >= 9 && static_cast<size_t>(player_idx) < kPlayerSlotCount) {
            return &player_slots[static_cast<size_t>(player_idx)];
        }
        return nullptr;
    }
    if (static_cast<size_t>(window_slot) < kPlayerSlotCount) {
        return &player_slots[static_cast<size_t>(window_slot)];
    }
    return nullptr;
}

bool InventoryState::on_held_item_slot(int8_t slot) {
    if (slot < 0 || slot >= 9) return false;
    selected_hotbar = static_cast<uint8_t>(slot);
    return true;
}

void InventoryState::on_open_window(uint8_t wid, std::string_view inv_type, std::string_view title_json, uint8_t slot_count) {
    player_inv_open = false;
    container_window_id = wid;
    container_type.assign(inv_type);
    container_title = parse_chat_component(std::string(title_json));
    if (container_title.empty()) {
        container_title.assign(inv_type);
    }
    container_slot_count = slot_count;
    container_slots.assign(slot_count, ItemStack{});
    scroller_queue.clear();
    scroller_cooldown_ticks = 0;
    last_scrolled_slot = -999;
}

void InventoryState::on_close_window(uint8_t wid) {
    if (wid == 0 || wid == container_window_id) {
        player_inv_open = false;
        container_window_id = 0;
        container_type.clear();
        container_title.clear();
        container_slot_count = 0;
        container_slots.clear();
        cursor_item.clear();
        scroller_queue.clear();
        scroller_cooldown_ticks = 0;
        last_scrolled_slot = -999;
    }
}

void InventoryState::on_set_slot(int8_t wid, int16_t slot, const ItemStack& item) {
    if (wid == -1) {
        cursor_item = item;
        return;
    }
    if (wid == -2) {
        if (slot >= 0 && slot < 9) {
            player_slots[static_cast<size_t>(36 + slot)] = item;
        } else if (slot >= 9 && static_cast<size_t>(slot) < kPlayerSlotCount) {
            player_slots[static_cast<size_t>(slot)] = item;
        }
        return;
    }
    if (wid == 0) {
        if (slot >= 0 && static_cast<size_t>(slot) < kPlayerSlotCount) {
            player_slots[static_cast<size_t>(slot)] = item;
        }
        return;
    }
    if (wid > 0 && static_cast<uint8_t>(wid) == container_window_id && container_window_id != 0) {
        if (ItemStack* s = view_slot_mut(slot)) {
            *s = item;
        }
    }
}

void InventoryState::on_window_items(uint8_t wid, const std::vector<ItemStack>& items) {
    if (wid == 0) {
        const size_t n = std::min(items.size(), kPlayerSlotCount);
        for (size_t i = 0; i < n; ++i) {
            player_slots[i] = items[i];
        }
        return;
    }
    if (wid == container_window_id && container_window_id != 0) {
        for (size_t i = 0; i < items.size(); ++i) {
            if (ItemStack* s = view_slot_mut(static_cast<int16_t>(i))) {
                *s = items[i];
            }
        }
    }
}

int16_t InventoryState::alloc_action_num() {
    int16_t a = next_action_num++;
    if (next_action_num <= 0) next_action_num = 1;
    return a;
}

bool InventoryState::shift_merge_into_range(ItemStack& src, int16_t begin_slot, int16_t end_slot, bool reverse) {
    if (src.empty()) return false;
    bool moved = false;
    const int16_t step = reverse ? -1 : 1;
    const int16_t start = reverse ? (end_slot - 1) : begin_slot;
    const int16_t stop = reverse ? (begin_slot - 1) : end_slot;
    const int max_stack = src.max_stack_size();

    if (max_stack > 1) {
        for (int16_t i = start; i != stop && !src.empty(); i += step) {
            ItemStack* dst = view_slot_mut(i);
            if (!dst || !dst->can_stack_with(src)) continue;
            const int space = max_stack - static_cast<int>(dst->count);
            if (space <= 0) continue;
            const int add = std::min<int>(space, src.count);
            dst->count = static_cast<int8_t>(dst->count + add);
            src.count = static_cast<int8_t>(src.count - add);
            if (src.count <= 0) src.clear();
            moved = true;
        }
    }
    for (int16_t i = start; i != stop && !src.empty(); i += step) {
        ItemStack* dst = view_slot_mut(i);
        if (!dst || !dst->empty()) continue;
        *dst = src;
        src.clear();
        moved = true;
    }
    return moved;
}

bool InventoryState::click_slot(int16_t slot, int8_t button, int8_t mode, InventoryClickWire& out_wire) {
    const uint8_t wid = active_window_id();
    ItemStack* target = (slot == -999) ? nullptr : view_slot_mut(slot);
    if (slot != -999 && !target) return false;

    const ItemStack pre_slot = target ? *target : ItemStack{};
    ItemStack wire_item;
    if (mode == 0 || mode == 1) {
        wire_item = pre_slot;
    }

    out_wire.window_id = wid;
    out_wire.slot = slot;
    out_wire.button = button;
    out_wire.action_num = alloc_action_num();
    out_wire.mode = mode;
    out_wire.clicked_slot_wire = wire_item.encode_wire();

    if (slot == -999 && mode == 0) {
        if (!cursor_item.empty()) {
            if (button == 0) {
                cursor_item.clear();
            } else if (button == 1) {
                cursor_item.count = static_cast<int8_t>(cursor_item.count - 1);
                if (cursor_item.count <= 0) cursor_item.clear();
            }
        }
        return true;
    }

    if (mode == 0 && target) {
        if (cursor_item.empty()) {
            if (!target->empty()) {
                if (button == 0) {
                    cursor_item = *target;
                    target->clear();
                } else if (button == 1) {
                    const int take = (target->count + 1) / 2;
                    cursor_item = *target;
                    cursor_item.count = static_cast<int8_t>(take);
                    target->count = static_cast<int8_t>(target->count - take);
                    if (target->count <= 0) target->clear();
                }
            }
        } else {
            if (target->empty()) {
                if (button == 0) {
                    *target = cursor_item;
                    cursor_item.clear();
                } else if (button == 1) {
                    *target = cursor_item;
                    target->count = 1;
                    cursor_item.count = static_cast<int8_t>(cursor_item.count - 1);
                    if (cursor_item.count <= 0) cursor_item.clear();
                }
            } else if (target->can_stack_with(cursor_item)) {
                const int max_stack = target->max_stack_size();
                const int space = max_stack - static_cast<int>(target->count);
                if (space > 0) {
                    const int put = (button == 1) ? 1 : std::min<int>(space, cursor_item.count);
                    target->count = static_cast<int8_t>(target->count + put);
                    cursor_item.count = static_cast<int8_t>(cursor_item.count - put);
                    if (cursor_item.count <= 0) cursor_item.clear();
                }
            } else if (button == 0) {
                std::swap(*target, cursor_item);
            }
        }
    } else if (mode == 1 && target && !target->empty()) {
        if (container_window_id != 0) {
            const int16_t cs = static_cast<int16_t>(container_slot_count);
            if (slot < cs) {
                shift_merge_into_range(*target, cs, static_cast<int16_t>(cs + 36), true);
            } else {
                shift_merge_into_range(*target, 0, cs, false);
            }
        } else {
            if (slot >= 36 && slot < 45) {
                shift_merge_into_range(*target, 9, 36, false);
            } else if (slot >= 9 && slot < 36) {
                shift_merge_into_range(*target, 36, 45, false);
            } else if (slot >= 0 && slot < 9) {
                shift_merge_into_range(*target, 9, 45, false);
            }
        }
    } else if (mode == 2 && target && button >= 0 && button < 9) {
        const int16_t hotbar_view_slot = (container_window_id != 0)
            ? static_cast<int16_t>(container_slot_count + 27 + button)
            : static_cast<int16_t>(36 + button);
        if (ItemStack* hb = view_slot_mut(hotbar_view_slot)) {
            if (hb != target) std::swap(*target, *hb);
        }
    } else if (mode == 4 && target && !target->empty()) {
        if (button == 1) {
            target->clear();
        } else {
            target->count = static_cast<int8_t>(target->count - 1);
            if (target->count <= 0) target->clear();
        }
    }

    return true;
}

void InventoryState::queue_item_scroller_slot(int16_t slot) {
    if (slot == last_scrolled_slot) return;
    const ItemStack* st = view_slot(slot);
    if (!st || st->empty()) return;
    if (!scroller_queue.empty() && scroller_queue.back() == slot) return;
    scroller_queue.push_back(slot);
    last_scrolled_slot = slot;
}

void InventoryState::reset_item_scroller_drag() {
    last_scrolled_slot = -999;
}

void InventoryState::flush_item_scroller_tick(const Config& cfg, std::vector<InventoryClickWire>& out_wires) {
    out_wires.clear();
    if (!cfg.item_scroller || !any_window_open()) {
        scroller_queue.clear();
        return;
    }
    if (scroller_cooldown_ticks > 0) {
        --scroller_cooldown_ticks;
    }
    if (scroller_cooldown_ticks > 0 || scroller_queue.empty()) return;

    while (!scroller_queue.empty()) {
        const int16_t slot = scroller_queue.front();
        scroller_queue.erase(scroller_queue.begin());
        const ItemStack* st = view_slot(slot);
        if (!st || st->empty()) continue;

        InventoryClickWire wire{};
        if (click_slot(slot, 0, 1, wire)) {
            out_wires.push_back(std::move(wire));
            scroller_cooldown_ticks = std::max(1, cfg.item_scroller_ticks_per_click);
            break;
        }
    }
}

void InventoryState::open_player_inventory() {
    if (container_window_id == 0) {
        player_inv_open = true;
        scroller_queue.clear();
        last_scrolled_slot = -999;
    }
}

uint8_t InventoryState::close_active_window() {
    const uint8_t wid = active_window_id();
    on_close_window(wid);
    return wid;
}

}  // namespace ss

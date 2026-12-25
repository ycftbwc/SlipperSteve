#pragma once

#include "core/config.hpp"
#include "net/byte_buf.hpp"
#include "net/protocol47.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ss {

enum class ItemUseKind : uint8_t {
    NONE = 0,
    BOW = 1,
    FOOD = 2,
    GOLDEN_APPLE = 3,
    DRINK = 4,
    SWORD_BLOCK = 5,
    THROWABLE = 6,
    BUCKET = 7,
    PLACEABLE_ITEM = 8,
    ARMOR = 9,
};

struct ItemMeta {
    const char* name;
    const char* tag;
    uint32_t rgba;
    uint8_t max_stack;
};

/// Returns built-in Minecraft 1.8.9 display metadata (name, short tag, color, stack limit).
ItemMeta item_meta_for(int16_t id, int16_t damage);

/// Classifies Minecraft 1.8.9 right-click item behavior (bow, food, gapple, potion, sword block, etc.).
ItemUseKind item_use_kind(int16_t id, int16_t damage);

/// True for blocks that normally open a UI or toggle state on vanilla right-click unless sneaking.
bool is_interactive_block(uint16_t block_id);

/// Minecraft 1.8.9 Protocol 47 Slot representation preserving exact NBT bytes for C0E/C08 round-trips.
struct ItemStack {
    int16_t id = -1;
    int8_t count = 0;
    int16_t damage = 0;
    uint8_t efficiency_level = 0;
    bool has_infinity_enchant = false;
    bool has_knockback_enchant = false;
    uint32_t leather_color = 0;  // 0xAARRGGBB dyed leather armor color, 0 if undyed
    bool enchanted = false;
    std::vector<uint8_t> raw_nbt;
    std::string display_name;
    std::vector<std::string> lore;

    bool empty() const { return id < 0 || count <= 0; }

    void clear() {
        id = -1;
        count = 0;
        damage = 0;
        efficiency_level = 0;
        has_infinity_enchant = false;
        has_knockback_enchant = false;
        leather_color = 0;
        enchanted = false;
        raw_nbt.clear();
        display_name.clear();
        lore.clear();
    }

    uint8_t max_stack_size() const {
        return empty() ? 64u : item_meta_for(id, damage).max_stack;
    }

    std::string label() const {
        if (empty()) return {};
        return display_name.empty() ? std::string(item_meta_for(id, damage).name) : display_name;
    }

    std::string_view label_view() const {
        if (empty()) return {};
        return display_name.empty() ? std::string_view(item_meta_for(id, damage).name) : std::string_view(display_name);
    }

    bool can_stack_with(const ItemStack& o) const;
    void write_wire(ByteWriter& w) const;
    void encode_wire_into(p47::SmallBytes& out) const;
    std::vector<uint8_t> encode_wire() const;
    static bool read_wire(ByteReader& r, ItemStack& out);
};

/// Wire payload fields for an outgoing C0E ClickWindow packet.
struct InventoryClickWire {
    uint8_t window_id = 0;
    int16_t slot = -1;
    int8_t button = 0;
    int16_t action_num = 1;
    int8_t mode = 0;
    std::vector<uint8_t> clicked_slot_wire;
};

/// Manages 1.8.9 player inventory (window 0), server containers (S2D..S30), and ItemScroller.
class InventoryState {
public:
    static constexpr size_t kPlayerSlotCount = 45;

    std::array<ItemStack, kPlayerSlotCount> player_slots{};

    bool player_inv_open = false;
    uint8_t container_window_id = 0;
    std::string container_type;
    std::string container_title;
    uint8_t container_slot_count = 0;
    std::vector<ItemStack> container_slots;

    ItemStack cursor_item;
    uint8_t selected_hotbar = 0;
    int16_t next_action_num = 1;

    std::vector<int16_t> scroller_queue;
    int scroller_cooldown_ticks = 0;
    int16_t last_scrolled_slot = -999;

    void reset_all();
    bool any_window_open() const { return player_inv_open || container_window_id != 0; }
    uint8_t active_window_id() const { return container_window_id != 0 ? container_window_id : 0; }
    int16_t total_view_slots() const;

    const ItemStack& held_item() const { return player_slots[36u + selected_hotbar]; }
    bool has_item(int16_t id) const;
    const ItemStack* view_slot(int16_t window_slot) const;
    ItemStack* view_slot_mut(int16_t window_slot);

    // Serverbound state updates from Protocol 47 S09 / S2D / S2E / S2F / S30
    bool on_held_item_slot(int8_t slot);
    void on_open_window(uint8_t wid, std::string_view inv_type, std::string_view title_json, uint8_t slot_count);
    void on_close_window(uint8_t wid);
    void on_set_slot(int8_t wid, int16_t slot, const ItemStack& item);
    void on_window_items(uint8_t wid, const std::vector<ItemStack>& items);

    // Client interactions producing exact C0E / ItemScroller queues
    bool click_slot(int16_t slot, int8_t button, int8_t mode, InventoryClickWire& out_wire);
    void queue_item_scroller_slot(int16_t slot);
    void reset_item_scroller_drag();
    void flush_item_scroller_tick(const Config& cfg, std::vector<InventoryClickWire>& out_wires);
    void open_player_inventory();
    uint8_t close_active_window();

private:
    int16_t alloc_action_num();
    bool shift_merge_into_range(ItemStack& src, int16_t begin_slot, int16_t end_slot, bool reverse);
};

}  // namespace ss

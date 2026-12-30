#include "game/entities.hpp"

#include "game/inventory.hpp"
#include "net/byte_buf.hpp"
#include "net/chat_json.hpp"
#include "net/protocol47.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ss {

namespace {

float mc_angle_deg(int8_t raw) {
    return static_cast<float>(static_cast<uint8_t>(raw)) * (360.0f / 256.0f);
}

float mc_pitch_deg(int8_t raw) {
    return static_cast<float>(raw) * (360.0f / 256.0f);
}

void mob_dimensions(uint8_t type, float& hw, float& h) {
    switch (type) {
        case 30: hw = 0.25f; h = 1.975f; break;  // ArmorStand
        case 52: hw = 0.7f; h = 0.9f; break;     // Spider
        case 53: hw = 1.8f; h = 10.8f; break;    // Giant
        case 54:
        case 57:
        case 66: hw = 0.3f; h = 1.95f; break;    // Zombie / PigZombie / Witch
        case 55:
        case 62: hw = 0.255f; h = 0.51f; break;  // Slime / MagmaCube, scaled by metadata
        case 56: hw = 2.0f; h = 4.0f; break;     // Ghast
        case 58: hw = 0.3f; h = 2.9f; break;     // Enderman
        case 59: hw = 0.35f; h = 0.5f; break;    // CaveSpider
        case 60:
        case 67: hw = 0.2f; h = 0.3f; break;     // Silverfish / Endermite
        case 64: hw = 0.45f; h = 3.5f; break;    // Wither
        case 65: hw = 0.25f; h = 0.9f; break;    // Bat
        case 68: hw = 0.425f; h = 0.85f; break;  // Guardian
        case 90: hw = 0.45f; h = 0.9f; break;    // Pig
        case 91:
        case 92:
        case 96: hw = 0.45f; h = 1.3f; break;    // Sheep / Cow / Mooshroom
        case 93: hw = 0.2f; h = 0.7f; break;     // Chicken
        case 94: hw = 0.475f; h = 0.95f; break;  // Squid
        case 95: hw = 0.3f; h = 0.8f; break;     // Wolf
        case 97: hw = 0.35f; h = 1.9f; break;    // SnowMan
        case 98:
        case 101: hw = 0.3f; h = 0.7f; break;    // Ocelot / Rabbit
        case 99: hw = 0.7f; h = 2.9f; break;     // IronGolem
        case 100: hw = 0.7f; h = 1.6f; break;    // Horse
        default: hw = 0.3f; h = 1.8f; break;     // Creeper, Skeleton, Blaze, Villager and Entity's default
    }
}

bool is_ageable(uint8_t type) {
    return (type >= 90 && type <= 93) || type == 95 || type == 96 || type == 98 ||
           type == 100 || type == 101 || type == 120;
}

void init_entity_fixed_pos(Entity& e, int32_t sx, int32_t sy, int32_t sz) {
    e.srv_x = sx;
    e.srv_y = sy;
    e.srv_z = sz;
    e.pos_x = e.prev_x = e.target_x = static_cast<double>(sx) / 32.0;
    e.pos_y = e.prev_y = e.target_y = static_cast<double>(sy) / 32.0;
    e.pos_z = e.prev_z = e.target_z = static_cast<double>(sz) / 32.0;
    e.lerp_steps = 0;
}

void set_entity_target_fixed(Entity& e, int32_t sx, int32_t sy, int32_t sz) {
    e.srv_x = sx;
    e.srv_y = sy;
    e.srv_z = sz;
    e.target_x = static_cast<double>(sx) / 32.0;
    e.target_y = static_cast<double>(sy) / 32.0;
    e.target_z = static_cast<double>(sz) / 32.0;
    e.lerp_steps = 3;
}

bool parse_entity_metadata(ByteReader& r, Entity& e) {
    for (;;) {
        uint8_t item = 0;
        if (!r.read_u8(item)) return false;
        if (item == 0x7Fu) return true;
        const uint8_t type = item >> 5;
        const uint8_t idx = item & 0x1Fu;
        switch (type) {
            case 0: {
                int8_t b = 0;
                if (!r.read_i8(b)) return false;
                if (idx == 0) {
                    e.on_fire = (b & 0x01) != 0;
                    e.sneaking = (b & 0x02) != 0;
                    e.invisible = (b & 0x20) != 0;
                } else if (idx == 3) {
                    e.custom_name_visible = (b != 0);
                } else if (e.kind == Entity::Kind::ARMOR_STAND && idx == 10) {
                    const uint8_t flags = static_cast<uint8_t>(b);
                    e.armor_stand_small = (flags & 0x01u) != 0u;
                    e.armor_stand_marker = (flags & 0x10u) != 0u;
                    if (e.armor_stand_marker) {
                        e.half_width = 0.0f;
                        e.height = 0.0f;
                    } else if (e.armor_stand_small) {
                        e.half_width = 0.125f;
                        e.height = 0.9875f;
                    } else {
                        e.half_width = 0.25f;
                        e.height = 1.975f;
                    }
                } else if (e.kind == Entity::Kind::MOB) {
                    if (idx == 12 && (e.mob_type == 54 || e.mob_type == 57)) {
                        if (b != 0) { e.half_width = 0.15f; e.height = 0.975f; }
                        else        { e.half_width = 0.30f; e.height = 1.95f; }
                    } else if (idx == 12 && is_ageable(e.mob_type)) {
                        mob_dimensions(e.mob_type, e.half_width, e.height);
                        if (b < 0) { e.half_width *= 0.5f; e.height *= 0.5f; }
                    } else if (idx == 13 && e.mob_type == 51) {
                        if (b == 1) { e.half_width = 0.36f; e.height = 2.535f; }
                        else        { e.half_width = 0.30f; e.height = 1.80f; }
                    } else if (idx == 16 && (e.mob_type == 55 || e.mob_type == 62)) {
                        const int sz = std::clamp(static_cast<int>(static_cast<uint8_t>(b)), 1, 16);
                        e.half_width = 0.255f * static_cast<float>(sz);
                        e.height = 0.51f * static_cast<float>(sz);
                    }
                }
                break;
            }
            case 1: if (!r.skip(2)) return false; break;
            case 2: if (!r.skip(4)) return false; break;
            case 3: {
                float fv = 0.0f;
                if (!r.read_f32(fv)) return false;
                if (idx == 6 && (e.kind == Entity::Kind::PLAYER || e.kind == Entity::Kind::MOB)) {
                    e.dead = (fv <= 0.0f);
                }
                break;
            }
            case 4: {
                std::string s;
                if (!r.read_string(s)) return false;
                if (idx == 2 && e.kind != Entity::Kind::PLAYER) {
                    e.name = strip_mc_formatting(s);
                }
                break;
            }
            case 5: if (!r.skip_slot()) return false; break;
            case 6: if (!r.skip(12)) return false; break;
            default: return false;
        }
    }
}

}  // namespace

void EntityManager::clear() {
    entities.clear();
}

void EntityManager::tick() {
    for (auto& [eid, e] : entities) {
        (void)eid;
        e.prev_x = e.pos_x;
        e.prev_y = e.pos_y;
        e.prev_z = e.pos_z;
        e.prev_yaw = e.yaw;
        e.prev_head_yaw = e.head_yaw;
        if (e.lerp_steps > 0) {
            const double inv = 1.0 / static_cast<double>(e.lerp_steps);
            e.pos_x += (e.target_x - e.pos_x) * inv;
            e.pos_y += (e.target_y - e.pos_y) * inv;
            e.pos_z += (e.target_z - e.pos_z) * inv;
            --e.lerp_steps;
        }
        if (e.hurt_ticks > 0) --e.hurt_ticks;
        if (e.swing_ticks > 0) --e.swing_ticks;
    }
}

const Entity* EntityManager::find(int32_t id) const {
    auto it = entities.find(id);
    return (it == entities.end()) ? nullptr : &it->second;
}

bool EntityManager::handle_packet(int32_t id, const uint8_t* data, size_t size) {
    ByteReader r(data, size);
    switch (id) {
        case p47::kS_SpawnPlayer: {
            int32_t eid = 0, x = 0, y = 0, z = 0;
            uint8_t uuid[16]{};
            int8_t yaw_b = 0, pitch_b = 0;
            int16_t cur_item = -1;
            if (!r.read_varint(eid) || r.remaining() < 16u) return true;
            std::memcpy(uuid, r.cursor(), 16u);
            r.skip(16u);
            if (!r.read_i32(x) || !r.read_i32(y) || !r.read_i32(z) ||
                !r.read_i8(yaw_b) || !r.read_i8(pitch_b) || !r.read_i16(cur_item)) {
                return true;
            }
            Entity& e = entities[eid];
            e = Entity{};
            e.id = eid;
            e.kind = Entity::Kind::PLAYER;
            std::memcpy(e.uuid, uuid, 16u);
            init_entity_fixed_pos(e, x, y, z);
            e.yaw = mc_angle_deg(yaw_b);
            e.prev_yaw = e.yaw;
            e.head_yaw = e.yaw;
            e.prev_head_yaw = e.head_yaw;
            e.pitch = mc_pitch_deg(pitch_b);
            e.half_width = 0.3f;
            e.height = 1.8f;
            e.equipment_id[0] = (cur_item > 0) ? cur_item : -1;
            parse_entity_metadata(r, e);
            return true;
        }
        case p47::kS_SpawnMob: {
            int32_t eid = 0, x = 0, y = 0, z = 0;
            uint8_t type = 0;
            int8_t yaw_b = 0, pitch_b = 0, head_b = 0;
            int16_t vx = 0, vy = 0, vz = 0;
            if (!r.read_varint(eid) || !r.read_u8(type) ||
                !r.read_i32(x) || !r.read_i32(y) || !r.read_i32(z) ||
                !r.read_i8(yaw_b) || !r.read_i8(pitch_b) || !r.read_i8(head_b) ||
                !r.read_i16(vx) || !r.read_i16(vy) || !r.read_i16(vz)) {
                return true;
            }
            (void)vx;
            (void)vy;
            (void)vz;
            Entity& e = entities[eid];
            e = Entity{};
            e.id = eid;
            e.kind = (type == 30) ? Entity::Kind::ARMOR_STAND : Entity::Kind::MOB;
            e.mob_type = type;
            init_entity_fixed_pos(e, x, y, z);
            e.yaw = mc_angle_deg(yaw_b);
            e.prev_yaw = e.yaw;
            e.pitch = mc_pitch_deg(pitch_b);
            e.head_yaw = mc_angle_deg(head_b);
            e.prev_head_yaw = e.head_yaw;
            mob_dimensions(type, e.half_width, e.height);
            parse_entity_metadata(r, e);
            return true;
        }
        case p47::kS_SpawnObject: {
            int32_t eid = 0, x = 0, y = 0, z = 0, obj_data = 0;
            int8_t type = 0, pitch_b = 0, yaw_b = 0;
            if (!r.read_varint(eid) || !r.read_i8(type) ||
                !r.read_i32(x) || !r.read_i32(y) || !r.read_i32(z) ||
                !r.read_i8(pitch_b) || !r.read_i8(yaw_b) || !r.read_i32(obj_data)) {
                return true;
            }
            Entity& e = entities[eid];
            e = Entity{};
            e.id = eid;
            e.mob_type = static_cast<uint8_t>(type);
            init_entity_fixed_pos(e, x, y, z);
            e.yaw = mc_angle_deg(yaw_b);
            e.prev_yaw = e.yaw;
            e.head_yaw = e.yaw;
            e.prev_head_yaw = e.head_yaw;
            e.pitch = mc_pitch_deg(pitch_b);
            if (type == 2) {
                e.kind = Entity::Kind::ITEM;
                e.half_width = 0.125f;
                e.height = 0.25f;
            } else if (type == 63) {
                e.kind = Entity::Kind::PROJECTILE;
                e.half_width = 0.5f;
                e.height = 1.0f;
            } else if (type == 64) {
                e.kind = Entity::Kind::PROJECTILE;
                e.half_width = 0.15625f;
                e.height = 0.3125f;
            } else if (type == 60 || type == 61 || type == 62 ||
                       type == 65 || type == 66 || type == 73 || type == 90) {
                e.kind = Entity::Kind::PROJECTILE;
                e.half_width = 0.125f;
                e.height = 0.25f;
            } else if (type == 78) {
                e.kind = Entity::Kind::ARMOR_STAND;
                e.half_width = 0.25f;
                e.height = 1.975f;
            } else if (type == 51) {
                e.kind = Entity::Kind::OTHER;
                e.half_width = 1.0f;
                e.height = 2.0f;
                e.pickable = true;
            } else if (type == 71) {
                // Item frame: 12x12 px plate centered on the block, 1/32 off the wall behind it
                constexpr int kFrontX[4] = {0, -1, 0, 1};  // S W N E
                constexpr int kFrontZ[4] = {1, 0, -1, 0};
                const int f = obj_data & 3;
                const bool z_axis = (kFrontZ[f] != 0);
                e.kind = Entity::Kind::OTHER;
                e.half_width = z_axis ? 0.375f : 0.03125f;
                e.half_depth = z_axis ? 0.03125f : 0.375f;
                e.height = 0.75f;
                e.pickable = true;
                e.pos_x = std::floor(e.pos_x) + 0.5 - kFrontX[f] * 0.46875;
                e.pos_y = std::floor(e.pos_y) + 0.125;
                e.pos_z = std::floor(e.pos_z) + 0.5 - kFrontZ[f] * 0.46875;
                e.prev_x = e.target_x = e.pos_x;
                e.prev_y = e.target_y = e.pos_y;
                e.prev_z = e.target_z = e.pos_z;
            } else {
                e.kind = Entity::Kind::OTHER;
                e.pickable = true;
                switch (type) {
                    case 1:  e.half_width = 0.75f; e.height = 0.6f; break;   // boat
                    case 10: e.half_width = 0.49f; e.height = 0.7f; break;   // minecart
                    case 50:
                    case 70: e.half_width = 0.49f; e.height = 0.98f; break;  // primed TNT, falling block
                    default: e.half_width = 0.125f; e.height = 0.25f; e.pickable = false; break;
                }
            }
            return true;
        }
        case p47::kS_DestroyEntities: {
            int32_t cnt = 0;
            if (!r.read_varint(cnt) || cnt < 0 || cnt > 65536) return true;
            for (int32_t i = 0; i < cnt; ++i) {
                int32_t eid = 0;
                if (!r.read_varint(eid)) break;
                entities.erase(eid);
            }
            return true;
        }
        case p47::kS_CollectItem: {
            int32_t collected = 0, collector = 0;
            if (r.read_varint(collected) && r.read_varint(collector)) {
                (void)collector;
                entities.erase(collected);
            }
            return true;
        }
        case p47::kS_EntityRelMove: {
            int32_t eid = 0;
            int8_t dx = 0, dy = 0, dz = 0;
            bool og = false;
            if (r.read_varint(eid) && r.read_i8(dx) && r.read_i8(dy) && r.read_i8(dz) && r.read_bool(og)) {
                if (auto it = entities.find(eid); it != entities.end()) {
                    set_entity_target_fixed(it->second, it->second.srv_x + dx, it->second.srv_y + dy, it->second.srv_z + dz);
                    it->second.on_ground = og;
                }
            }
            return true;
        }
        case p47::kS_EntityLook: {
            int32_t eid = 0;
            int8_t yb = 0, pb = 0;
            bool og = false;
            if (r.read_varint(eid) && r.read_i8(yb) && r.read_i8(pb) && r.read_bool(og)) {
                if (auto it = entities.find(eid); it != entities.end()) {
                    it->second.yaw = mc_angle_deg(yb);
                    it->second.pitch = mc_pitch_deg(pb);
                    it->second.on_ground = og;
                }
            }
            return true;
        }
        case p47::kS_EntityMoveLook: {
            int32_t eid = 0;
            int8_t dx = 0, dy = 0, dz = 0, yb = 0, pb = 0;
            bool og = false;
            if (r.read_varint(eid) && r.read_i8(dx) && r.read_i8(dy) && r.read_i8(dz) &&
                r.read_i8(yb) && r.read_i8(pb) && r.read_bool(og)) {
                if (auto it = entities.find(eid); it != entities.end()) {
                    set_entity_target_fixed(it->second, it->second.srv_x + dx, it->second.srv_y + dy, it->second.srv_z + dz);
                    it->second.yaw = mc_angle_deg(yb);
                    it->second.pitch = mc_pitch_deg(pb);
                    it->second.on_ground = og;
                }
            }
            return true;
        }
        case p47::kS_EntityTeleport: {
            int32_t eid = 0, x = 0, y = 0, z = 0;
            int8_t yb = 0, pb = 0;
            bool og = false;
            if (r.read_varint(eid) && r.read_i32(x) && r.read_i32(y) && r.read_i32(z) &&
                r.read_i8(yb) && r.read_i8(pb) && r.read_bool(og)) {
                if (auto it = entities.find(eid); it != entities.end()) {
                    const double nx = static_cast<double>(x) / 32.0;
                    const double ny = static_cast<double>(y) / 32.0;
                    const double nz = static_cast<double>(z) / 32.0;
                    const double dx = nx - it->second.pos_x;
                    const double dy = ny - it->second.pos_y;
                    const double dz = nz - it->second.pos_z;
                    if (dx * dx + dy * dy + dz * dz > 100.0) {
                        init_entity_fixed_pos(it->second, x, y, z);
                    } else if (std::abs(dx) < 0.03125 && std::abs(dy) < 0.015625 && std::abs(dz) < 0.03125) {
                        it->second.srv_x = x;
                        it->second.srv_y = y;
                        it->second.srv_z = z;
                        it->second.target_x = it->second.pos_x;
                        it->second.target_y = it->second.pos_y;
                        it->second.target_z = it->second.pos_z;
                        it->second.lerp_steps = 3;
                    } else {
                        set_entity_target_fixed(it->second, x, y, z);
                    }
                    it->second.yaw = mc_angle_deg(yb);
                    it->second.pitch = mc_pitch_deg(pb);
                    it->second.on_ground = og;
                }
            }
            return true;
        }
        case p47::kS_EntityHeadLook: {
            int32_t eid = 0;
            int8_t hy = 0;
            if (r.read_varint(eid) && r.read_i8(hy)) {
                if (auto it = entities.find(eid); it != entities.end()) {
                    it->second.head_yaw = mc_angle_deg(hy);
                }
            }
            return true;
        }
        case p47::kS_Animation: {
            int32_t eid = 0;
            uint8_t anim = 0;
            if (r.read_varint(eid) && r.read_u8(anim)) {
                if (anim == 0) {
                    if (auto it = entities.find(eid); it != entities.end()) {
                        it->second.swing_ticks = 6;
                    }
                }
            }
            return true;
        }
        case p47::kS_EntityStatus: {
            int32_t eid = 0;
            int8_t status = 0;
            if (r.read_i32(eid) && r.read_i8(status)) {
                if (status == 2) {
                    if (auto it = entities.find(eid); it != entities.end()) {
                        if (it->second.hurt_ticks < 6) {
                            it->second.hurt_ticks = 10;
                        }
                    }
                } else if (status == 3) {
                    if (auto it = entities.find(eid); it != entities.end()) {
                        it->second.dead = true;
                    }
                }
            }
            return true;
        }
        case p47::kS_EntityEquipment: {
            int32_t eid = 0;
            int16_t slot = 0;
            ItemStack item;
            if (r.read_varint(eid) && r.read_i16(slot) && ItemStack::read_wire(r, item)) {
                if (slot >= 0 && slot < 5) {
                    if (auto it = entities.find(eid); it != entities.end()) {
                        if (item.empty()) {
                            it->second.equipment_id[slot] = -1;
                            it->second.equipment_damage[slot] = 0;
                            it->second.equipment_rgba[slot] = 0;
                            it->second.equipment_enchant_mask &= static_cast<uint8_t>(~(1u << slot));
                        } else {
                            it->second.equipment_id[slot] = item.id;
                            it->second.equipment_damage[slot] = item.damage;
                            it->second.equipment_rgba[slot] = item.leather_color;
                            if (item.enchanted) {
                                it->second.equipment_enchant_mask |= static_cast<uint8_t>(1u << slot);
                            } else {
                                it->second.equipment_enchant_mask &= static_cast<uint8_t>(~(1u << slot));
                            }
                        }
                    }
                }
            }
            return true;
        }
        case p47::kS_EntityMetadata: {
            int32_t eid = 0;
            if (r.read_varint(eid)) {
                if (auto it = entities.find(eid); it != entities.end()) {
                    parse_entity_metadata(r, it->second);
                }
            }
            return true;
        }
        default:
            return false;
    }
}

}  // namespace ss

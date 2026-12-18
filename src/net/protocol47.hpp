#pragma once

#include "net/byte_buf.hpp"

#include <cstdint>
#include <string_view>
#include <vector>

namespace ss::p47 {

struct RawPacket {
    int32_t id = 0;
    std::vector<uint8_t> data;
};

// Handshake & Login IDs
constexpr int32_t kC_Handshake = 0x00;
constexpr int32_t kC_LoginStart = 0x00;

constexpr int32_t kS_LoginDisconnect = 0x00;
constexpr int32_t kS_EncryptionRequest = 0x01;
constexpr int32_t kS_LoginSuccess = 0x02;
constexpr int32_t kS_SetCompression = 0x03;

// Play Clientbound IDs (Protocol 47)
constexpr int32_t kS_KeepAlive = 0x00;
constexpr int32_t kS_JoinGame = 0x01;
constexpr int32_t kS_Chat = 0x02;
constexpr int32_t kS_UpdateTime = 0x03;
constexpr int32_t kS_EntityEquipment = 0x04;
constexpr int32_t kS_SpawnPosition = 0x05;
constexpr int32_t kS_UpdateHealth = 0x06;
constexpr int32_t kS_Respawn = 0x07;
constexpr int32_t kS_PlayerPosLook = 0x08;
constexpr int32_t kS_HeldItemSlot = 0x09;
constexpr int32_t kS_Animation = 0x0B;
constexpr int32_t kS_SpawnPlayer = 0x0C;
constexpr int32_t kS_CollectItem = 0x0D;
constexpr int32_t kS_SpawnObject = 0x0E;
constexpr int32_t kS_SpawnMob = 0x0F;
constexpr int32_t kS_EntityVelocity = 0x12;
constexpr int32_t kS_DestroyEntities = 0x13;
constexpr int32_t kS_EntityRelMove = 0x15;
constexpr int32_t kS_EntityLook = 0x16;
constexpr int32_t kS_EntityMoveLook = 0x17;
constexpr int32_t kS_EntityTeleport = 0x18;
constexpr int32_t kS_EntityHeadLook = 0x19;
constexpr int32_t kS_EntityStatus = 0x1A;
constexpr int32_t kS_EntityMetadata = 0x1C;
constexpr int32_t kS_EntityEffect = 0x1D;
constexpr int32_t kS_RemoveEntityEffect = 0x1E;
constexpr int32_t kS_EntityProperties = 0x20;
constexpr int32_t kS_MapChunk = 0x21;
constexpr int32_t kS_MultiBlockChange = 0x22;
constexpr int32_t kS_BlockChange = 0x23;
constexpr int32_t kS_MapChunkBulk = 0x26;
constexpr int32_t kS_Explosion = 0x27;
constexpr int32_t kS_ChangeGameState = 0x2B;
constexpr int32_t kS_OpenWindow = 0x2D;
constexpr int32_t kS_CloseWindow = 0x2E;
constexpr int32_t kS_SetSlot = 0x2F;
constexpr int32_t kS_WindowItems = 0x30;
constexpr int32_t kS_ConfirmTransaction = 0x32;
constexpr int32_t kS_PlayerListItem = 0x38;
constexpr int32_t kS_PlayerAbilities = 0x39;
constexpr int32_t kS_TabComplete = 0x3A;
constexpr int32_t kS_ScoreboardObjective = 0x3B;
constexpr int32_t kS_UpdateScore = 0x3C;
constexpr int32_t kS_DisplayScoreboard = 0x3D;
constexpr int32_t kS_Teams = 0x3E;
constexpr int32_t kS_CustomPayload = 0x3F;
constexpr int32_t kS_Disconnect = 0x40;
constexpr int32_t kS_Title = 0x45;
constexpr int32_t kS_PlaySetCompression = 0x46;
constexpr int32_t kS_PlayerListHeaderFooter = 0x47;
constexpr int32_t kS_ResourcePackSend = 0x48;

// Play Serverbound IDs (Protocol 47)
constexpr int32_t kC_KeepAlive = 0x00;
constexpr int32_t kC_Chat = 0x01;
constexpr int32_t kC_UseEntity = 0x02;
constexpr int32_t kC_Flying = 0x03;
constexpr int32_t kC_Position = 0x04;
constexpr int32_t kC_Look = 0x05;
constexpr int32_t kC_PosLook = 0x06;
constexpr int32_t kC_PlayerDigging = 0x07;
constexpr int32_t kC_PlayerBlockPlacement = 0x08;
constexpr int32_t kC_HeldItemChange = 0x09;
constexpr int32_t kC_Animation = 0x0A;
constexpr int32_t kC_EntityAction = 0x0B;
constexpr int32_t kC_CloseWindow = 0x0D;
constexpr int32_t kC_ClickWindow = 0x0E;
constexpr int32_t kC_ConfirmTransaction = 0x0F;
constexpr int32_t kC_TabComplete = 0x14;
constexpr int32_t kC_ClientSettings = 0x15;
constexpr int32_t kC_ClientStatus = 0x16;
constexpr int32_t kC_CustomPayload = 0x17;
constexpr int32_t kC_ResourcePackStatus = 0x19;

inline RawPacket build_handshake(int32_t proto_ver, std::string_view host, uint16_t port, int32_t next_state) {
    ByteWriter w;
    w.write_varint(proto_ver);
    w.write_string(host);
    w.write_u16(port);
    w.write_varint(next_state);
    return {kC_Handshake, std::move(w.buf)};
}

inline RawPacket build_login_start(std::string_view username) {
    ByteWriter w;
    w.write_string(username);
    return {kC_LoginStart, std::move(w.buf)};
}

inline RawPacket build_keep_alive(int32_t keep_alive_id) {
    ByteWriter w;
    w.write_varint(keep_alive_id);
    return {kC_KeepAlive, std::move(w.buf)};
}

inline RawPacket build_chat(std::string_view msg) {
    ByteWriter w;
    if (msg.size() > 100u) msg = msg.substr(0, 100u);
    w.write_string(msg);
    return {kC_Chat, std::move(w.buf)};
}

inline RawPacket build_flying(bool on_ground) {
    ByteWriter w;
    w.write_bool(on_ground);
    return {kC_Flying, std::move(w.buf)};
}

inline RawPacket build_position(double x, double y, double z, bool on_ground) {
    ByteWriter w;
    w.write_f64(x);
    w.write_f64(y);
    w.write_f64(z);
    w.write_bool(on_ground);
    return {kC_Position, std::move(w.buf)};
}

inline RawPacket build_look(float yaw, float pitch, bool on_ground) {
    ByteWriter w;
    w.write_f32(yaw);
    w.write_f32(pitch);
    w.write_bool(on_ground);
    return {kC_Look, std::move(w.buf)};
}

inline RawPacket build_pos_look(double x, double y, double z, float yaw, float pitch, bool on_ground) {
    ByteWriter w;
    w.write_f64(x);
    w.write_f64(y);
    w.write_f64(z);
    w.write_f32(yaw);
    w.write_f32(pitch);
    w.write_bool(on_ground);
    return {kC_PosLook, std::move(w.buf)};
}

inline RawPacket build_confirm_transaction(int8_t window_id, int16_t action, bool accepted) {
    ByteWriter w;
    w.write_i8(window_id);
    w.write_i16(action);
    w.write_bool(accepted);
    return {kC_ConfirmTransaction, std::move(w.buf)};
}

inline RawPacket build_tab_complete(std::string_view text) {
    ByteWriter w;
    w.write_string(text);
    w.write_bool(false);  // no looked-at block
    return {kC_TabComplete, std::move(w.buf)};
}

inline RawPacket build_client_settings(std::string_view locale, int8_t view_dist, int8_t chat_flags, bool chat_colors, uint8_t skin_parts) {
    ByteWriter w;
    w.write_string(locale);
    w.write_i8(view_dist);
    w.write_i8(chat_flags);
    w.write_bool(chat_colors);
    w.write_u8(skin_parts);
    return {kC_ClientSettings, std::move(w.buf)};
}

inline RawPacket build_client_status(int32_t action) {
    ByteWriter w;
    w.write_varint(action);
    return {kC_ClientStatus, std::move(w.buf)};
}

inline RawPacket build_custom_payload_brand(std::string_view brand) {
    ByteWriter w;
    w.write_string("MC|Brand");
    w.write_string(brand);
    return {kC_CustomPayload, std::move(w.buf)};
}

inline RawPacket build_resource_pack_status(std::string_view hash, int32_t result) {
    ByteWriter w;
    w.write_string(hash);
    w.write_varint(result);
    return {kC_ResourcePackStatus, std::move(w.buf)};
}

inline RawPacket build_player_digging(int32_t status, int32_t x, int32_t y, int32_t z, int8_t face) {
    ByteWriter w;
    w.write_varint(status);
    w.write_position(x, y, z);
    w.write_i8(face);
    return {kC_PlayerDigging, std::move(w.buf)};
}

inline RawPacket build_block_placement(int32_t x, int32_t y, int32_t z, int8_t dir,
                                       const uint8_t* slot_bytes, size_t slot_len,
                                       int8_t cx = 0, int8_t cy = 0, int8_t cz = 0) {
    ByteWriter w;
    w.write_position(x, y, z);
    w.write_i8(dir);
    w.write_bytes(slot_bytes, slot_len);
    w.write_i8(cx);
    w.write_i8(cy);
    w.write_i8(cz);
    return {kC_PlayerBlockPlacement, std::move(w.buf)};
}

inline RawPacket build_held_item_change(int16_t slot) {
    ByteWriter w;
    w.write_i16(slot);
    return {kC_HeldItemChange, std::move(w.buf)};
}

inline RawPacket build_close_window(uint8_t window_id) {
    ByteWriter w;
    w.write_u8(window_id);
    return {kC_CloseWindow, std::move(w.buf)};
}

inline RawPacket build_click_window(uint8_t window_id, int16_t slot, int8_t button,
                                    int16_t action_num, int8_t mode,
                                    const uint8_t* slot_bytes, size_t slot_len) {
    ByteWriter w;
    w.write_u8(window_id);
    w.write_i16(slot);
    w.write_i8(button);
    w.write_i16(action_num);
    w.write_i8(mode);
    w.write_bytes(slot_bytes, slot_len);
    return {kC_ClickWindow, std::move(w.buf)};
}

inline RawPacket build_animation() {
    return {kC_Animation, {}};
}

inline RawPacket build_use_entity_attack(int32_t target_id) {
    ByteWriter w;
    w.write_varint(target_id);
    w.write_varint(1);
    return {kC_UseEntity, std::move(w.buf)};
}

inline RawPacket build_use_entity_interact(int32_t target_id) {
    ByteWriter w;
    w.write_varint(target_id);
    w.write_varint(0);
    return {kC_UseEntity, std::move(w.buf)};
}

inline RawPacket build_use_entity_interact_at(int32_t target_id, float hx, float hy, float hz) {
    ByteWriter w;
    w.write_varint(target_id);
    w.write_varint(2);
    w.write_f32(hx);
    w.write_f32(hy);
    w.write_f32(hz);
    return {kC_UseEntity, std::move(w.buf)};
}

inline RawPacket build_entity_action(int32_t entity_id, int32_t action_id, int32_t jump_boost = 0) {
    ByteWriter w;
    w.write_varint(entity_id);
    w.write_varint(action_id);
    w.write_varint(jump_boost);
    return {kC_EntityAction, std::move(w.buf)};
}

}  // namespace ss::p47

#pragma once

#include "render/sky_tiles.hpp"

#include <cstdint>
#include <string_view>
#include <vector>

namespace ss {

struct HudQuad {
    float x, y, w, h;
    uint32_t uv0;   // packUnorm2x16(u0, v0)
    uint32_t uv1;   // packUnorm2x16(u1, v1)
    uint8_t r, g, b, a;
};
static_assert(sizeof(HudQuad) == 28, "HudQuad must be 28 bytes");

class HudRenderer {
public:
    HudRenderer() = default;
    ~HudRenderer();

    HudRenderer(const HudRenderer&) = delete;
    HudRenderer& operator=(const HudRenderer&) = delete;

    bool init();
    void destroy();

    void begin_frame(uint32_t frame_slot);
    void upload_item_atlas(const uint8_t* rgba512x256);
    void push_rect(float x, float y, float w, float h, uint32_t rgba);
    void push_textured_rect(float x, float y, float w, float h,
                            float u0, float v0, float u1, float v1, uint32_t rgba = 0xFFFFFFFFu);
    void push_text(float x, float y, float scale, uint32_t rgba, std::string_view text);
    /// 1x text with a 1 px drop shadow, one quad per glyph.
    void push_text_shadowed(float x, float y, uint32_t rgba, std::string_view text);
    void push_crosshair(uint32_t win_w, uint32_t win_h, uint32_t rgba = 0xE6FFFFFFu);
    void push_hitmarker(uint32_t win_w, uint32_t win_h, uint32_t rgba = 0xFF33EEFFu);
    void push_cursor(float x, float y);
    void end_and_draw(uint32_t win_w, uint32_t win_h, bool already_2d_state = false, SkyTiles* sky = nullptr);
    uint32_t last_quad_count() const { return last_quad_count_; }

private:
    struct GlyphUV {
        uint32_t uv0;
        uint32_t uv1;
    };

    static constexpr uint32_t kHudSlots = 4;
    static constexpr uint32_t kMaxQuads = 8192;

    uint32_t program_ = 0;
    int32_t u_screen_loc_ = -1;
    uint32_t vao_ = 0;
    uint32_t atlas_tex_ = 0;
    uint32_t ring_vbo_ = 0;
    HudQuad* ring_ptr_ = nullptr;
    std::vector<HudQuad> staging_;
    std::vector<HudQuad> last_uploaded_;
    uint32_t cached_slot_ = 0;
    uint32_t cached_count_ = 0;
    uint64_t cached_hash_ = 0;
    TileMask cached_tiles_{};
    uint32_t cached_tiles_w_ = 0;
    uint32_t cached_tiles_h_ = 0;
    uint32_t last_quad_count_ = 0;
    uint32_t last_win_w_ = 0;
    uint32_t last_win_h_ = 0;

    uint32_t white_uv_ = 0;
    uint32_t cursor_uv0_ = 0;
    uint32_t cursor_uv1_ = 0;
    GlyphUV glyph_uv_[95]{};
    GlyphUV shadow_uv_[95]{};
};

}  // namespace ss

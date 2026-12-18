#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

typedef struct __GLsync* GLsync;

namespace ss {

struct alignas(4) HudQuad {
    float x, y, w, h;
    float u0, v0, u1, v1;
    uint32_t rgba;
    uint32_t mode;  // 0 = solid color rect, 1 = font glyph alpha, 2 = item atlas RGBA
};
static_assert(sizeof(HudQuad) == 40, "HudQuad must be 40 bytes");

class HudRenderer {
public:
    HudRenderer() = default;
    ~HudRenderer();

    HudRenderer(const HudRenderer&) = delete;
    HudRenderer& operator=(const HudRenderer&) = delete;

    bool init();
    void destroy();

    void begin_frame();
    void upload_item_atlas(const uint8_t* rgba512x256);
    void push_rect(float x, float y, float w, float h, uint32_t rgba);
    void push_textured_rect(float x, float y, float w, float h,
                            float u0, float v0, float u1, float v1, uint32_t rgba = 0xFFFFFFFFu);
    void push_text(float x, float y, float scale, uint32_t rgba, std::string_view text);
    void push_crosshair(uint32_t win_w, uint32_t win_h, uint32_t rgba = 0xE6FFFFFFu);
    void push_hitmarker(uint32_t win_w, uint32_t win_h, uint32_t rgba = 0xFF33EEFFu);
    void push_cursor(float x, float y);
    void end_and_draw(uint32_t win_w, uint32_t win_h);

private:
    static constexpr uint32_t kInFlight = 2;
    static constexpr uint32_t kMaxQuads = 8192;

    uint32_t program_ = 0;
    int32_t u_screen_loc_ = -1;
    uint32_t vao_ = 0;
    uint32_t font_tex_ = 0;
    uint32_t item_tex_ = 0;
    uint32_t ssbo_[kInFlight]{};
    HudQuad* ssbo_ptr_[kInFlight]{};
    GLsync fences_[kInFlight]{};
    uint32_t frame_idx_ = 0;

    std::vector<HudQuad> quads_;
};

}  // namespace ss

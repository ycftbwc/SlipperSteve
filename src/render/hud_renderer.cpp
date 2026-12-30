#include "render/hud_renderer.hpp"
#include "render/gl_loader.hpp"
#include "render/shader_cache.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace ss {

namespace {

// Crisp public-domain 8x8 bitmap font for ASCII 0x20..0x7E (95 glyphs, 8 rows each).
// Bit 7 (0x80) is leftmost pixel of each row.
constexpr uint8_t kFont8x8[95][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, // ' '
    {0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00}, // '!'
    {0x36,0x36,0x00,0x00,0x00,0x00,0x00,0x00}, // '"'
    {0x36,0x36,0x7F,0x36,0x7F,0x36,0x36,0x00}, // '#'
    {0x0C,0x3E,0x03,0x1E,0x30,0x1F,0x0C,0x00}, // '$'
    {0x00,0x63,0x33,0x18,0x0C,0x66,0x63,0x00}, // '%'
    {0x1C,0x36,0x1C,0x6E,0x3B,0x33,0x6E,0x00}, // '&'
    {0x06,0x06,0x03,0x00,0x00,0x00,0x00,0x00}, // '\''
    {0x18,0x0C,0x06,0x06,0x06,0x0C,0x18,0x00}, // '('
    {0x06,0x0C,0x18,0x18,0x18,0x0C,0x06,0x00}, // ')'
    {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}, // '*'
    {0x00,0x0C,0x0C,0x3F,0x0C,0x0C,0x00,0x00}, // '+'
    {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C,0x06}, // ','
    {0x00,0x00,0x00,0x3F,0x00,0x00,0x00,0x00}, // '-'
    {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C,0x00}, // '.'
    {0x60,0x30,0x18,0x0C,0x06,0x03,0x01,0x00}, // '/'
    {0x3E,0x63,0x73,0x7B,0x6F,0x67,0x3E,0x00}, // '0'
    {0x0C,0x0E,0x0C,0x0C,0x0C,0x0C,0x3F,0x00}, // '1'
    {0x1E,0x33,0x30,0x1C,0x06,0x33,0x3F,0x00}, // '2'
    {0x1E,0x33,0x30,0x1C,0x30,0x33,0x1E,0x00}, // '3'
    {0x38,0x3C,0x36,0x33,0x7F,0x30,0x78,0x00}, // '4'
    {0x3F,0x03,0x1F,0x30,0x30,0x33,0x1E,0x00}, // '5'
    {0x1C,0x06,0x03,0x1F,0x33,0x33,0x1E,0x00}, // '6'
    {0x3F,0x33,0x30,0x18,0x0C,0x0C,0x0C,0x00}, // '7'
    {0x1E,0x33,0x33,0x1E,0x33,0x33,0x1E,0x00}, // '8'
    {0x1E,0x33,0x33,0x3E,0x30,0x18,0x0E,0x00}, // '9'
    {0x00,0x0C,0x0C,0x00,0x00,0x0C,0x0C,0x00}, // ':'
    {0x00,0x0C,0x0C,0x00,0x00,0x0C,0x0C,0x06}, // ';'
    {0x18,0x0C,0x06,0x03,0x06,0x0C,0x18,0x00}, // '<'
    {0x00,0x00,0x3F,0x00,0x00,0x3F,0x00,0x00}, // '='
    {0x06,0x0C,0x18,0x30,0x18,0x0C,0x06,0x00}, // '>'
    {0x1E,0x33,0x30,0x18,0x0C,0x00,0x0C,0x00}, // '?'
    {0x3E,0x63,0x7B,0x7B,0x7B,0x03,0x1E,0x00}, // '@'
    {0x0C,0x1E,0x33,0x33,0x3F,0x33,0x33,0x00}, // 'A'
    {0x3F,0x66,0x66,0x3E,0x66,0x66,0x3F,0x00}, // 'B'
    {0x3C,0x66,0x03,0x03,0x03,0x66,0x3C,0x00}, // 'C'
    {0x1F,0x36,0x66,0x66,0x66,0x36,0x1F,0x00}, // 'D'
    {0x7F,0x46,0x16,0x1E,0x16,0x46,0x7F,0x00}, // 'E'
    {0x7F,0x46,0x16,0x1E,0x16,0x06,0x0F,0x00}, // 'F'
    {0x3C,0x66,0x03,0x03,0x73,0x66,0x7C,0x00}, // 'G'
    {0x33,0x33,0x33,0x3F,0x33,0x33,0x33,0x00}, // 'H'
    {0x1E,0x0C,0x0C,0x0C,0x0C,0x0C,0x1E,0x00}, // 'I'
    {0x78,0x30,0x30,0x30,0x33,0x33,0x1E,0x00}, // 'J'
    {0x67,0x66,0x36,0x1E,0x36,0x66,0x67,0x00}, // 'K'
    {0x0F,0x06,0x06,0x06,0x46,0x66,0x7F,0x00}, // 'L'
    {0x63,0x77,0x7F,0x7F,0x6B,0x63,0x63,0x00}, // 'M'
    {0x63,0x67,0x6F,0x7B,0x73,0x63,0x63,0x00}, // 'N'
    {0x1C,0x36,0x63,0x63,0x63,0x36,0x1C,0x00}, // 'O'
    {0x3F,0x66,0x66,0x3E,0x06,0x06,0x0F,0x00}, // 'P'
    {0x1E,0x33,0x33,0x33,0x3B,0x1E,0x38,0x00}, // 'Q'
    {0x3F,0x66,0x66,0x3E,0x36,0x66,0x67,0x00}, // 'R'
    {0x1E,0x33,0x07,0x0E,0x38,0x33,0x1E,0x00}, // 'S'
    {0x3F,0x2D,0x0C,0x0C,0x0C,0x0C,0x1E,0x00}, // 'T'
    {0x33,0x33,0x33,0x33,0x33,0x33,0x3F,0x00}, // 'U'
    {0x33,0x33,0x33,0x33,0x33,0x1E,0x0C,0x00}, // 'V'
    {0x63,0x63,0x63,0x6B,0x7F,0x77,0x63,0x00}, // 'W'
    {0x63,0x63,0x36,0x1C,0x1C,0x36,0x63,0x00}, // 'X'
    {0x33,0x33,0x33,0x1E,0x0C,0x0C,0x1E,0x00}, // 'Y'
    {0x7F,0x63,0x31,0x18,0x4C,0x66,0x7F,0x00}, // 'Z'
    {0x1E,0x06,0x06,0x06,0x06,0x06,0x1E,0x00}, // '['
    {0x03,0x06,0x0C,0x18,0x30,0x60,0x40,0x00}, // '\\'
    {0x1E,0x18,0x18,0x18,0x18,0x18,0x1E,0x00}, // ']'
    {0x08,0x1C,0x36,0x63,0x00,0x00,0x00,0x00}, // '^'
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF}, // '_'
    {0x0C,0x0C,0x18,0x00,0x00,0x00,0x00,0x00}, // '`'
    {0x00,0x00,0x1E,0x30,0x3E,0x33,0x6E,0x00}, // 'a'
    {0x07,0x06,0x06,0x3E,0x66,0x66,0x3B,0x00}, // 'b'
    {0x00,0x00,0x1E,0x33,0x03,0x33,0x1E,0x00}, // 'c'
    {0x38,0x30,0x30,0x3E,0x33,0x33,0x6E,0x00}, // 'd'
    {0x00,0x00,0x1E,0x33,0x3F,0x03,0x1E,0x00}, // 'e'
    {0x1C,0x36,0x06,0x0F,0x06,0x06,0x0F,0x00}, // 'f'
    {0x00,0x00,0x6E,0x33,0x33,0x3E,0x30,0x1F}, // 'g'
    {0x07,0x06,0x36,0x6E,0x66,0x66,0x67,0x00}, // 'h'
    {0x0C,0x00,0x0E,0x0C,0x0C,0x0C,0x1E,0x00}, // 'i'
    {0x30,0x00,0x30,0x30,0x30,0x33,0x33,0x1E}, // 'j'
    {0x07,0x06,0x66,0x36,0x1E,0x36,0x67,0x00}, // 'k'
    {0x0E,0x0C,0x0C,0x0C,0x0C,0x0C,0x1E,0x00}, // 'l'
    {0x00,0x00,0x33,0x7F,0x7F,0x6B,0x63,0x00}, // 'm'
    {0x00,0x00,0x1F,0x33,0x33,0x33,0x33,0x00}, // 'n'
    {0x00,0x00,0x1E,0x33,0x33,0x33,0x1E,0x00}, // 'o'
    {0x00,0x00,0x3B,0x66,0x66,0x3E,0x06,0x0F}, // 'p'
    {0x00,0x00,0x6E,0x33,0x33,0x3E,0x30,0x78}, // 'q'
    {0x00,0x00,0x3B,0x6E,0x66,0x06,0x0F,0x00}, // 'r'
    {0x00,0x00,0x3E,0x03,0x1E,0x30,0x1F,0x00}, // 's'
    {0x08,0x0C,0x3E,0x0C,0x0C,0x2C,0x18,0x00}, // 't'
    {0x00,0x00,0x33,0x33,0x33,0x33,0x6E,0x00}, // 'u'
    {0x00,0x00,0x33,0x33,0x33,0x1E,0x0C,0x00}, // 'v'
    {0x00,0x00,0x63,0x6B,0x7F,0x7F,0x36,0x00}, // 'w'
    {0x00,0x00,0x63,0x36,0x1C,0x36,0x63,0x00}, // 'x'
    {0x00,0x00,0x33,0x33,0x33,0x3E,0x30,0x1F}, // 'y'
    {0x00,0x00,0x3F,0x19,0x0C,0x26,0x3F,0x00}, // 'z'
    {0x38,0x0C,0x0C,0x07,0x0C,0x0C,0x38,0x00}, // '{'
    {0x18,0x18,0x18,0x00,0x18,0x18,0x18,0x00}, // '|'
    {0x07,0x0C,0x0C,0x38,0x0C,0x0C,0x07,0x00}, // '}'
    {0x6E,0x3B,0x00,0x00,0x00,0x00,0x00,0x00}, // '~'
};

// Note: Our 8x8 bitmap above uses LSB-left (standard IBM/VGA font bit-order: bit 0 is left pixel!).
// Wait: let's unpack with `(row_byte >> col) & 1u` so '1' -> 0x0C,0x0E,... (LSB is left, e.g., 0x0E = 01110b with bit 1,2,3!).
// Let's verify 'L' = {0x0F,0x06,0x06,0x06,0x46,0x66,0x7F,0x00}:
// bit 0..3 = 0x0F (horizontal serif top? wait 0x0F=00001111, 0x06=00000110, 0x7F=01111111 -> LSB on left = vertical bar on left!). Yes! LSB = left!

const char* kHudVS = R"GLSL(#version 460 core
layout(location = 0) in vec4 aRect;
layout(location = 1) in uvec2 aUV;
layout(location = 2) in vec4 aColor;
uniform vec2 uScreen;
layout(location = 0) flat out vec4 vColor;
layout(location = 1) out vec2 vUV;

void main() {
    vec2 corner = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1));
    vec2 px = aRect.xy + corner * aRect.zw;
    gl_Position = vec4(px * uScreen + vec2(-1.0, 1.0), 0.0, 1.0);
    vUV = mix(unpackUnorm2x16(aUV.x), unpackUnorm2x16(aUV.y), corner);
    vColor = aColor;
}
)GLSL";

const char* kHudFS = R"GLSL(#version 460 core
layout(binding = 1) uniform sampler2D uHudAtlas;
layout(location = 0) flat in vec4 vColor;
layout(location = 1) in vec2 vUV;
layout(location = 0) out vec4 outColor;

void main() {
    outColor = textureLod(uHudAtlas, vUV, 0.0) * vColor;
}
)GLSL";

inline uint32_t pack_unorm2x16(float a, float b) {
    const uint32_t ua = static_cast<uint32_t>(std::clamp(a, 0.0f, 1.0f) * 65535.0f + 0.5f);
    const uint32_t ub = static_cast<uint32_t>(std::clamp(b, 0.0f, 1.0f) * 65535.0f + 0.5f);
    return (ua & 0xFFFFu) | ((ub & 0xFFFFu) << 16u);
}

constexpr const char* kCursorBmp[17] = {
    "#           ",
    "##          ",
    "#.#         ",
    "#..#        ",
    "#...#       ",
    "#....#      ",
    "#.....#     ",
    "#......#    ",
    "#.......#   ",
    "#........#  ",
    "#.....##### ",
    "#..#..#     ",
    "#.# #..#    ",
    "##  #..#    ",
    "#    #..#   ",
    "     #..#   ",
    "      ##    ",
};

uint64_t hash_bytes_fast(const void* data, size_t nbytes) {
    uint64_t h = 0x9E3779B97F4A7C15ULL ^ static_cast<uint64_t>(nbytes);
    const auto* p = static_cast<const uint8_t*>(data);
    while (nbytes >= 8u) {
        uint64_t w = 0;
        std::memcpy(&w, p, 8u);
        h ^= w;
        h *= 0xBF58476D1CE4E5B9ULL;
        h ^= (h >> 31u);
        p += 8u;
        nbytes -= 8u;
    }
    if (nbytes > 0u) {
        uint64_t w = 0;
        std::memcpy(&w, p, nbytes);
        h ^= w;
        h *= 0x94D049BB133111EBULL;
        h ^= (h >> 31u);
    }
    return h;
}

}  // namespace

HudRenderer::~HudRenderer() {
    destroy();
}

bool HudRenderer::init() {
    program_ = gl::build_or_load_cached_program("hud_v2", kHudVS, kHudFS);
    if (!program_) return false;
    u_screen_loc_ = gl::glGetUniformLocation(program_, "uScreen");

    const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    const GLsizeiptr bytes = static_cast<GLsizeiptr>(kHudSlots * kMaxQuads * sizeof(HudQuad));
    gl::glCreateBuffers(1, &ring_vbo_);
    gl::glNamedBufferStorage(ring_vbo_, bytes, nullptr, flags);
    ring_ptr_ = static_cast<HudQuad*>(gl::glMapNamedBufferRange(ring_vbo_, 0, bytes, flags));
    if (!ring_ptr_) return false;

    gl::glCreateVertexArrays(1, &vao_);
    gl::glVertexArrayVertexBuffer(vao_, 0, ring_vbo_, 0, static_cast<GLsizei>(sizeof(HudQuad)));
    gl::glEnableVertexArrayAttrib(vao_, 0);
    gl::glVertexArrayAttribFormat(vao_, 0, 4, GL_FLOAT, GL_FALSE, 0);
    gl::glVertexArrayAttribBinding(vao_, 0, 0);
    gl::glEnableVertexArrayAttrib(vao_, 1);
    gl::glVertexArrayAttribIFormat(vao_, 1, 2, GL_UNSIGNED_INT, 16);
    gl::glVertexArrayAttribBinding(vao_, 1, 0);
    gl::glEnableVertexArrayAttrib(vao_, 2);
    gl::glVertexArrayAttribFormat(vao_, 2, 4, GL_UNSIGNED_BYTE, GL_TRUE, 24);
    gl::glVertexArrayAttribBinding(vao_, 2, 0);
    gl::glVertexArrayBindingDivisor(vao_, 0, 1);

    staging_.reserve(1024u);
    last_uploaded_.reserve(1024u);

    // Unified 512x320 RGBA8 atlas: y=0..255 item icons, y=256..319 font + solid white + cursor
    std::vector<uint8_t> atlas_bot(512u * 64u * 4u, 0u);
    for (int g = 0; g < 95; ++g) {
        const int gx = (g % 16) * 8;
        const int gy = (g / 16) * 8;
        for (int row = 0; row < 8; ++row) {
            const uint8_t bits = kFont8x8[g][row];
            for (int col = 0; col < 8; ++col) {
                const size_t idx = (static_cast<size_t>(gy + row) * 512u + static_cast<size_t>(gx + col)) * 4u;
                atlas_bot[idx + 0] = 255u;
                atlas_bot[idx + 1] = 255u;
                atlas_bot[idx + 2] = 255u;
                atlas_bot[idx + 3] = ((bits >> col) & 1u) ? 255u : 0u;
            }
        }
        const float u0 = static_cast<float>(gx) / 512.0f;
        const float v0 = (256.0f + static_cast<float>(gy)) / 320.0f;
        const float u1 = static_cast<float>(gx + 8) / 512.0f;
        const float v1 = (256.0f + static_cast<float>(gy + 8)) / 320.0f;
        glyph_uv_[g] = {pack_unorm2x16(u0, v0), pack_unorm2x16(u1, v1)};
    }

    // From (160, 256): 9x9 glyphs with their shadow baked in at (+1, +1)
    for (int g = 0; g < 95; ++g) {
        const int gx = 160 + (g % 32) * 9;
        const int gy = (g / 32) * 9;
        auto put = [&](int px, int py, uint8_t rgb, uint8_t alpha) {
            const size_t idx = (static_cast<size_t>(gy + py) * 512u + static_cast<size_t>(gx + px)) * 4u;
            atlas_bot[idx + 0] = atlas_bot[idx + 1] = atlas_bot[idx + 2] = rgb;
            atlas_bot[idx + 3] = alpha;
        };
        for (int pass = 0; pass < 2; ++pass) {
            for (int row = 0; row < 8; ++row) {
                for (int col = 0; col < 8; ++col) {
                    if (((kFont8x8[g][row] >> col) & 1u) == 0u) continue;
                    if (pass == 0) put(col + 1, row + 1, 0u, 0xCCu);
                    else put(col, row, 255u, 255u);
                }
            }
        }
        shadow_uv_[g] = {pack_unorm2x16(static_cast<float>(gx) / 512.0f, (256.0f + static_cast<float>(gy)) / 320.0f),
                         pack_unorm2x16(static_cast<float>(gx + 9) / 512.0f, (265.0f + static_cast<float>(gy)) / 320.0f)};
    }

    // Pixel (128, 256): solid white texel for colored solid rectangles
    {
        const size_t widx = 128u * 4u;
        atlas_bot[widx + 0] = 255u;
        atlas_bot[widx + 1] = 255u;
        atlas_bot[widx + 2] = 255u;
        atlas_bot[widx + 3] = 255u;
        white_uv_ = pack_unorm2x16(128.5f / 512.0f, 256.5f / 320.0f);
    }

    // Rect (144, 256, 12, 17): pixel-art arrow cursor
    for (int r = 0; r < 17; ++r) {
        for (int c = 0; c < 12; ++c) {
            const char ch = kCursorBmp[r][c];
            if (ch == ' ') continue;
            const size_t cidx = (static_cast<size_t>(r) * 512u + static_cast<size_t>(144 + c)) * 4u;
            const uint8_t v = (ch == '#') ? 0u : 255u;
            atlas_bot[cidx + 0] = v;
            atlas_bot[cidx + 1] = v;
            atlas_bot[cidx + 2] = v;
            atlas_bot[cidx + 3] = 255u;
        }
    }
    cursor_uv0_ = pack_unorm2x16(144.0f / 512.0f, 256.0f / 320.0f);
    cursor_uv1_ = pack_unorm2x16(156.0f / 512.0f, 273.0f / 320.0f);

    gl::glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl::glCreateTextures(GL_TEXTURE_2D, 1, &atlas_tex_);
    gl::glTextureStorage2D(atlas_tex_, 1, GL_RGBA8, 512, 320);
    gl::glTextureSubImage2D(atlas_tex_, 0, 0, 256, 512, 64, GL_RGBA, GL_UNSIGNED_BYTE, atlas_bot.data());
    gl::glTextureParameteri(atlas_tex_, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl::glTextureParameteri(atlas_tex_, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl::glTextureParameteri(atlas_tex_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl::glTextureParameteri(atlas_tex_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl::glBindTextureUnit(1, atlas_tex_);
    gl::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    return true;
}

void HudRenderer::destroy() {
    if (ring_vbo_) {
        if (ring_ptr_) gl::glUnmapNamedBuffer(ring_vbo_);
        gl::glDeleteBuffers(1, &ring_vbo_);
        ring_vbo_ = 0;
        ring_ptr_ = nullptr;
    }
    staging_.clear();
    last_uploaded_.clear();
    cached_count_ = 0;
    cached_hash_ = 0;
    last_quad_count_ = 0;
    if (atlas_tex_) {
        gl::glDeleteTextures(1, &atlas_tex_);
        atlas_tex_ = 0;
    }
    if (vao_) {
        gl::glDeleteVertexArrays(1, &vao_);
        vao_ = 0;
    }
    if (program_) {
        gl::glDeleteProgram(program_);
        program_ = 0;
    }
}

void HudRenderer::begin_frame(uint32_t) {
    staging_.clear();
}

void HudRenderer::upload_item_atlas(const uint8_t* rgba512x256) {
    if (!atlas_tex_ || !rgba512x256) return;
    gl::glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl::glTextureSubImage2D(atlas_tex_, 0, 0, 0, 512, 256, GL_RGBA, GL_UNSIGNED_BYTE, rgba512x256);
}

void HudRenderer::push_rect(float x, float y, float w, float h, uint32_t rgba) {
    if (staging_.size() >= kMaxQuads) return;
    staging_.push_back({
        x, y, w, h, white_uv_, white_uv_,
        static_cast<uint8_t>(rgba & 0xFFu),
        static_cast<uint8_t>((rgba >> 8u) & 0xFFu),
        static_cast<uint8_t>((rgba >> 16u) & 0xFFu),
        static_cast<uint8_t>((rgba >> 24u) & 0xFFu)
    });
}

void HudRenderer::push_textured_rect(
    float x, float y, float w, float h,
    float u0, float v0, float u1, float v1, uint32_t rgba) {
    if (staging_.size() >= kMaxQuads) return;
    constexpr float kItemVScale = 256.0f / 320.0f;
    staging_.push_back({
        x, y, w, h,
        pack_unorm2x16(u0, v0 * kItemVScale),
        pack_unorm2x16(u1, v1 * kItemVScale),
        static_cast<uint8_t>(rgba & 0xFFu),
        static_cast<uint8_t>((rgba >> 8u) & 0xFFu),
        static_cast<uint8_t>((rgba >> 16u) & 0xFFu),
        static_cast<uint8_t>((rgba >> 24u) & 0xFFu)
    });
}

void HudRenderer::push_text(float x, float y, float scale, uint32_t rgba, std::string_view text) {
    const float adv = 8.0f * scale;
    const uint8_t cr = static_cast<uint8_t>(rgba & 0xFFu);
    const uint8_t cg = static_cast<uint8_t>((rgba >> 8u) & 0xFFu);
    const uint8_t cb = static_cast<uint8_t>((rgba >> 16u) & 0xFFu);
    const uint8_t ca = static_cast<uint8_t>((rgba >> 24u) & 0xFFu);
    float cx = x;
    for (unsigned char ch : text) {
        if (staging_.size() >= kMaxQuads) break;
        if (ch == '\n') {
            cx = x;
            y += adv + 2.0f;
            continue;
        }
        if (ch < 0x20u || ch > 0x7Eu) ch = '?';
        if (ch != ' ') {
            const GlyphUV& guv = glyph_uv_[ch - 0x20u];
            staging_.push_back({cx, y, adv, adv, guv.uv0, guv.uv1, cr, cg, cb, ca});
        }
        cx += adv;
    }
}

void HudRenderer::push_text_shadowed(float x, float y, uint32_t rgba, std::string_view text) {
    for (unsigned char ch : text) {
        if (staging_.size() >= kMaxQuads) break;
        if (ch < 0x20u || ch > 0x7Eu) ch = '?';
        if (ch != ' ') {
            const GlyphUV& guv = shadow_uv_[ch - 0x20u];
            staging_.push_back({x, y, 9.0f, 9.0f, guv.uv0, guv.uv1,
                                static_cast<uint8_t>(rgba & 0xFFu), static_cast<uint8_t>((rgba >> 8u) & 0xFFu),
                                static_cast<uint8_t>((rgba >> 16u) & 0xFFu), static_cast<uint8_t>((rgba >> 24u) & 0xFFu)});
        }
        x += 8.0f;
    }
}

void HudRenderer::push_crosshair(uint32_t win_w, uint32_t win_h, uint32_t rgba) {
    const float cx = static_cast<float>(win_w) * 0.5f;
    const float cy = static_cast<float>(win_h) * 0.5f;
    push_rect(cx - 5.0f, cy - 1.0f, 10.0f, 2.0f, rgba);
    push_rect(cx - 1.0f, cy - 5.0f, 2.0f, 10.0f, rgba);
}

void HudRenderer::push_hitmarker(uint32_t win_w, uint32_t win_h, uint32_t rgba) {
    const float cx = static_cast<float>(win_w) * 0.5f;
    const float cy = static_cast<float>(win_h) * 0.5f;
    // 4 crisp diagonal hitmarker ticks (2 steps per corner, 0 extra draw calls)
    push_rect(cx - 6.0f, cy - 6.0f, 2.0f, 2.0f, rgba);
    push_rect(cx - 8.0f, cy - 8.0f, 2.0f, 2.0f, rgba);
    push_rect(cx + 4.0f, cy - 6.0f, 2.0f, 2.0f, rgba);
    push_rect(cx + 6.0f, cy - 8.0f, 2.0f, 2.0f, rgba);
    push_rect(cx - 6.0f, cy + 4.0f, 2.0f, 2.0f, rgba);
    push_rect(cx - 8.0f, cy + 6.0f, 2.0f, 2.0f, rgba);
    push_rect(cx + 4.0f, cy + 4.0f, 2.0f, 2.0f, rgba);
    push_rect(cx + 6.0f, cy + 6.0f, 2.0f, 2.0f, rgba);
}

void HudRenderer::push_cursor(float x, float y) {
    if (staging_.size() >= kMaxQuads) return;
    staging_.push_back({
        std::floor(x), std::floor(y), 12.0f, 17.0f,
        cursor_uv0_, cursor_uv1_, 255u, 255u, 255u, 255u
    });
}

void HudRenderer::end_and_draw(uint32_t win_w, uint32_t win_h, bool already_2d_state, SkyTiles* sky) {
    last_quad_count_ = static_cast<uint32_t>(staging_.size());
    if (last_quad_count_ == 0u || !ring_ptr_) {
        if (already_2d_state) {
            gl::glEnable(GL_CULL_FACE);
            gl::glEnable(GL_DEPTH_TEST);
        }
        return;
    }

    const size_t bytes = static_cast<size_t>(last_quad_count_) * sizeof(HudQuad);
    const uint64_t h = hash_bytes_fast(staging_.data(), bytes);
    const bool hit =
        (cached_count_ == last_quad_count_ &&
         cached_hash_ == h &&
         std::memcmp(staging_.data(), last_uploaded_.data(), bytes) == 0);
    if (!hit) {
        cached_slot_ = (cached_slot_ + 1u) % kHudSlots;
        std::memcpy(ring_ptr_ + static_cast<size_t>(cached_slot_) * kMaxQuads, staging_.data(), bytes);
        last_uploaded_ = staging_;
        cached_count_ = last_quad_count_;
        cached_hash_ = h;
    }
    if (sky) {
        if (!hit || cached_tiles_w_ != win_w || cached_tiles_h_ != win_h) {
            SkyTiles t = *sky;
            t.begin_frame();
            for (const HudQuad& q : staging_) t.mark_rect_top_left(q.x, q.y, q.x + q.w, q.y + q.h);
            cached_tiles_ = t.touched();
            cached_tiles_w_ = win_w;
            cached_tiles_h_ = win_h;
        }
        sky->merge(cached_tiles_);
    }

    if (!already_2d_state) {
        gl::glDisable(GL_DEPTH_TEST);
        gl::glDisable(GL_CULL_FACE);
    }
    gl::glEnable(GL_BLEND);

    gl::glUseProgram(program_);
    if (win_w != last_win_w_ || win_h != last_win_h_) {
        last_win_w_ = win_w;
        last_win_h_ = win_h;
        gl::glUniform2f(u_screen_loc_, 2.0f / static_cast<float>(win_w), -2.0f / static_cast<float>(win_h));
    }
    gl::glBindVertexArray(vao_);
    gl::glDrawArraysInstancedBaseInstance(
        GL_TRIANGLE_STRIP, 0, 4,
        static_cast<GLsizei>(last_quad_count_),
        cached_slot_ * kMaxQuads);

    gl::glDisable(GL_BLEND);
    gl::glEnable(GL_CULL_FACE);
    gl::glEnable(GL_DEPTH_TEST);
}

}  // namespace ss

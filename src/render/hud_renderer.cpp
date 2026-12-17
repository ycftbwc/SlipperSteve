#include "render/hud_renderer.hpp"
#include "render/gl_loader.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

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
struct HudQuad {
    float x, y, w, h;
    float u0, v0, u1, v1;
    uint rgba;
    uint mode;
};
layout(std430, binding = 2) readonly buffer HudBuffer {
    HudQuad quads[];
};
uniform vec2 uScreen;
layout(location = 0) out vec4 vColor;
layout(location = 1) out vec2 vUV;
layout(location = 2) flat out uint vMode;

const vec2 kCorners[6] = vec2[6](
    vec2(0.0, 0.0), vec2(0.0, 1.0), vec2(1.0, 1.0),
    vec2(0.0, 0.0), vec2(1.0, 1.0), vec2(1.0, 0.0)
);

void main() {
    HudQuad q = quads[gl_InstanceID];
    vec2 c = kCorners[gl_VertexID];
    vec2 px = vec2(q.x + c.x * q.w, q.y + c.y * q.h);
    vec2 ndc = vec2((px.x / uScreen.x) * 2.0 - 1.0, 1.0 - (px.y / uScreen.y) * 2.0);
    gl_Position = vec4(ndc, 0.0, 1.0);
    vUV = mix(vec2(q.u0, q.v0), vec2(q.u1, q.v1), c);
    vColor = unpackUnorm4x8(q.rgba);
    vMode = q.mode;
}
)GLSL";

const char* kHudFS = R"GLSL(#version 460 core
layout(binding = 0) uniform sampler2D uFontTex;
layout(binding = 1) uniform sampler2D uItemTex;
layout(location = 0) in vec4 vColor;
layout(location = 1) in vec2 vUV;
layout(location = 2) flat in uint vMode;
layout(location = 0) out vec4 outColor;

void main() {
    if (vMode == 2u) {
        outColor = texture(uItemTex, vUV) * vColor;
    } else if (vMode == 1u) {
        outColor = vec4(vColor.rgb, vColor.a * texture(uFontTex, vUV).r);
    } else {
        outColor = vColor;
    }
}
)GLSL";

GLuint compile_hud_shader(GLenum type, const char* src) {
    GLuint sh = gl::glCreateShader(type);
    gl::glShaderSource(sh, 1, &src, nullptr);
    gl::glCompileShader(sh);
    GLint ok = 0;
    gl::glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024]{};
        gl::glGetShaderInfoLog(sh, sizeof(log), nullptr, log);
        std::fprintf(stderr, "HUD shader compile error: %s\n", log);
        gl::glDeleteShader(sh);
        return 0;
    }
    return sh;
}

}  // namespace

HudRenderer::~HudRenderer() {
    destroy();
}

bool HudRenderer::init() {
    GLuint vs = compile_hud_shader(GL_VERTEX_SHADER, kHudVS);
    GLuint fs = compile_hud_shader(GL_FRAGMENT_SHADER, kHudFS);
    if (!vs || !fs) {
        if (vs) gl::glDeleteShader(vs);
        if (fs) gl::glDeleteShader(fs);
        return false;
    }
    program_ = gl::glCreateProgram();
    gl::glAttachShader(program_, vs);
    gl::glAttachShader(program_, fs);
    gl::glLinkProgram(program_);
    gl::glDeleteShader(vs);
    gl::glDeleteShader(fs);

    GLint ok = 0;
    gl::glGetProgramiv(program_, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024]{};
        gl::glGetProgramInfoLog(program_, sizeof(log), nullptr, log);
        std::fprintf(stderr, "HUD program link error: %s\n", log);
        gl::glDeleteProgram(program_);
        program_ = 0;
        return false;
    }
    u_screen_loc_ = gl::glGetUniformLocation(program_, "uScreen");

    gl::glCreateVertexArrays(1, &vao_);

    const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    const GLsizeiptr bytes = static_cast<GLsizeiptr>(kMaxQuads * sizeof(HudQuad));
    for (uint32_t i = 0; i < kInFlight; ++i) {
        gl::glCreateBuffers(1, &ssbo_[i]);
        gl::glNamedBufferStorage(ssbo_[i], bytes, nullptr, flags);
        ssbo_ptr_[i] = static_cast<HudQuad*>(gl::glMapNamedBufferRange(ssbo_[i], 0, bytes, flags));
        if (!ssbo_ptr_[i]) return false;
    }

    // Build 128x64 GL_R8 glyph atlas (16 columns x 6 rows of 8x8 glyphs)
    uint8_t atlas[128 * 64]{};
    for (int g = 0; g < 95; ++g) {
        const int gx = (g % 16) * 8;
        const int gy = (g / 16) * 8;
        for (int row = 0; row < 8; ++row) {
            const uint8_t bits = kFont8x8[g][row];
            for (int col = 0; col < 8; ++col) {
                atlas[(gy + row) * 128 + (gx + col)] = ((bits >> col) & 1u) ? 255u : 0u;
            }
        }
    }
    gl::glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl::glCreateTextures(GL_TEXTURE_2D, 1, &font_tex_);
    gl::glTextureStorage2D(font_tex_, 1, GL_R8, 128, 64);
    gl::glTextureSubImage2D(font_tex_, 0, 0, 0, 128, 64, GL_RED, GL_UNSIGNED_BYTE, atlas);
    gl::glTextureParameteri(font_tex_, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl::glTextureParameteri(font_tex_, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    gl::glCreateTextures(GL_TEXTURE_2D, 1, &item_tex_);
    gl::glTextureStorage2D(item_tex_, 1, GL_RGBA8, 256, 256);
    gl::glTextureParameteri(item_tex_, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl::glTextureParameteri(item_tex_, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl::glTextureParameteri(item_tex_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl::glTextureParameteri(item_tex_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    quads_.reserve(kMaxQuads);
    return true;
}

void HudRenderer::destroy() {
    for (uint32_t i = 0; i < kInFlight; ++i) {
        if (fences_[i]) {
            gl::glDeleteSync(fences_[i]);
            fences_[i] = nullptr;
        }
        if (ssbo_[i]) {
            if (ssbo_ptr_[i]) gl::glUnmapNamedBuffer(ssbo_[i]);
            gl::glDeleteBuffers(1, &ssbo_[i]);
            ssbo_[i] = 0;
            ssbo_ptr_[i] = nullptr;
        }
    }
    if (font_tex_) {
        gl::glDeleteTextures(1, &font_tex_);
        font_tex_ = 0;
    }
    if (item_tex_) {
        gl::glDeleteTextures(1, &item_tex_);
        item_tex_ = 0;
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

void HudRenderer::begin_frame() {
    quads_.clear();
}

void HudRenderer::upload_item_atlas(const uint8_t* rgba256x256) {
    if (!item_tex_ || !rgba256x256) return;
    gl::glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl::glTextureSubImage2D(item_tex_, 0, 0, 0, 256, 256, GL_RGBA, GL_UNSIGNED_BYTE, rgba256x256);
}

void HudRenderer::push_rect(float x, float y, float w, float h, uint32_t rgba) {
    if (quads_.size() >= kMaxQuads) return;
    quads_.push_back({x, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, rgba, 0u});
}

void HudRenderer::push_textured_rect(
    float x, float y, float w, float h,
    float u0, float v0, float u1, float v1, uint32_t rgba) {
    if (quads_.size() >= kMaxQuads) return;
    quads_.push_back({x, y, w, h, u0, v0, u1, v1, rgba, 2u});
}

void HudRenderer::push_text(float x, float y, float scale, uint32_t rgba, std::string_view text) {
    const float adv = 8.0f * scale;
    float cx = x;
    for (unsigned char ch : text) {
        if (quads_.size() >= kMaxQuads) break;
        if (ch == '\n') {
            cx = x;
            y += adv + 2.0f;
            continue;
        }
        if (ch < 0x20u || ch > 0x7Eu) ch = '?';
        if (ch != ' ') {
            const int idx = static_cast<int>(ch - 0x20u);
            const float col = static_cast<float>(idx % 16);
            const float row = static_cast<float>(idx / 16);
            const float u0 = (col * 8.0f) / 128.0f;
            const float v0 = (row * 8.0f) / 64.0f;
            const float u1 = u0 + (8.0f / 128.0f);
            const float v1 = v0 + (8.0f / 64.0f);
            quads_.push_back({cx, y, adv, adv, u0, v0, u1, v1, rgba, 1u});
        }
        cx += adv;
    }
}

void HudRenderer::push_crosshair(uint32_t win_w, uint32_t win_h, uint32_t rgba) {
    const float cx = static_cast<float>(win_w) * 0.5f;
    const float cy = static_cast<float>(win_h) * 0.5f;
    push_rect(cx - 5.0f, cy - 1.0f, 10.0f, 2.0f, rgba);
    push_rect(cx - 1.0f, cy - 5.0f, 2.0f, 10.0f, rgba);
}

void HudRenderer::push_cursor(float x, float y) {
    static constexpr int kW = 12;
    static constexpr int kH = 17;
    static constexpr const char* kBmp[kH] = {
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
    const float bx = std::floor(x);
    const float by = std::floor(y);
    for (int r = 0; r < kH; ++r) {
        int c = 0;
        while (c < kW) {
            const char ch = kBmp[r][c];
            if (ch == ' ') {
                ++c;
                continue;
            }
            int c1 = c + 1;
            while (c1 < kW && kBmp[r][c1] == ch) ++c1;
            const uint32_t col = (ch == '#') ? 0xFF000000u : 0xFFFFFFFFu;
            push_rect(bx + static_cast<float>(c), by + static_cast<float>(r),
                      static_cast<float>(c1 - c), 1.0f, col);
            c = c1;
        }
    }
}

void HudRenderer::end_and_draw(uint32_t win_w, uint32_t win_h) {
    if (quads_.empty()) return;

    const uint32_t slot = frame_idx_ % kInFlight;
    if (fences_[slot]) {
        gl::glClientWaitSync(fences_[slot], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ULL);
        gl::glDeleteSync(fences_[slot]);
        fences_[slot] = nullptr;
    }
    const uint32_t count = std::min<uint32_t>(static_cast<uint32_t>(quads_.size()), kMaxQuads);
    std::memcpy(ssbo_ptr_[slot], quads_.data(), count * sizeof(HudQuad));

    gl::glDisable(GL_DEPTH_TEST);
    gl::glDisable(GL_CULL_FACE);
    gl::glEnable(GL_BLEND);
    gl::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    gl::glBindFramebuffer(GL_FRAMEBUFFER, 0);
    gl::glViewport(0, 0, static_cast<GLsizei>(win_w), static_cast<GLsizei>(win_h));
    gl::glUseProgram(program_);
    gl::glUniform2f(u_screen_loc_, static_cast<float>(win_w), static_cast<float>(win_h));
    gl::glBindVertexArray(vao_);
    gl::glBindTextureUnit(0, font_tex_);
    gl::glBindTextureUnit(1, item_tex_);
    gl::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, ssbo_[slot]);
    gl::glDrawArraysInstanced(GL_TRIANGLES, 0, 6, static_cast<GLsizei>(count));

    gl::glDisable(GL_BLEND);
    gl::glEnable(GL_CULL_FACE);
    gl::glEnable(GL_DEPTH_TEST);

    fences_[slot] = gl::glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    ++frame_idx_;
}

}  // namespace ss

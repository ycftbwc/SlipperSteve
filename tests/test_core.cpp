#include "core/bench.hpp"
#include "core/config.hpp"
#include "core/types.hpp"
#include "net/byte_buf.hpp"
#include "net/chat_json.hpp"
#include "net/packet_framer.hpp"
#include "render/frustum.hpp"
#include "render/greedy_mesher.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define SS_CHECK(cond)                                                               \
    do {                                                                             \
        if (!(cond)) {                                                               \
            std::fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                            \
        }                                                                            \
    } while (0)

namespace {

constexpr uint32_t kTestPalette[4] = {
    0u,
    0xFF112233u,
    0xFF445566u,
    0xFF778899u,
};

void test_packed_quad() {
    for (uint32_t face = 0; face < 6; ++face) {
        const ss::PackedQuad q = ss::pack_quad(15, 0, 9, 16, 7, face, 5, 42, 0xDEADBEEFu);
        SS_CHECK(ss::quad_x(q) == 15);
        SS_CHECK(ss::quad_y(q) == 0);
        SS_CHECK(ss::quad_z(q) == 9);
        SS_CHECK(ss::quad_w(q) == 16);
        SS_CHECK(ss::quad_h(q) == 7);
        SS_CHECK(ss::quad_face(q) == face);
        SS_CHECK(ss::quad_shade(q) == 5);
        SS_CHECK(ss::quad_flags(q) == 42);
        SS_CHECK(q.word1 == 0xDEADBEEFu);
    }
    std::printf("[PASS] test_packed_quad\n");
}

void test_greedy_mesher() {
    ss::PaddedSection sec;
    std::vector<ss::PackedQuad> quads;

    // 1. Empty section -> 0 quads
    sec.clear();
    ss::greedy_mesh_section(sec, kTestPalette, 4, quads);
    SS_CHECK(quads.empty());

    // 2. Single voxel -> 6 quads of 1x1
    quads.clear();
    sec.set_local(7, 7, 7, 1);
    ss::greedy_mesh_section(sec, kTestPalette, 4, quads);
    SS_CHECK(quads.size() == 6);
    for (const auto& q : quads) {
        SS_CHECK(ss::quad_w(q) == 1 && ss::quad_h(q) == 1);
        SS_CHECK(q.word1 == kTestPalette[1]);
    }

    // 3. Solid 16x16x16 cube surrounded by air -> 6 quads of 16x16
    quads.clear();
    sec.clear();
    for (int y = 0; y < 16; ++y)
        for (int z = 0; z < 16; ++z)
            for (int x = 0; x < 16; ++x)
                sec.set_local(x, y, z, 2);
    ss::greedy_mesh_section(sec, kTestPalette, 4, quads);
    SS_CHECK(quads.size() == 6);
    for (const auto& q : quads) {
        SS_CHECK(ss::quad_w(q) == 16 && ss::quad_h(q) == 16);
        SS_CHECK(q.word1 == kTestPalette[2]);
    }

    // 4. Solid 16x16x16 cube surrounded by solid neighbor padding -> 0 quads
    quads.clear();
    for (int py = 0; py < 18; ++py)
        for (int pz = 0; pz < 18; ++pz)
            for (int px = 0; px < 18; ++px)
                sec.set_padded(px, py, pz, 2);
    ss::greedy_mesh_section(sec, kTestPalette, 4, quads);
    SS_CHECK(quads.empty());

    // 5. Mixed 4x4x4 block with alternating stripes -> verify surface area invariant
    quads.clear();
    sec.clear();
    for (int y = 0; y < 4; ++y) {
        for (int z = 0; z < 4; ++z) {
            for (int x = 0; x < 4; ++x) {
                sec.set_local(x, y, z, ((x + y) & 1) ? 1 : 3);
            }
        }
    }
    ss::greedy_mesh_section(sec, kTestPalette, 4, quads);
    uint32_t area = 0;
    for (const auto& q : quads) {
        area += ss::quad_w(q) * ss::quad_h(q);
    }
    SS_CHECK(area == 6u * 16u);
    SS_CHECK(quads.size() < 96u);

    std::printf("[PASS] test_greedy_mesher\n");
}

void test_frustum() {
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const ss::Mat4 proj = ss::mat4_perspective_reversed_z(90.0f * kDegToRad, 1.0f, 0.1f, 500.0f);
    const ss::Mat4 view = ss::mat4_look_mc({0.0f, 0.0f, 0.0f}, 0.0f, 0.0f);  // Looking +Z
    const ss::Frustum f = ss::Frustum::from_view_proj(ss::mat4_mul(proj, view));

    SS_CHECK(f.aabb_visible(-1.0f, -1.0f, 10.0f, 1.0f, 1.0f, 12.0f));
    SS_CHECK(!f.aabb_visible(-1.0f, -1.0f, -20.0f, 1.0f, 1.0f, -10.0f));
    SS_CHECK(!f.aabb_visible(50.0f, -1.0f, 10.0f, 60.0f, 1.0f, 12.0f));
    SS_CHECK(!f.aabb_visible(-1.0f, -1.0f, 600.0f, 1.0f, 1.0f, 610.0f));

    std::printf("[PASS] test_frustum\n");
}

void test_config_and_bench() {
    const std::string u = ss::generate_random_username();
    SS_CHECK(ss::is_valid_username(u));
    SS_CHECK(!ss::is_valid_username("ab"));
    SS_CHECK(!ss::is_valid_username("bad-name"));

    double dyaw = 0.0, dpitch = 0.0;
    ss::quantize_vanilla_mouse(10.0, -5.0, 1.0f, dyaw, dpitch);
    const double expected_factor = 0.8 * 0.8 * 0.8 * 8.0 * 0.15;
    SS_CHECK(std::abs(dyaw - 10.0 * expected_factor) < 1e-9);
    SS_CHECK(std::abs(dpitch - (-5.0 * expected_factor)) < 1e-9);

    ss::BenchRecorder br;
    br.reserve(200);
    for (int i = 0; i < 198; ++i) br.record(1000000ULL, 100000ULL, 50000ULL, 200000ULL, 10);
    br.record(5000000ULL, 100000ULL, 50000ULL, 200000ULL, 10);
    br.record(5000000ULL, 100000ULL, 50000ULL, 200000ULL, 10);
    const ss::BenchStats st = br.finalize(0.208, 45.0, 32.0, 1, 1000, 3.0);
    SS_CHECK(st.frames == 200);
    SS_CHECK(std::abs(st.p50_ms - 1.0) < 1e-6);
    SS_CHECK(std::abs(st.max_ms - 5.0) < 1e-6);
    SS_CHECK(std::abs(st.low_1pct_fps - 200.0) < 1e-3);

    std::printf("[PASS] test_config_and_bench\n");
}

void test_protocol47_codec_and_framer() {
    ss::ByteWriter w;
    w.write_varint(47);
    w.write_varint(-1);
    w.write_string("Slipper_123456");
    w.write_position(-123, 64, 456);
    w.write_position(-33554432, -2048, 33554431);
    w.write_f64(12.345);
    w.write_f32(-90.5f);

    ss::ByteReader r(w.buf.data(), w.buf.size());
    int32_t v1 = 0, v2 = 0, px = 0, py = 0, pz = 0, px2 = 0, py2 = 0, pz2 = 0;
    std::string s;
    double d = 0.0;
    float f = 0.0f;
    SS_CHECK(r.read_varint(v1) && v1 == 47);
    SS_CHECK(r.read_varint(v2) && v2 == -1);
    SS_CHECK(r.read_string(s) && s == "Slipper_123456");
    SS_CHECK(r.read_position(px, py, pz) && px == -123 && py == 64 && pz == 456);
    SS_CHECK(r.read_position(px2, py2, pz2) && px2 == -33554432 && py2 == -2048 && pz2 == 33554431);
    SS_CHECK(r.read_f64(d) && std::abs(d - 12.345) < 1e-12);
    SS_CHECK(r.read_f32(f) && std::abs(f - (-90.5f)) < 1e-6f);
    SS_CHECK(r.remaining() == 0);

    // Truncated reader must fail safely
    ss::ByteReader trunc(w.buf.data(), 3);
    int32_t dummy = 0;
    SS_CHECK(trunc.read_varint(dummy));
    SS_CHECK(!trunc.read_varint(dummy));

    // PacketFramer uncompressed + compressed round-trip
    std::vector<uint8_t> big_payload(1024, 0x41u);
    std::vector<uint8_t> wire;
    SS_CHECK(ss::PacketFramer::encode_packet(0x21, big_payload.data(), big_payload.size(), -1, wire));
    SS_CHECK(ss::PacketFramer::encode_packet(0x01, big_payload.data(), 10, 256, wire));
    SS_CHECK(ss::PacketFramer::encode_packet(0x26, big_payload.data(), big_payload.size(), 256, wire));

    ss::PacketFramer framer;
    framer.append_bytes(wire.data(), 7);  // partial chunk feed
    ss::IncomingPacket pkt;
    std::string err;
    SS_CHECK(framer.pop_packet(-1, pkt, err) == 0);
    framer.append_bytes(wire.data() + 7, wire.size() - 7);
    SS_CHECK(framer.pop_packet(-1, pkt, err) == 1 && pkt.id == 0x21 && pkt.payload.size() == 1024);
    SS_CHECK(framer.pop_packet(256, pkt, err) == 1 && pkt.id == 0x01 && pkt.payload.size() == 10);
    SS_CHECK(framer.pop_packet(256, pkt, err) == 1 && pkt.id == 0x26 && pkt.payload.size() == 1024);
    SS_CHECK(framer.pop_packet(256, pkt, err) == 0);

    // ChatComponent JSON extraction + § code stripping
    const std::string c1 = ss::parse_chat_component(
        R"({"text":"","extra":[{"text":"\u00a7aWelcome ","color":"green"},{"text":"to Pika!"}]})");
    SS_CHECK(c1 == "Welcome to Pika!");
    const std::string c2 = ss::parse_chat_component(
        R"({"translate":"chat.type.text","with":[{"text":"Steve"},{"text":"gg"}]})");
    SS_CHECK(c2 == "<Steve> gg");

    std::printf("[PASS] test_protocol47_codec_and_framer\n");
}

}  // namespace

int main() {
    test_packed_quad();
    test_greedy_mesher();
    test_frustum();
    test_config_and_bench();
    test_protocol47_codec_and_framer();
    std::printf("All SlipperSteve M1/M2 tests passed.\n");
    return 0;
}

#include "audio/sound_cues.hpp"
#include "core/bench.hpp"
#include "core/config.hpp"
#include "core/disk_cache.hpp"
#include "core/vblank_pacer.hpp"
#include "core/types.hpp"
#include "game/combat.hpp"
#include "game/entities.hpp"
#include "game/hud_state.hpp"
#include "game/inventory.hpp"
#include "game/server_list.hpp"
#include "net/byte_buf.hpp"
#include "net/chat_json.hpp"
#include "net/packet_framer.hpp"
#include "net/protocol47.hpp"
#include "physics/collision.hpp"
#include "physics/math_helper.hpp"
#include "physics/player_physics.hpp"
#include "render/entity_renderer.hpp"
#include "render/frustum.hpp"
#include "render/greedy_emit.hpp"
#include "render/greedy_mesher.hpp"
#include "render/item_atlas.hpp"
#include "render/quad_pool.hpp"
#include "render/section_cover.hpp"
#include "render/sky_tiles.hpp"
#include "world/block_palette.hpp"
#include "world/chunk_mesher.hpp"
#include "world/chunk_world.hpp"
#include "world/zip_png.hpp"

#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>
#include <zlib.h>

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
    // The 4-wide tests agree with the plane-by-plane definition
    uint32_t rs = 7u;
    auto rf = [&](float lo, float hi) {
        rs = rs * 1664525u + 1013904223u;
        return lo + (hi - lo) * (static_cast<float>(rs >> 8) / 16777216.0f);
    };
    int classes[3]{};
    for (int i = 0; i < 20000; ++i) {
        const float c[3] = {rf(-90, 90), rf(-20, 140), rf(-90, 90)};
        const float e[3] = {rf(0, 9), rf(0, 9), rf(0, 9)};
        int want = 2;
        for (const ss::Plane& p : f.planes) {
            const float d = p.a * c[0] + p.b * c[1] + p.c * c[2] + p.d;
            const float r = p.abs_a * e[0] + p.abs_b * e[1] + p.abs_c * e[2];
            if (d + r < -1e-3f) want = 0;
            else if (d + r < 1e-3f || std::abs(d - r) < 1e-3f) { want = -1; break; }  // too close to call
            else if (d - r < 0.0f && want == 2) want = 1;
            if (want == 0) break;
        }
        if (want < 0) continue;
        SS_CHECK(f.classify_aabb_center_extent(c[0], c[1], c[2], e[0], e[1], e[2]) == want);
        ++classes[want];
    }
    SS_CHECK(classes[0] > 100 && classes[1] > 100 && classes[2] > 100);

    SS_CHECK(f.aabb_visible(-1.0f, -1.0f, 10.0f, 1.0f, 1.0f, 12.0f));
    SS_CHECK(!f.aabb_visible(-1.0f, -1.0f, -20.0f, 1.0f, 1.0f, -10.0f));
    SS_CHECK(!f.aabb_visible(50.0f, -1.0f, 10.0f, 60.0f, 1.0f, 12.0f));
    SS_CHECK(!f.aabb_visible(-1.0f, -1.0f, 600.0f, 1.0f, 1.0f, 610.0f));
    SS_CHECK(f.section16_visible(0.0f, 0.0f, 16.0f));
    SS_CHECK(!f.section16_visible(0.0f, 0.0f, -32.0f));
    SS_CHECK(!f.section16_visible(100.0f, 0.0f, 16.0f));
    SS_CHECK(f.classify_aabb_center_extent(0.0f, 0.0f, 11.0f, 1.0f, 1.0f, 1.0f) == 2);
    SS_CHECK(f.classify_aabb_center_extent(0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f) == 1);
    SS_CHECK(f.classify_aabb_center_extent(10.0f, 0.0f, 10.0f, 2.0f, 1.0f, 1.0f) == 1);
    SS_CHECK(f.classify_aabb_center_extent(0.0f, 0.0f, -15.0f, 1.0f, 1.0f, 5.0f) == 0);

    std::printf("[PASS] test_frustum\n");
}

void test_config_and_bench() {
    const std::string u = ss::generate_random_username();
    SS_CHECK(ss::is_valid_username(u));
    SS_CHECK(!ss::is_valid_username("ab"));
    SS_CHECK(!ss::is_valid_username("bad-name"));

    auto run_cli = [](std::initializer_list<const char*> args, ss::Config& out) -> ss::CliParseStatus {
        std::vector<std::string> storage;
        storage.reserve(args.size());
        for (const char* a : args) storage.emplace_back(a);
        std::vector<char*> argv;
        argv.reserve(storage.size());
        for (std::string& s : storage) argv.push_back(s.data());
        return ss::parse_cli(static_cast<int>(argv.size()), argv.data(), out);
    };

    {
        ss::Config c1;
        SS_CHECK(!c1.show_coords);
        SS_CHECK(run_cli({"slippersteve", "--menu", "--windowed", "--fov=90", "--no-audio",
                          "--hit-delay-fix", "--no-armor-hud", "--coords"}, c1) == ss::CliParseStatus::Ok);
        SS_CHECK(c1.start_menu && !c1.fullscreen && std::abs(c1.fov_deg - 90.0f) < 1e-4f);
        SS_CHECK(!c1.enable_audio && c1.hit_delay_fix && !c1.show_armor_hud && c1.show_coords);
        SS_CHECK(run_cli({"slippersteve", "--no-coords"}, c1) == ss::CliParseStatus::Ok);
        SS_CHECK(!c1.show_coords);
    }
    {
        ss::Config c2;
        SS_CHECK(run_cli({"slippersteve", "--connect=play.pika-network.net", "--port", "25566",
                          "--user=TestUser", "--toggle-sprint"}, c2) == ss::CliParseStatus::Ok);
        SS_CHECK(c2.connect_host == "play.pika-network.net" && c2.connect_port == 25566);
        SS_CHECK(c2.username == "TestUser" && c2.always_sprint);
    }
    {
        ss::Config c3;
        SS_CHECK(run_cli({"slippersteve", "connect", "127.0.0.1:25599", "--no-vsync",
                          "--no-keystrokes", "--no-scoreboard", "--armor-hud"}, c3) == ss::CliParseStatus::Ok);
        SS_CHECK(c3.connect_host == "127.0.0.1" && c3.connect_port == 25599);
        SS_CHECK(!c3.vsync && !c3.show_keystrokes && !c3.show_scoreboard && c3.show_armor_hud);
    }
    {
        ss::Config ce1;
        SS_CHECK(run_cli({"slippersteve", "--connect", "--windowed"}, ce1) == ss::CliParseStatus::Error);
        ss::Config ce2;
        SS_CHECK(run_cli({"slippersteve", "--unknown-xyz"}, ce2) == ss::CliParseStatus::Error);
        ss::Config ch;
        SS_CHECK(run_cli({"slippersteve", "--help"}, ch) == ss::CliParseStatus::Help);
    }
    {
        ss::Config cl_def;
        SS_CHECK(cl_def.effective_max_in_flight() == 2u);
        ss::Config cl_vs;
        SS_CHECK(run_cli({"slippersteve", "--vsync"}, cl_vs) == ss::CliParseStatus::Ok);
        SS_CHECK(cl_vs.effective_max_in_flight() == 1u);
        ss::Config cl_ll;
        SS_CHECK(run_cli({"slippersteve", "--low-latency"}, cl_ll) == ss::CliParseStatus::Ok);
        SS_CHECK(cl_ll.low_latency && cl_ll.disable_glthread && cl_ll.effective_max_in_flight() == 1u);
        ss::Config cl_mif;
        SS_CHECK(run_cli({"slippersteve", "--vsync", "--max-in-flight", "2"}, cl_mif) == ss::CliParseStatus::Ok);
        SS_CHECK(cl_mif.effective_max_in_flight() == 2u);
        ss::Config cl_bad0, cl_bad4;
        SS_CHECK(run_cli({"slippersteve", "--max-in-flight", "0"}, cl_bad0) == ss::CliParseStatus::Error);
        SS_CHECK(run_cli({"slippersteve", "--max-in-flight", "4"}, cl_bad4) == ss::CliParseStatus::Error);
    }

    double dyaw = 0.0, dpitch = 0.0;
    ss::quantize_vanilla_mouse(10.0, -5.0, 1.0f, dyaw, dpitch);
    const double expected_factor = 0.8 * 0.8 * 0.8 * 8.0 * 0.15;
    SS_CHECK(std::abs(dyaw - 10.0 * expected_factor) < 1e-9);
    SS_CHECK(std::abs(dpitch - (-5.0 * expected_factor)) < 1e-9);

    {
        float myaw = 12.5f, mpitch = -4.25f;
        ss::apply_vanilla_mouse_delta(3.0, -2.0, 0.8f, myaw, mpitch);
        const float f = 0.8f * 0.6f + 0.2f;
        const float f1 = f * f * f * 8.0f;
        const float exp_y = static_cast<float>(12.5 + static_cast<double>(3.0f * f1) * 0.15);
        const float exp_p = static_cast<float>(-4.25 + static_cast<double>(-2.0f * f1) * 0.15);
        SS_CHECK(myaw == exp_y && mpitch == exp_p);
    }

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

    // PacketFramer uncompressed + compressed round-trip + uninitialized slab prepare_rx/commit_rx
    std::vector<uint8_t> big_payload(1024, 0x41u);
    std::vector<uint8_t> wire;
    SS_CHECK(ss::PacketFramer::encode_packet(0x21, big_payload.data(), big_payload.size(), -1, wire));
    SS_CHECK(ss::PacketFramer::encode_packet(0x01, big_payload.data(), 10, 256, wire));
    SS_CHECK(ss::PacketFramer::encode_packet(0x26, big_payload.data(), big_payload.size(), 256, wire));

    // encode_small_uncompressed byte-for-byte parity with encode_packet
    {
        uint8_t small_wire[128]{};
        size_t small_len = 0;
        std::vector<uint8_t> ref_wire;
        SS_CHECK(ss::PacketFramer::encode_small_uncompressed(0x0F, big_payload.data(), 4, -1, small_wire, sizeof(small_wire), small_len));
        SS_CHECK(ss::PacketFramer::encode_packet(0x0F, big_payload.data(), 4, -1, ref_wire));
        SS_CHECK(small_len == ref_wire.size() && std::memcmp(small_wire, ref_wire.data(), small_len) == 0);

        ref_wire.clear();
        SS_CHECK(ss::PacketFramer::encode_small_uncompressed(0x00, big_payload.data(), 10, 256, small_wire, sizeof(small_wire), small_len));
        SS_CHECK(ss::PacketFramer::encode_packet(0x00, big_payload.data(), 10, 256, ref_wire));
        SS_CHECK(small_len == ref_wire.size() && std::memcmp(small_wire, ref_wire.data(), small_len) == 0);

        // Above compression threshold must decline fast uncompressed path
        SS_CHECK(!ss::PacketFramer::encode_small_uncompressed(0x21, big_payload.data(), 300, 256, small_wire, sizeof(small_wire), small_len));
    }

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

    // prepare_rx / commit_rx across > 131072B growth
    {
        std::vector<uint8_t> huge_payload(140000u, 0x5Au);
        std::vector<uint8_t> huge_wire;
        SS_CHECK(ss::PacketFramer::encode_packet(0x21, huge_payload.data(), huge_payload.size(), -1, huge_wire));
        size_t off = 0;
        while (off < huge_wire.size()) {
            const size_t chunk = std::min<size_t>(65536u, huge_wire.size() - off);
            uint8_t* dst = framer.prepare_rx(65536u);
            std::memcpy(dst, huge_wire.data() + off, chunk);
            framer.commit_rx(chunk);
            off += chunk;
        }
        int32_t out_id = -1;
        const uint8_t* out_ptr = nullptr;
        size_t out_len = 0;
        SS_CHECK(framer.pop_packet_view(-1, out_id, out_ptr, out_len, err) == 1);
        SS_CHECK(out_id == 0x21 && out_len == huge_payload.size() && out_ptr[0] == 0x5Au && out_ptr[out_len - 1] == 0x5Au);
        SS_CHECK(framer.pop_packet_view(-1, out_id, out_ptr, out_len, err) == 0);
    }

    // ChatComponent JSON extraction + § code stripping
    const std::string c1 = ss::parse_chat_component(
        R"({"text":"","extra":[{"text":"\u00a7aWelcome ","color":"green"},{"text":"to Pika!"}]})");
    SS_CHECK(c1 == "Welcome to Pika!");
    const std::string c2 = ss::parse_chat_component(
        R"({"translate":"chat.type.text","with":[{"text":"Steve"},{"text":"gg"}]})");
    SS_CHECK(c2 == "<Steve> gg");

    std::printf("[PASS] test_protocol47_codec_and_framer\n");
}

void test_png_and_palette() {
    // Build a valid 2x2 RGBA PNG in memory (filters: None + Sub)
    uint8_t raw_scanlines[2 * (1 + 8)]{};
    // Row 0: filter=0, px0=(10,20,30,255), px1=(30,40,50,255)
    raw_scanlines[0] = 0;
    raw_scanlines[1] = 10; raw_scanlines[2] = 20; raw_scanlines[3] = 30; raw_scanlines[4] = 255;
    raw_scanlines[5] = 30; raw_scanlines[6] = 40; raw_scanlines[7] = 50; raw_scanlines[8] = 255;
    // Row 1: filter=2 (Up), delta=(0,0,0,0) -> identical to Row 0
    raw_scanlines[9] = 2;

    uLongf zlen = compressBound(sizeof(raw_scanlines));
    std::vector<uint8_t> idat(zlen);
    SS_CHECK(compress2(idat.data(), &zlen, raw_scanlines, sizeof(raw_scanlines), Z_DEFAULT_COMPRESSION) == Z_OK);
    idat.resize(zlen);

    std::vector<uint8_t> png;
    auto push_be32 = [&](uint32_t v) {
        png.push_back(static_cast<uint8_t>(v >> 24));
        png.push_back(static_cast<uint8_t>(v >> 16));
        png.push_back(static_cast<uint8_t>(v >> 8));
        png.push_back(static_cast<uint8_t>(v));
    };
    auto push_chunk = [&](const char* type, const uint8_t* data, uint32_t len) {
        push_be32(len);
        for (int i = 0; i < 4; ++i) png.push_back(static_cast<uint8_t>(type[i]));
        png.insert(png.end(), data, data + len);
        push_be32(0u);  // dummy CRC (not checked by decode_png_rgba)
    };
    const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    png.insert(png.end(), sig, sig + 8);
    const uint8_t ihdr[13] = {0,0,0,2, 0,0,0,2, 8, 6, 0, 0, 0};
    push_chunk("IHDR", ihdr, 13);
    push_chunk("IDAT", idat.data(), static_cast<uint32_t>(idat.size()));
    push_chunk("IEND", nullptr, 0);

    uint32_t w = 0, h = 0;
    std::vector<uint8_t> rgba;
    SS_CHECK(ss::decode_png_rgba(png.data(), png.size(), w, h, rgba));
    SS_CHECK(w == 2 && h == 2 && rgba.size() == 16);
    const uint32_t avg = ss::average_png_rgba(rgba.data(), w, h, true);
    SS_CHECK((avg & 0xFFu) == 20u);
    SS_CHECK(((avg >> 8) & 0xFFu) == 30u);
    SS_CHECK(((avg >> 16) & 0xFFu) == 40u);
    SS_CHECK(((avg >> 24) & 0xFFu) == 255u);

    ss::BlockPalette pal;
    pal.init_defaults(true);
    SS_CHECK(pal.kind_for_state(0) == ss::BLK_KIND_AIR);
    SS_CHECK(pal.kind_for_state(1 << 4) == ss::BLK_KIND_OPAQUE);
    SS_CHECK(pal.kind_for_state(95 << 4) == ss::BLK_KIND_TRANSLUCENT);
    SS_CHECK(pal.kind_for_state(31 << 4) == ss::BLK_KIND_AIR);          // tallgrass removed
    SS_CHECK(pal.kind_for_state((171 << 4) | 14) == ss::BLK_KIND_AIR); // carpet culled
    SS_CHECK(pal.kind_for_state(50 << 4) == ss::BLK_KIND_AIR);          // torch culled
    SS_CHECK(pal.kind_for_state(176 << 4) == ss::BLK_KIND_AIR);         // standing banner culled
    SS_CHECK(pal.kind_for_state(177 << 4) == ss::BLK_KIND_AIR);         // wall banner culled
    SS_CHECK(pal.kind_for_state(140 << 4) == ss::BLK_KIND_AIR);         // flower pot culled
    SS_CHECK(pal.kind_for_state(144 << 4) == ss::BLK_KIND_AIR);         // skull culled
    SS_CHECK(pal.kind_for_state(93 << 4) == ss::BLK_KIND_AIR);          // repeater culled
    SS_CHECK(pal.kind_for_state(111 << 4) == ss::BLK_KIND_AIR);         // waterlily culled
    SS_CHECK(pal.kind_for_state((78 << 4) | 0) == ss::BLK_KIND_AIR);    // 0-layer snow culled
    SS_CHECK(pal.kind_for_state((78 << 4) | 1) == ss::BLK_KIND_AIR);    // 1-layer thin snow culled
    SS_CHECK(pal.kind_for_state((78 << 4) | 2) == ss::BLK_KIND_OPAQUE); // 2+ layer snow visible
    SS_CHECK(pal.kind_for_state(80 << 4) == ss::BLK_KIND_OPAQUE);       // full snow block visible
    SS_CHECK(pal.kind_for_state((107 << 4) | 4) == ss::BLK_KIND_AIR);   // open gate culled
    SS_CHECK(pal.kind_for_state((107 << 4) | 0) == ss::BLK_KIND_OPAQUE);// closed gate visible
    SS_CHECK(pal.kind_for_state(65 << 4) == ss::BLK_KIND_TRANSLUCENT);  // ladder translucent
    SS_CHECK(pal.kind_for_state(51 << 4) == ss::BLK_KIND_AIR);          // fire culled
    SS_CHECK(pal.kind_for_state(90 << 4) == ss::BLK_KIND_AIR);          // portal culled
    SS_CHECK(pal.kind_for_state(101 << 4) == ss::BLK_KIND_TRANSLUCENT); // iron bars translucent
    SS_CHECK(pal.kind_for_state(257 << 4) == ss::BLK_KIND_AIR);         // out-of-range block IDs culled
    pal.init_defaults(false);
    SS_CHECK(pal.kind_for_state(31 << 4) == ss::BLK_KIND_AIR);          // non-movement foliage always culled
    for (uint16_t st = 0; st < 4096u; ++st) {
        if (!ss::block_affects_movement(st)) {
            SS_CHECK(pal.kind_for_state(st) == ss::BLK_KIND_AIR && pal.color_for_state(st) == 0u);
        }
    }

    std::printf("[PASS] test_png_and_palette\n");
}

void test_chunk_world_mesher_and_pool() {
    ss::BlockPalette pal;
    pal.init_defaults(true);
    ss::ChunkWorld world;

    // Build synthetic S26 MapChunkBulk for chunk (0,0) with section sy=4 (bitmask=1<<4)
    ss::ByteWriter bulk;
    bulk.write_bool(true);  // skyLightSent
    bulk.write_varint(1);   // 1 column
    bulk.write_i32(0);
    bulk.write_i32(0);
    bulk.write_u16(1u << 4);
    std::vector<uint8_t> sec_blocks(8192, 0);
    // Put solid stone at (2, 2, 2) and glass at (3, 2, 2) in sy=4 (world y=66)
    auto set_le = [&](int x, int y, int z, uint16_t st) {
        const size_t off = static_cast<size_t>((y * 16 + z) * 16 + x) * 2u;
        sec_blocks[off] = static_cast<uint8_t>(st & 0xFFu);
        sec_blocks[off + 1] = static_cast<uint8_t>((st >> 8) & 0xFFu);
    };
    set_le(2, 2, 2, 1 << 4);   // stone
    set_le(3, 2, 2, 20 << 4);  // glass
    bulk.write_bytes(sec_blocks.data(), sec_blocks.size());
    bulk.buf.resize(bulk.buf.size() + 2048 + 2048 + 256, 0xFFu);  // blockLight + skyLight + biomes

    SS_CHECK(world.apply_map_chunk_bulk(bulk.buf.data(), bulk.buf.size()));
    SS_CHECK(world.chunk_count() == 1);
    SS_CHECK(world.get_block_state(2, 66, 2) == (1 << 4));
    SS_CHECK(world.get_block_state(3, 66, 2) == (20 << 4));

    // Apply S23 BlockChange at (4, 66, 2) -> wool red (35:14)
    ss::ByteWriter bc;
    bc.write_position(4, 66, 2);
    bc.write_varint((35 << 4) | 14);
    SS_CHECK(world.apply_block_change(bc.buf.data(), bc.buf.size()));
    SS_CHECK(world.get_block_state(4, 66, 2) == ((35 << 4) | 14));

    std::vector<ss::ChunkWorld::DirtySnapshot> snaps;
    world.pop_dirty_snapshots(16, snaps);
    SS_CHECK(snaps.size() == 1);

    std::vector<ss::PackedQuad> op_q, tr_q;
    ss::greedy_mesh_section_world(snaps[0].padded, pal, op_q, tr_q);
    SS_CHECK(op_q.size() == 12);  // stone (6 faces) + red wool (6 faces)
    SS_CHECK(tr_q.size() == 4);   // glass (6 faces minus 2 occluded by stone on -X and wool on +X!)

    // Test visibility BFS: solid y=8 wall blocks +Y <-> -Y, allows +X <-> -X above
    ss::PaddedSection vsec;
    vsec.clear();
    SS_CHECK(ss::compute_section_visibility(vsec, pal) == 0xFFFFFFFFFULL);
    for (int z = 0; z < 16; ++z)
        for (int x = 0; x < 16; ++x)
            vsec.set_local(x, 8, z, 1 << 4);
    const uint64_t vm = ss::compute_section_visibility(vsec, pal);
    SS_CHECK((vm & (1ULL << (ss::FACE_POS_Y * 6 + ss::FACE_NEG_Y))) == 0ULL);

    // Test client-side block prediction setter (loaded chunk vs unloaded / out-of-bounds)
    SS_CHECK(world.set_block_state(5, 66, 2, 4 << 4));
    SS_CHECK(world.get_block_state(5, 66, 2) == (4 << 4));
    SS_CHECK(!world.set_block_state(5, -1, 2, 4 << 4));
    SS_CHECK(!world.set_block_state(500, 66, 2, 4 << 4));
    world.pop_dirty_snapshots(16, snaps);
    SS_CHECK(snaps.size() == 1);

    // Unload chunk via S21 groundUp=true bitmask=0 & verify 4-slot chunk pointer cache invalidation
    SS_CHECK(world.find_chunk(0, 0) != nullptr);
    SS_CHECK(world.find_chunk(0, 0) != nullptr);  // cache hit
    ss::ByteWriter unl;
    unl.write_i32(0); unl.write_i32(0); unl.write_bool(true); unl.write_u16(0); unl.write_varint(0);
    SS_CHECK(world.apply_map_chunk(unl.buf.data(), unl.buf.size()));
    SS_CHECK(world.chunk_count() == 0);
    SS_CHECK(world.find_chunk(0, 0) == nullptr);
    SS_CHECK(world.apply_block_change(bc.buf.data(), bc.buf.size()));
    SS_CHECK(world.find_chunk(0, 0) != nullptr);
    world.clear();
    SS_CHECK(world.find_chunk(0, 0) == nullptr);

    // Test QuadPool alloc / free / reuse / buddy split
    ss::QuadPool pool(1024);
    auto a1 = pool.alloc(50);   // 64
    auto a2 = pool.alloc(200);  // 256
    SS_CHECK(a1.valid() && a1.capacity == 64 && a2.valid() && a2.capacity == 256);
    pool.free(a1);
    auto a3 = pool.alloc(60);   // reuses a1
    SS_CHECK(a3.offset == a1.offset);
    pool.reset();
    SS_CHECK(pool.used_quads() == 0 && pool.bump_cursor() == 0);

    std::printf("[PASS] test_chunk_world_mesher_and_pool\n");
}

void test_physics_and_collisions() {
    SS_CHECK(std::abs(ss::mc_sin(0.0f)) < 1e-6f);
    SS_CHECK(std::abs(ss::mc_cos(0.0f) - 1.0f) < 1e-5f);

    // Collision boxes: fence height 1.5, bottom slab 0.5, snow layer 0 empty
    std::vector<ss::AABB> boxes;
    ss::get_block_collision_boxes(0, 64, 0, 85 << 4, nullptr, boxes);
    SS_CHECK(!boxes.empty() && std::abs(boxes[0].max_y - 65.5) < 1e-9);
    boxes.clear();
    ss::get_block_collision_boxes(0, 64, 0, 44 << 4, nullptr, boxes);
    SS_CHECK(boxes.size() == 1 && std::abs(boxes[0].max_y - 64.5) < 1e-9);
    boxes.clear();
    ss::get_block_collision_boxes(0, 64, 0, 78 << 4, nullptr, boxes);
    SS_CHECK(boxes.empty());

    // Build a 1x1-chunk flat stone floor at y=63 via S21 MapChunk
    ss::ChunkWorld world;
    ss::ByteWriter s21;
    s21.write_i32(0);
    s21.write_i32(0);
    s21.write_bool(true);
    s21.write_u16(1u << 3);  // sy=3 (y=48..63)
    const int32_t data_len = 8192 + 2048 + 2048 + 256;
    s21.write_varint(data_len);
    std::vector<uint8_t> sec(8192, 0);
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const size_t off = static_cast<size_t>((15 * 16 + z) * 16 + x) * 2u;
            const uint16_t st = (1 << 4);  // stone at y=63
            sec[off] = static_cast<uint8_t>(st & 0xFFu);
            sec[off + 1] = static_cast<uint8_t>(st >> 8);
        }
    }
    s21.write_bytes(sec.data(), sec.size());
    s21.buf.resize(s21.buf.size() + 2048 + 2048 + 256, 0xFFu);
    SS_CHECK(world.apply_map_chunk(s21.buf.data(), s21.buf.size()));

    ss::PlayerPhysics p;
    p.reset_spawn(8.0, 64.0, 8.0, 0.0f, 0.0f);
    p.on_ground = true;

    // 1. Exact 1.8.9 jump velocity + gravity
    ss::PlayerInput in{};
    in.jump = true;
    p.tick(in, world);
    SS_CHECK(std::abs(p.motion_y - ((0.41999998688697815 - 0.08) * 0.9800000190734863)) < 1e-7);
    SS_CHECK(p.pos_y > 64.41 && p.pos_y < 64.43);

    // 2. Fall back to ground and sprint forward -> check C0B + steady sprint speed
    in = ss::PlayerInput{};
    for (int t = 0; t < 20; ++t) p.tick(in, world);
    SS_CHECK(p.on_ground && std::abs(p.pos_y - 64.0) < 1e-6);

    p.reset_packet_tracker();
    in.forward = true;
    in.sprint_hold = true;
    for (int t = 0; t < 15; ++t) p.tick(in, world);
    const double step_z = p.pos_z - p.prev_pos_z;
    SS_CHECK(p.is_sprinting && step_z > 0.25 && step_z < 0.30);

    const ss::MotionPacketOut mp = p.build_walking_packet();
    SS_CHECK(mp.send_sprint_change && mp.sprint_state);
    SS_CHECK(mp.motion_type == ss::MotionPacketOut::POSITION);

    // Duplicate look check: zero change must emit FLYING, never LOOK
    const ss::MotionPacketOut mp_idle = p.build_walking_packet();
    SS_CHECK(mp_idle.motion_type == ss::MotionPacketOut::FLYING);

    // 3. Step-up 0.5 slab + blocked by 1.5 fence
    ss::ByteWriter bc;
    bc.write_position(8, 64, 14);
    bc.write_varint(44 << 4);  // bottom stone slab
    SS_CHECK(world.apply_block_change(bc.buf.data(), bc.buf.size()));
    p.reset_spawn(8.5, 64.0, 13.3, 0.0f, 0.0f);
    p.on_ground = true;
    in = ss::PlayerInput{};
    in.forward = true;
    for (int t = 0; t < 8; ++t) p.tick(in, world);
    SS_CHECK(std::abs(p.pos_y - 64.5) < 1e-6);

    // Fence at z=15 blocks stepping over (height 1.5 > stepHeight 0.6)
    ss::ByteWriter fbc;
    fbc.write_position(8, 64, 15);
    fbc.write_varint(85 << 4);
    SS_CHECK(world.apply_block_change(fbc.buf.data(), fbc.buf.size()));
    p.reset_spawn(8.5, 64.0, 14.2, 0.0f, 0.0f);
    p.on_ground = true;
    for (int t = 0; t < 15; ++t) p.tick(in, world);
    SS_CHECK(std::abs(p.pos_z - (15.375 - 0.3)) < 1e-6 && p.pos_y < 64.1);  // post only: fences do not join slabs

    // 4. Sneak edge-clamp prevents falling off chunk edge at z=16
    p.reset_spawn(8.5, 64.0, 15.5, 0.0f, 0.0f);
    p.on_ground = true;
    in = ss::PlayerInput{};
    in.forward = true;
    in.sneak = true;
    for (int t = 0; t < 30; ++t) p.tick(in, world);
    SS_CHECK(p.pos_y == 64.0 && p.pos_z <= 16.35);

    // 5. S12 velocity, S08 zeroing, S20 VarInt generic.movementSpeed, S39 non-overwrite, using_item slow
    p.apply_velocity(4000, 3200, -4000);
    SS_CHECK(std::abs(p.motion_x - 0.5) < 1e-9 && std::abs(p.motion_y - 0.4) < 1e-9);
    p.apply_pos_look(1.0, 70.0, 2.0, 90.0f, 0.0f, 0x00);
    SS_CHECK(p.motion_x == 0.0 && p.motion_y == 0.0 && p.motion_z == 0.0);

    ss::ByteWriter s20;
    s20.write_varint(77);
    s20.write_i32(1);
    s20.write_string("generic.movementSpeed");
    s20.write_f64(0.15);
    s20.write_varint(0);
    p.apply_attributes_packet(s20.buf.data(), s20.buf.size(), 77);
    SS_CHECK(std::abs(p.base_move_speed - 0.15) < 1e-9);
    p.apply_abilities(0, 0.05f, 0.1f);
    SS_CHECK(std::abs(p.base_move_speed - 0.15) < 1e-9);

    p.reset_spawn(8.5, 64.0, 8.5, 0.0f, 0.0f);
    SS_CHECK(std::abs(p.base_move_speed - 0.10000000149011612) < 1e-9);
    p.on_ground = true;
    in = ss::PlayerInput{};
    in.forward = true;
    in.toggle_sprint = true;
    in.using_item = true;
    p.tick(in, world);
    SS_CHECK(!p.is_sprinting);
    const double use_step = p.pos_z - p.prev_pos_z;
    SS_CHECK(use_step > 0.0 && use_step < 0.10);

    // 6. Attack hit sprint reset (0.6x motion damping + 0-tick ToggleSprint + W-tap C0B STOP/START)
    p.reset_spawn(8.5, 64.0, 8.5, 0.0f, 0.0f);
    p.on_ground = true;
    in = ss::PlayerInput{};
    in.forward = true;
    in.toggle_sprint = true;
    p.tick(in, world);
    SS_CHECK(p.is_sprinting);
    const ss::MotionPacketOut mp_start = p.build_walking_packet();
    SS_CHECK(mp_start.send_sprint_change && mp_start.sprint_state);
    p.motion_z = 0.5;
    p.on_attack_hit();
    SS_CHECK(!p.is_sprinting && std::abs(p.motion_z - 0.3) < 1e-9);
    // Holding W+toggle_sprint re-engages sprint immediately in onLivingUpdate (0-tick delay, no fake C0B)
    p.tick(in, world);
    SS_CHECK(p.is_sprinting);
    const ss::MotionPacketOut mp_cont = p.build_walking_packet();
    SS_CHECK(!mp_cont.send_sprint_change);
    // W-tap: releasing forward sends STOP_SPRINTING, pressing forward again immediately sends START_SPRINTING (0-tick delay)
    in.forward = false;
    p.tick(in, world);
    SS_CHECK(!p.is_sprinting);
    const ss::MotionPacketOut mp_stop = p.build_walking_packet();
    SS_CHECK(mp_stop.send_sprint_change && !mp_stop.sprint_state);
    in.forward = true;
    p.tick(in, world);
    SS_CHECK(p.is_sprinting);
    const ss::MotionPacketOut mp_resume = p.build_walking_packet();
    SS_CHECK(mp_resume.send_sprint_change && mp_resume.sprint_state);

    // 7. Sprinting remains allowed in water
    SS_CHECK(world.set_block_state(8, 64, 8, 9 << 4));
    p.reset_spawn(8.5, 64.0, 8.5, 0.0f, 0.0f);
    p.tick(in, world);
    SS_CHECK(p.in_water && p.is_sprinting);

    // 8. SmallBoxList static collision cache parity across slabs, stairs, fences, doors, snow, solid, air
    for (uint16_t st : {uint16_t{0}, uint16_t{1 << 4}, uint16_t{44 << 4}, uint16_t{(44 << 4) | 8},
                        uint16_t{53 << 4}, uint16_t{85 << 4}, uint16_t{64 << 4}, uint16_t{78 << 4},
                        uint16_t{(78 << 4) | 3}, uint16_t{118 << 4}}) {
        std::vector<ss::AABB> vb;
        ss::SmallBoxList sb;
        ss::get_block_collision_boxes(3, 64, 5, st, &world, vb);
        ss::get_block_collision_boxes_fast(3, 64, 5, st, &world, sb);
        SS_CHECK(vb.size() == sb.count);
        for (size_t i = 0; i < vb.size(); ++i) {
            SS_CHECK(std::abs(vb[i].min_x - sb.data[i].min_x) < 1e-12 &&
                     std::abs(vb[i].max_y - sb.data[i].max_y) < 1e-12);
        }
    }

    // 9. Exact 20-tick position heartbeat in build_walking_packet (20 FLYING packets, POSITION on 21st call)
    p.reset_spawn(8.5, 64.0, 8.5, 0.0f, 0.0f);
    for (int t = 1; t <= 20; ++t) {
        const ss::MotionPacketOut mp_hb = p.build_walking_packet();
        SS_CHECK(mp_hb.motion_type == ss::MotionPacketOut::FLYING);
    }
    const ss::MotionPacketOut mp_hb21 = p.build_walking_packet();
    SS_CHECK(mp_hb21.motion_type == ss::MotionPacketOut::POSITION);

    // 10. 1-tick lagged jumpMovementFactor on sprint start + water swim-hop (motion_y == 0.30000001192092896)
    SS_CHECK(world.set_block_state(8, 64, 8, 0u));
    p.reset_spawn(8.5, 65.0, 8.5, 0.0f, 0.0f);
    p.on_ground = false;
    in = ss::PlayerInput{};
    in.forward = true;
    in.toggle_sprint = true;
    p.tick(in, world);  // airborne on tick 1: sprinting=true, used prior jump_movement_factor_=0.02f
    const double dz1 = p.pos_z - p.prev_pos_z;
    SS_CHECK(std::abs(dz1 - 0.02 * 0.98) < 1e-4);
    p.tick(in, world);  // tick 2: now uses lagged 0.026f!
    const double dz2 = p.pos_z - p.prev_pos_z;
    SS_CHECK(std::abs(dz2 - (dz1 * 0.91 + 0.026 * 0.98)) < 1e-4);

    // Water swim-hop against solid block at z=9, air above at (8,65,9)
    SS_CHECK(world.set_block_state(8, 64, 8, 9 << 4));
    SS_CHECK(world.set_block_state(8, 64, 9, 1 << 4));
    SS_CHECK(world.set_block_state(8, 65, 9, 0u));
    p.reset_spawn(8.5, 64.5, 8.65, 0.0f, 0.0f);
    p.motion_z = 0.25;
    in = ss::PlayerInput{};
    in.forward = true;
    p.tick(in, world);
    SS_CHECK(p.in_water && p.is_collided_horiz && std::abs(p.motion_y - 0.30000001192092896) < 1e-9);

    // 11. S20 EntityProperties skips vanilla Speed/Slowness potion UUIDs (no double-multiplication)
    {
        p.reset_spawn(0.0, 64.0, 0.0, 0.0f, 0.0f);
        ss::ByteWriter s20;
        s20.write_varint(1);
        s20.write_i32(1);
        s20.write_string("generic.movementSpeed");
        s20.write_f64(0.1);
        s20.write_varint(3);
        s20.write_u64(0x662a6b8dda3e4c1cULL); s20.write_u64(0x881396ea6097278dULL);  // Sprint
        s20.write_f64(0.3); s20.write_i8(2);
        s20.write_u64(0x91aeaa56376b4498ULL); s20.write_u64(0x935b2f7f68070635ULL);  // Speed potion
        s20.write_f64(0.4); s20.write_i8(2);
        s20.write_u64(0x7107de5e7ce84030ULL); s20.write_u64(0x940e514c1f160890ULL);  // Slowness potion
        s20.write_f64(-0.15); s20.write_i8(2);
        p.apply_attributes_packet(s20.buf.data(), s20.buf.size(), 1);
        SS_CHECK(std::abs(p.base_move_speed - 0.1) < 1e-12);

        // Non-potion custom server attribute modifier still scales base_move_speed
        ss::ByteWriter s20c;
        s20c.write_varint(1);
        s20c.write_i32(1);
        s20c.write_string("generic.movementSpeed");
        s20c.write_f64(0.1);
        s20c.write_varint(1);
        s20c.write_u64(0x0102030405060708ULL); s20c.write_u64(0x1112131415161718ULL);
        s20c.write_f64(0.25); s20c.write_i8(2);
        p.apply_attributes_packet(s20c.buf.data(), s20c.buf.size(), 1);
        SS_CHECK(std::abs(p.base_move_speed - 0.125) < 1e-12);

        // Knockback enchant (id=19) triggers 0.6x horizontal damping even when not sprinting
        p.is_sprinting = false;
        p.motion_x = 0.5;
        p.motion_z = -0.25;
        p.on_attack_hit(true);
        SS_CHECK(std::abs(p.motion_x - 0.3) < 1e-12 && std::abs(p.motion_z - (-0.15)) < 1e-12);

        // 12. Unconnected iron bar (101) forms full '+' cross (2 boxes) & Blindness disables sprint
        ss::ChunkWorld pane_w;
        ss::SmallBoxList pane_boxes;
        ss::get_block_collision_boxes_fast(0, 64, 0, 101u << 4, &pane_w, pane_boxes);
        SS_CHECK(pane_boxes.count == 2u);

        p.reset_spawn(8.5, 65.0, 8.5, 0.0f, 0.0f);
        p.has_blindness = true;
        ss::PlayerInput sp_in{};
        sp_in.forward = true;
        sp_in.toggle_sprint = true;
        p.tick(sp_in, world);
        SS_CHECK(!p.is_sprinting);
        p.has_blindness = false;
    }

    std::printf("[PASS] test_physics_and_collisions\n");
}

void write_nbt_str_raw(ss::ByteWriter& w, std::string_view s) {
    w.write_u16(static_cast<uint16_t>(s.size()));
    w.write_bytes(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

void test_inventory_and_servers_dat() {
    // 1. Byte-exact Slot + NBT display.Name & Lore parsing
    ss::ByteWriter slot_w;
    slot_w.write_i16(345);
    slot_w.write_i8(1);
    slot_w.write_i16(0);
    slot_w.write_u8(10);  // TAG_Compound root ""
    write_nbt_str_raw(slot_w, "");
    slot_w.write_u8(3);   // TAG_Int RepairCost=7 (preserved in raw_nbt)
    write_nbt_str_raw(slot_w, "RepairCost");
    slot_w.write_i32(7);
    slot_w.write_u8(10);  // TAG_Compound display
    write_nbt_str_raw(slot_w, "display");
    slot_w.write_u8(8);   // TAG_String Name = "§aGame Selector"
    write_nbt_str_raw(slot_w, "Name");
    write_nbt_str_raw(slot_w, "\xC2\xA7" "aGame Selector");
    slot_w.write_u8(9);   // TAG_List Lore
    write_nbt_str_raw(slot_w, "Lore");
    slot_w.write_u8(8);
    slot_w.write_i32(2);
    write_nbt_str_raw(slot_w, "\xC2\xA7" "7Line 1");
    write_nbt_str_raw(slot_w, "Line 2");
    slot_w.write_u8(0);   // end display
    slot_w.write_u8(9);   // TAG_List ench
    write_nbt_str_raw(slot_w, "ench");
    slot_w.write_u8(10);  // TAG_Compound elements
    slot_w.write_i32(2);
    slot_w.write_u8(2); write_nbt_str_raw(slot_w, "id"); slot_w.write_i16(32);
    slot_w.write_u8(2); write_nbt_str_raw(slot_w, "lvl"); slot_w.write_i16(3);
    slot_w.write_u8(0);
    slot_w.write_u8(2); write_nbt_str_raw(slot_w, "id"); slot_w.write_i16(19);
    slot_w.write_u8(2); write_nbt_str_raw(slot_w, "lvl"); slot_w.write_i16(2);
    slot_w.write_u8(0);
    slot_w.write_u8(0);   // end root

    ss::ByteReader slot_r(slot_w.buf.data(), slot_w.buf.size());
    ss::ItemStack parsed;
    SS_CHECK(ss::ItemStack::read_wire(slot_r, parsed));
    SS_CHECK(slot_r.remaining() == 0);
    SS_CHECK(parsed.id == 345 && parsed.count == 1 && parsed.efficiency_level == 3 && parsed.has_knockback_enchant);
    SS_CHECK(parsed.display_name == "Game Selector");
    SS_CHECK(parsed.lore.size() == 2 && parsed.lore[0] == "Line 1" && parsed.lore[1] == "Line 2");
    SS_CHECK(parsed.encode_wire() == slot_w.buf);
    {
        ss::p47::SmallBytes sb;
        parsed.encode_wire_into(sb);
        SS_CHECK(sb.size() == slot_w.buf.size() &&
                 std::memcmp(sb.data(), slot_w.buf.data(), sb.size()) == 0);
        ss::ItemStack empty_st;
        const std::vector<uint8_t> ew = empty_st.encode_wire();
        ss::p47::SmallBytes esb;
        empty_st.encode_wire_into(esb);
        SS_CHECK(esb.size() == ew.size() && std::memcmp(esb.data(), ew.data(), esb.size()) == 0);
    }

    SS_CHECK(ss::item_use_kind(261, 0) == ss::ItemUseKind::BOW);
    SS_CHECK(ss::item_use_kind(322, 1) == ss::ItemUseKind::GOLDEN_APPLE);
    SS_CHECK(ss::item_use_kind(364, 0) == ss::ItemUseKind::FOOD);
    SS_CHECK(ss::item_use_kind(373, 0) == ss::ItemUseKind::DRINK);
    SS_CHECK(ss::item_use_kind(373, 16385) == ss::ItemUseKind::THROWABLE);
    SS_CHECK(ss::item_use_kind(276, 0) == ss::ItemUseKind::SWORD_BLOCK);
    SS_CHECK(ss::item_use_kind(368, 0) == ss::ItemUseKind::THROWABLE);
    SS_CHECK(ss::item_use_kind(326, 0) == ss::ItemUseKind::BUCKET);
    SS_CHECK(ss::item_use_kind(323, 0) == ss::ItemUseKind::PLACEABLE_ITEM);
    SS_CHECK(ss::item_use_kind(311, 0) == ss::ItemUseKind::ARMOR);
    SS_CHECK(ss::is_interactive_block(54) && ss::is_interactive_block(58) && !ss::is_interactive_block(35));

    // 2. InventoryState S2D container + S2F player mapping + C0E pre-click Slot wire
    ss::InventoryState inv;
    inv.on_open_window(1, "minecraft:chest", "{\"text\":\"Server Menu\"}", 27);
    SS_CHECK(inv.container_window_id == 1 && inv.container_title == "Server Menu");
    ss::ItemStack bed;
    bed.id = 355;
    bed.count = 1;
    bed.damage = 14;
    bed.display_name = "BedWars";
    inv.on_set_slot(1, 11, bed);
    inv.on_set_slot(1, 54, parsed);  // slot 54 in 27-slot chest == player hotbar 0 (player_slots[36])
    SS_CHECK(inv.player_slots[36].id == 345);
    SS_CHECK(inv.has_item(345) && !inv.has_item(262));

    ss::InventoryClickWire click{};
    SS_CHECK(inv.click_slot(11, 0, 0, click));
    SS_CHECK(click.window_id == 1 && click.slot == 11 && click.action_num == 1 && click.mode == 0);
    ss::ByteReader cw_r(click.clicked_slot_wire.data(), click.clicked_slot_wire.size());
    ss::ItemStack wire_decoded;
    SS_CHECK(ss::ItemStack::read_wire(cw_r, wire_decoded) && wire_decoded.id == 355);
    SS_CHECK(inv.cursor_item.id == 355 && inv.container_slots[11].empty());

    // 3. ItemScroller rate-limiting at ticks_per_click = 2
    inv.reset_all();
    inv.on_open_window(2, "minecraft:chest", "{\"text\":\"Loot\"}", 27);
    for (int16_t s = 0; s < 3; ++s) {
        ss::ItemStack apple;
        apple.id = 260;
        apple.count = 4;
        inv.on_set_slot(2, s, apple);
        inv.queue_item_scroller_slot(s);
    }
    inv.queue_item_scroller_slot(2);  // duplicate ignored
    SS_CHECK(inv.scroller_queue.size() == 3);

    ss::Config cfg;
    cfg.item_scroller = true;
    cfg.item_scroller_ticks_per_click = 2;
    std::vector<ss::InventoryClickWire> flushed;
    int total_emitted = 0;
    for (int tick = 0; tick < 5; ++tick) {
        inv.flush_item_scroller_tick(cfg, flushed);
        if (tick % 2 == 0) {
            SS_CHECK(flushed.size() == 1);
            SS_CHECK(flushed[0].mode == 1 && flushed[0].slot == tick / 2);
            ++total_emitted;
        } else {
            SS_CHECK(flushed.empty());
        }
    }
    SS_CHECK(total_emitted == 3 && inv.scroller_queue.empty());

    // 4. servers.dat NBT reader
    ss::ByteWriter sd;
    sd.write_u8(10);
    write_nbt_str_raw(sd, "");
    sd.write_u8(9);
    write_nbt_str_raw(sd, "servers");
    sd.write_u8(10);
    sd.write_i32(2);
    // Entry 0
    sd.write_u8(8); write_nbt_str_raw(sd, "name"); write_nbt_str_raw(sd, "\xC2\xA7" "cPika");
    sd.write_u8(8); write_nbt_str_raw(sd, "ip"); write_nbt_str_raw(sd, "play.pika-network.net");
    sd.write_u8(8); write_nbt_str_raw(sd, "icon"); write_nbt_str_raw(sd, "ignored_b64");
    sd.write_u8(0);
    // Entry 1
    sd.write_u8(8); write_nbt_str_raw(sd, "name"); write_nbt_str_raw(sd, "Local");
    sd.write_u8(8); write_nbt_str_raw(sd, "ip"); write_nbt_str_raw(sd, "127.0.0.1:25575");
    sd.write_u8(0);
    sd.write_u8(0);  // end root

    std::vector<ss::ServerEntry> servers;
    SS_CHECK(ss::load_servers_dat_bytes(sd.buf.data(), sd.buf.size(), servers));
    SS_CHECK(servers.size() == 2);
    SS_CHECK(servers[0].name == "Pika" && servers[0].host == "play.pika-network.net" && servers[0].port == 25565);
    SS_CHECK(servers[1].name == "Local" && servers[1].host == "127.0.0.1" && servers[1].port == 25575);
    SS_CHECK(!ss::load_servers_dat("/nonexistent/slippersteve/servers.dat", servers));

    std::printf("[PASS] test_inventory_and_servers_dat\n");
}

void test_entities_and_combat() {
    ss::EntityManager mgr;
    // S0C SpawnPlayer eid=42 at (10.5, 64.0, -5.25) -> fixed 336, 2048, -168
    ss::ByteWriter sp;
    sp.write_varint(42);
    for (int i = 0; i < 16; ++i) sp.write_u8(static_cast<uint8_t>(i + 1));
    sp.write_i32(336);
    sp.write_i32(2048);
    sp.write_i32(-168);
    sp.write_i8(0);
    sp.write_i8(0);
    sp.write_i16(276);  // Diamond Sword held
    sp.write_u8(0x7F);
    SS_CHECK(mgr.handle_packet(0x0C, sp.buf.data(), sp.buf.size()));
    const ss::Entity* e = mgr.find(42);
    SS_CHECK(e && e->kind == ss::Entity::Kind::PLAYER && e->equipment_id[0] == 276);
    SS_CHECK(std::abs(e->pos_x - 10.5) < 1e-6 && std::abs(e->pos_y - 64.0) < 1e-6);

    // Fixed-point S15 RelMove: +16 (=+0.5x), 0, -8 (=-0.25z), then 3 lerp ticks
    ss::ByteWriter rm;
    rm.write_varint(42);
    rm.write_i8(16);
    rm.write_i8(0);
    rm.write_i8(-8);
    rm.write_bool(true);
    SS_CHECK(mgr.handle_packet(0x15, rm.buf.data(), rm.buf.size()));
    for (int t = 0; t < 3; ++t) mgr.tick();
    e = mgr.find(42);
    SS_CHECK(std::abs(e->pos_x - 11.0) < 1e-6 && std::abs(e->pos_z - (-5.5)) < 1e-6);

    // S1A EntityStatus (i32 eid = 42, status = 2 hurt)
    ss::ByteWriter st;
    st.write_i32(42);
    st.write_i8(2);
    SS_CHECK(mgr.handle_packet(0x1A, st.buf.data(), st.buf.size()));
    SS_CHECK(mgr.find(42)->hurt_ticks == 10);

    // 1.8.9 AABB +0.1 border expansion & 3.0 reach raycast (looking +Z, yaw=0)
    ss::ChunkWorld empty_world;
    mgr.clear();
    ss::ByteWriter t1;
    t1.write_varint(100);
    for (int i = 0; i < 16; ++i) t1.write_u8(1);
    t1.write_i32(16);           // X = 0.5
    t1.write_i32(64 * 32);
    t1.write_i32(105);          // Z = 3.28125 -> expanded front at 2.88125
    t1.write_i8(0);
    t1.write_i8(0);
    t1.write_i16(-1);
    t1.write_u8(0x7F);
    mgr.handle_packet(0x0C, t1.buf.data(), t1.buf.size());

    // Eye at (0.5, 65.0, 0), target front expanded face is at z=2.88125 <= 3.0 reach -> MUST hit!
    const ss::RaycastResult h_in = ss::raycast_combat(
        ss::Vec3{0.5f, 65.0f, 0.0f}, 0.0f, 0.0f, 4.5, 3.0, 1, empty_world, mgr);
    SS_CHECK(h_in.kind == ss::RaycastResult::Kind::ENTITY && h_in.entity_id == 100);

    // Move back to eye z=-0.25 -> dist = 3.13125 > 3.0 reach -> MUST miss!
    const ss::RaycastResult h_out = ss::raycast_combat(
        ss::Vec3{0.5f, 65.0f, -0.25f}, 0.0f, 0.0f, 4.5, 3.0, 1, empty_world, mgr);
    SS_CHECK(h_out.kind == ss::RaycastResult::Kind::MISS);

    // Block occlusion at (0, 65, 1) blocks reach behind wall
    ss::ByteWriter s21;
    s21.write_i32(0);
    s21.write_i32(0);
    s21.write_bool(true);
    s21.write_u16(1u << 4);  // sy=4 (y=64..79)
    s21.write_varint(8192 + 2048 + 2048 + 256);
    std::vector<uint8_t> sec(8192, 0);
    const size_t wall_off = static_cast<size_t>((1 * 16 + 1) * 16 + 0) * 2u;  // (0,65,1)
    sec[wall_off] = static_cast<uint8_t>((1 << 4) & 0xFF);
    s21.write_bytes(sec.data(), sec.size());
    s21.buf.resize(s21.buf.size() + 2048 + 2048 + 256, 0xFFu);
    SS_CHECK(empty_world.apply_map_chunk(s21.buf.data(), s21.buf.size()));

    const ss::RaycastResult h_wall = ss::raycast_combat(
        ss::Vec3{0.5f, 65.5f, 0.0f}, 0.0f, 0.0f, 4.5, 3.0, 1, empty_world, mgr);
    SS_CHECK(h_wall.kind == ss::RaycastResult::Kind::BLOCK && h_wall.bx == 0 && h_wall.by == 65 && h_wall.bz == 1);

    // hit_delay_fix=false (10-tick miss penalty) vs true (zero penalty)
    ss::CombatTracker ct;
    SS_CHECK(ct.can_left_click(false));
    ct.on_miss(false);
    SS_CHECK(!ct.can_left_click(false) && ct.left_click_counter == 10);
    SS_CHECK(ct.can_left_click(true));
    for (int t = 0; t < 10; ++t) ct.tick();
    SS_CHECK(ct.can_left_click(false));

    // Interpolated entity raycast (alpha = 0.5) & invisible player attackable
    mgr.clear();
    ss::ByteWriter sp_m;
    sp_m.write_varint(101);
    for (int i = 0; i < 16; ++i) sp_m.write_u8(2);
    sp_m.write_i32(-32);      // x = -1.0
    sp_m.write_i32(64 * 32);
    sp_m.write_i32(64);       // z = 2.0
    sp_m.write_i8(0); sp_m.write_i8(0); sp_m.write_i16(-1);
    sp_m.write_u8(0); sp_m.write_i8(0x20);  // invisible flag set in metadata
    sp_m.write_u8(0x7F);
    SS_CHECK(mgr.handle_packet(0x0C, sp_m.buf.data(), sp_m.buf.size()));
    ss::ByteWriter tp_m;
    tp_m.write_varint(101);
    tp_m.write_i32(64);       // x = +2.0 (lerp target over 3 ticks -> tick 1 ends at 0.0, alpha=0.5 interpolated at -0.5 -> inside expanded box at x=0.0!)
    tp_m.write_i32(64 * 32);
    tp_m.write_i32(64);
    tp_m.write_i8(0); tp_m.write_i8(0); tp_m.write_bool(true);
    SS_CHECK(mgr.handle_packet(0x18, tp_m.buf.data(), tp_m.buf.size()));
    mgr.tick();  // prev_x = -1.0, pos_x = 0.0 -> alpha=0.5 midpoint x = -0.5 (expanded +-0.4 reaches -0.1)
    ss::ChunkWorld clear_w;
    const ss::RaycastResult h_mid = ss::raycast_combat(
        ss::Vec3{-0.5f, 65.0f, 0.0f}, 0.0f, 0.0f, 4.5, 3.0, 1, clear_w, mgr, 0.5);
    SS_CHECK(h_mid.kind == ss::RaycastResult::Kind::ENTITY && h_mid.entity_id == 101);

    // Block breaking speeds (1.8.9 exact hardness + Efficiency + Haste/Fatigue + airborne /5)
    ss::ItemStack shears; shears.id = 359; shears.count = 1;
    const float wool_sh = ss::block_break_damage_per_tick(35, shears, true, false, -1, -1);
    SS_CHECK(std::abs(wool_sh - (5.0f / 0.8f / 30.0f)) < 1e-5f);
    shears.efficiency_level = 3;
    const float wool_eff3 = ss::block_break_damage_per_tick(35, shears, true, false, -1, -1);
    SS_CHECK(wool_eff3 > wool_sh * 2.5f);

    ss::ItemStack dpick; dpick.id = 278; dpick.count = 1;
    ss::ItemStack ipick; ipick.id = 257; ipick.count = 1;
    const float obs_dpick = ss::block_break_damage_per_tick(49, dpick, true, false, -1, -1);
    const float obs_air = ss::block_break_damage_per_tick(49, dpick, false, false, -1, -1);
    const float obs_ipick = ss::block_break_damage_per_tick(49, ipick, true, false, -1, -1);
    const float obs_hand = ss::block_break_damage_per_tick(49, ss::ItemStack{}, true, false, -1, -1);
    SS_CHECK(std::abs(obs_dpick - (8.0f / 50.0f / 30.0f)) < 1e-6f);
    SS_CHECK(std::abs(obs_air - obs_dpick * 0.2f) < 1e-6f);
    SS_CHECK(std::abs(obs_ipick - (6.0f / 50.0f / 100.0f)) < 1e-6f);
    SS_CHECK(std::abs(obs_hand - (1.0f / 50.0f / 100.0f)) < 1e-6f);

    const float bed_hand = ss::block_break_damage_per_tick(26, ss::ItemStack{}, true, false, 0, -1);
    const float bed_fat = ss::block_break_damage_per_tick(26, ss::ItemStack{}, true, false, -1, 0);
    SS_CHECK(bed_hand > (1.0f / 0.2f / 30.0f) && bed_fat < (1.0f / 0.2f / 30.0f));
    SS_CHECK(ss::block_break_damage_per_tick(7, dpick, true, false, -1, -1) == 0.0f);
    SS_CHECK(ss::block_break_damage_per_tick(46, ss::ItemStack{}, true, false, -1, -1) >= 1.0f);

    // Entity angular wrap interpolation (350 deg -> 10 deg wraps through 0, not 180)
    const float ang_mid = ss::Entity::lerp_angle_deg(350.0f, 10.0f, 0.5);
    const float ang_mod = std::fmod(ang_mid + 360.0f, 360.0f);
    SS_CHECK(std::abs(ang_mod) < 1e-4f || std::abs(ang_mod - 360.0f) < 1e-4f);

    // Pillaring placement validation: reject while player AABB overlaps (0,64,0), allow at feet y=65.0
    mgr.clear();
    ss::ChunkWorld pillar_w;
    ss::ByteWriter p_s21;
    p_s21.write_i32(0); p_s21.write_i32(0); p_s21.write_bool(true); p_s21.write_u16(1u << 3);
    p_s21.write_varint(8192 + 2048 + 2048 + 256);
    std::vector<uint8_t> p_sec(8192, 0);
    p_sec[static_cast<size_t>((15 * 16 + 0) * 16 + 0) * 2u] = static_cast<uint8_t>(1 << 4);  // stone at (0,63,0)
    p_s21.write_bytes(p_sec.data(), p_sec.size());
    p_s21.buf.resize(p_s21.buf.size() + 2048 + 2048 + 256, 0xFFu);
    SS_CHECK(pillar_w.apply_map_chunk(p_s21.buf.data(), p_s21.buf.size()));

    ss::RaycastResult p_hit{};
    p_hit.kind = ss::RaycastResult::Kind::BLOCK;
    p_hit.bx = 0; p_hit.by = 63; p_hit.bz = 0; p_hit.face = 1;
    int ptx = 0, pty = 0, ptz = 0;
    ss::compute_placement_target(p_hit, pillar_w, ptx, pty, ptz);
    SS_CHECK(ptx == 0 && pty == 64 && ptz == 0);
    const uint16_t placed_wool = ss::predicted_placed_state(35, 14, 1, 1.0f);
    SS_CHECK(placed_wool == ((35 << 4) | 14));
    const ss::AABB feet_overlap{0.2, 64.0, 0.2, 0.8, 65.8, 0.8};
    const ss::AABB feet_clear{0.2, 65.0, 0.2, 0.8, 66.8, 0.8};
    SS_CHECK(!ss::can_place_solid_block_at(ptx, pty, ptz, placed_wool, pillar_w, feet_overlap, mgr));
    SS_CHECK(ss::can_place_solid_block_at(ptx, pty, ptz, placed_wool, pillar_w, feet_clear, mgr));

    // Stairs yaw orientation + log axis orientation
    const uint16_t stair_s = ss::predicted_placed_state(53, 0, 1, 0.0f, 0.0f);
    const uint16_t stair_top = ss::predicted_placed_state(53, 0, 0, 1.0f, 180.0f);
    const uint16_t log_x = ss::predicted_placed_state(17, 1, 4, 0.5f, 0.0f);
    SS_CHECK(stair_s == ((53 << 4) | 2));
    SS_CHECK(stair_top == ((53 << 4) | 7));
    SS_CHECK(log_x == ((17 << 4) | 5));

    // C02 INTERACT_AT encoding
    const ss::p47::RawPacket c02_at = ss::p47::build_use_entity_interact_at(77, 0.1f, 1.2f, -0.2f);
    SS_CHECK(c02_at.id == ss::p47::kC_UseEntity);
    ss::ByteReader c02_r(c02_at.data.data(), c02_at.data.size());
    int32_t c02_eid = 0, c02_act = -1;
    float c02_x = 0, c02_y = 0, c02_z = 0;
    SS_CHECK(c02_r.read_varint(c02_eid) && c02_eid == 77);
    SS_CHECK(c02_r.read_varint(c02_act) && c02_act == 2);
    SS_CHECK(c02_r.read_f32(c02_x) && c02_r.read_f32(c02_y) && c02_r.read_f32(c02_z));
    SS_CHECK(std::abs(c02_y - 1.2f) < 1e-6f);

    // raycast_combat hits Ghast Fireball (type=63) and ignores Arrow (type=60)
    mgr.clear();
    auto spawn_proj = [&](int32_t peid, int8_t ptype, int32_t pz) {
        ss::ByteWriter po;
        po.write_varint(peid);
        po.write_i8(ptype);
        po.write_i32(16);
        po.write_i32(64 * 32 + 16);
        po.write_i32(pz);
        po.write_i8(0);
        po.write_i8(0);
        po.write_i32(0);
        SS_CHECK(mgr.handle_packet(0x0E, po.buf.data(), po.buf.size()));
    };
    spawn_proj(201, 60, 64);  // arrow at z=2.0
    SS_CHECK(ss::raycast_combat(ss::Vec3{0.5f, 64.6f, 0.0f}, 0.0f, 0.0f, 4.5, 3.0, 1, clear_w, mgr).kind == ss::RaycastResult::Kind::MISS);
    spawn_proj(202, 63, 64);  // ghast fireball at z=2.0
    const ss::RaycastResult fb_hit = ss::raycast_combat(
        ss::Vec3{0.5f, 64.6f, 0.0f}, 0.0f, 0.0f, 4.5, 3.0, 1, clear_w, mgr);
    SS_CHECK(fb_hit.kind == ss::RaycastResult::Kind::ENTITY && fb_hit.entity_id == 202);

    // Signed negative entity pitch decoding (-64 -> -90.0f)
    ss::ByteWriter sp_neg;
    sp_neg.write_varint(203);
    for (int i = 0; i < 16; ++i) sp_neg.write_u8(3);
    sp_neg.write_i32(0); sp_neg.write_i32(64 * 32); sp_neg.write_i32(0);
    sp_neg.write_i8(0); sp_neg.write_i8(-64); sp_neg.write_i16(-1); sp_neg.write_u8(0x7F);
    SS_CHECK(mgr.handle_packet(0x0C, sp_neg.buf.data(), sp_neg.buf.size()));
    SS_CHECK(std::abs(mgr.find(203)->pitch - (-90.0f)) < 1e-4f);

    // Cobweb (30) is targetable but not solid; ladder (65) is both, as a 0.125 plate
    SS_CHECK(pillar_w.set_block_state(0, 65, 2, 30 << 4));
    SS_CHECK(pillar_w.set_block_state(0, 66, 2, (65 << 4) | 2));
    ss::SmallBoxList phys_empty;
    ss::get_block_collision_boxes_fast(0, 65, 2, 30 << 4, &pillar_w, phys_empty);
    SS_CHECK(phys_empty.empty());
    ss::get_block_collision_boxes_fast(0, 66, 2, (65 << 4) | 2, &pillar_w, phys_empty);
    SS_CHECK(phys_empty.count == 1u && std::abs(phys_empty.data[0].min_z - 2.875) < 1e-9);
    ss::RaycastResult web_hit{}, lad_hit{};
    SS_CHECK(ss::raycast_world_block(ss::Vec3{0.5f, 65.5f, 0.0f}, ss::Vec3{0.0f, 0.0f, 1.0f}, 4.5, pillar_w, web_hit));
    SS_CHECK(web_hit.kind == ss::RaycastResult::Kind::BLOCK && web_hit.bx == 0 && web_hit.by == 65 && web_hit.bz == 2);
    SS_CHECK(ss::raycast_world_block(ss::Vec3{0.5f, 66.5f, 0.0f}, ss::Vec3{0.0f, 0.0f, 1.0f}, 4.5, pillar_w, lad_hit));
    SS_CHECK(lad_hit.kind == ss::RaycastResult::Kind::BLOCK && lad_hit.bx == 0 && lad_hit.by == 66 && lad_hit.bz == 2);

    // 1. Entity at 3.1..4.5 blocks turns block behind it into MISS (no digging wall behind opponent)
    mgr.clear();
    SS_CHECK(pillar_w.set_block_state(0, 65, 2, 0));
    SS_CHECK(pillar_w.set_block_state(0, 65, 4, 1 << 4));
    auto spawn_player_at = [&](int32_t peid, int32_t sx, int32_t sy, int32_t sz) {
        ss::ByteWriter sp2;
        sp2.write_varint(peid);
        for (int i = 0; i < 16; ++i) sp2.write_u8(static_cast<uint8_t>(peid & 0xFF));
        sp2.write_i32(sx); sp2.write_i32(sy); sp2.write_i32(sz);
        sp2.write_i8(0); sp2.write_i8(0); sp2.write_i16(-1); sp2.write_u8(0x7F);
        SS_CHECK(mgr.handle_packet(0x0C, sp2.buf.data(), sp2.buf.size()));
    };
    spawn_player_at(300, 16, 64 * 32, 114);  // (0.5, 64, 3.5625) -> expanded front 3.1625 > 3.0, wall at 4.0
    SS_CHECK(ss::raycast_combat_d(0.5, 65.0, 0.0, 0.0f, 0.0f, 4.5, 3.0, 1, pillar_w, mgr).kind ==
             ss::RaycastResult::Kind::MISS);

    // 2. Dead entities (S1A status=3 and S1C float idx=6 hp=0) are skipped so live targets behind are hit
    mgr.clear();
    spawn_player_at(301, 16, 64 * 32, 48);  // z=1.5
    spawn_player_at(302, 16, 64 * 32, 80);  // z=2.5
    {
        ss::ByteWriter s1a;
        s1a.write_i32(301);
        s1a.write_i8(3);
        SS_CHECK(mgr.handle_packet(0x1A, s1a.buf.data(), s1a.buf.size()));
        SS_CHECK(mgr.find(301) && mgr.find(301)->dead);
    }
    {
        const ss::RaycastResult alive_hit =
            ss::raycast_combat_d(0.5, 65.0, 0.0, 0.0f, 0.0f, 4.5, 3.0, 1, clear_w, mgr);
        SS_CHECK(alive_hit.kind == ss::RaycastResult::Kind::ENTITY && alive_hit.entity_id == 302);
    }
    {
        ss::ByteWriter s1c;
        s1c.write_varint(302);
        s1c.write_u8(static_cast<uint8_t>((3u << 5) | 6u));
        s1c.write_f32(0.0f);
        s1c.write_u8(0x7F);
        SS_CHECK(mgr.handle_packet(0x1C, s1c.buf.data(), s1c.buf.size()));
        SS_CHECK(mgr.find(302) && mgr.find(302)->dead);
    }
    SS_CHECK(ss::raycast_combat_d(0.5, 65.0, 0.0, 0.0f, 0.0f, 4.5, 3.0, 1, clear_w, mgr).kind ==
             ss::RaycastResult::Kind::MISS);

    // 3. Reusing entity ID resets dead & hurt_ticks
    if (ss::Entity* e301 = mgr.find_mut(301)) e301->hurt_ticks = 9;
    spawn_player_at(301, 16, 64 * 32, 48);
    SS_CHECK(mgr.find(301) && !mgr.find(301)->dead && mgr.find(301)->hurt_ticks == 0);

    // 4. S18 small-delta threshold (<0.03125, <0.015625, <0.03125) keeps current pos as target
    {
        ss::ByteWriter s18a;
        s18a.write_varint(301);
        s18a.write_i32(18); s18a.write_i32(64 * 32); s18a.write_i32(48);
        s18a.write_i8(0); s18a.write_i8(0); s18a.write_bool(true);
        SS_CHECK(mgr.handle_packet(0x18, s18a.buf.data(), s18a.buf.size()));
        mgr.tick();  // pos_x advances to 0.5 + 0.0625/3 = 0.520833...
        const double px_after = mgr.find(301)->pos_x;

        ss::ByteWriter s18b;
        s18b.write_varint(301);
        s18b.write_i32(17); s18b.write_i32(64 * 32); s18b.write_i32(48);  // dx = 0.0104 < 0.03125
        s18b.write_i8(0); s18b.write_i8(0); s18b.write_bool(true);
        SS_CHECK(mgr.handle_packet(0x18, s18b.buf.data(), s18b.buf.size()));
        SS_CHECK(std::abs(mgr.find(301)->target_x - px_after) < 1e-9);
    }

    // 5. Large fireball (S0E type=63) exact 1.0x1.0 dimensions + 1.0 border expansion
    mgr.clear();
    spawn_proj(303, 63, 112);  // z=3.5 -> expanded front 3.5 - 0.5 - 1.0 = 2.0 <= 3.0
    SS_CHECK(mgr.find(303) && mgr.find(303)->half_width == 0.5f && mgr.find(303)->height == 1.0f);
    {
        const ss::RaycastResult lfb =
            ss::raycast_combat_d(0.5, 65.0, 0.0, 0.0f, 0.0f, 4.5, 3.0, 1, clear_w, mgr);
        SS_CHECK(lfb.kind == ss::RaycastResult::Kind::ENTITY && lfb.entity_id == 303);
    }

    // 6. Double-precision raycast at large world coordinates
    spawn_player_at(304, 300000 * 32 + 16, 64 * 32, -250000 * 32 + 80);
    {
        const ss::RaycastResult far_hit =
            ss::raycast_combat_d(300000.5, 65.0, -250000.0, 0.0f, 0.0f, 4.5, 3.0, 1, clear_w, mgr);
        SS_CHECK(far_hit.kind == ss::RaycastResult::Kind::ENTITY && far_hit.entity_id == 304);
    }

    // 7. Spectator exclusion (S38 gamemode=3 skips spectator in front and hits invisible player behind)
    mgr.clear();
    spawn_player_at(305, 16, 64 * 32, 48);  // spectator at z=1.5
    spawn_player_at(306, 16, 64 * 32, 80);  // live invisible target at z=2.5
    if (ss::Entity* s305 = mgr.find_mut(305)) s305->spectator = true;
    if (ss::Entity* s306 = mgr.find_mut(306)) s306->invisible = true;
    {
        const ss::RaycastResult spec_pass =
            ss::raycast_combat_d(0.5, 65.0, 0.0, 0.0f, 0.0f, 4.5, 3.0, 1, clear_w, mgr);
        SS_CHECK(spec_pass.kind == ss::RaycastResult::Kind::ENTITY && spec_pass.entity_id == 306);

        ss::HudState sp_hs;
        uint8_t su[16]{};
        su[15] = 77;
        ss::ByteWriter s38_add;
        s38_add.write_varint(0); s38_add.write_varint(1);
        s38_add.write_bytes(su, 16);
        s38_add.write_string("Spec"); s38_add.write_varint(0);
        s38_add.write_varint(0); s38_add.write_varint(15); s38_add.write_bool(false);
        SS_CHECK(sp_hs.handle_packet(0x38, s38_add.buf.data(), s38_add.buf.size(), 1000ULL));
        SS_CHECK(!sp_hs.is_player_spectator(su));

        ss::ByteWriter s38_gm;
        s38_gm.write_varint(1); s38_gm.write_varint(1);
        s38_gm.write_bytes(su, 16); s38_gm.write_varint(3);
        SS_CHECK(sp_hs.handle_packet(0x38, s38_gm.buf.data(), s38_gm.buf.size(), 2000ULL));
        SS_CHECK(sp_hs.is_player_spectator(su));
    }

    // 8. Vanilla 1.0-tall fence raycast selection shoots over fence while movement box stays 1.5-tall
    mgr.clear();
    SS_CHECK(pillar_w.set_block_state(0, 64, 0, 0));
    SS_CHECK(pillar_w.set_block_state(0, 64, 1, 85u << 4));
    SS_CHECK(pillar_w.set_block_state(0, 65, 1, 0));
    SS_CHECK(pillar_w.set_block_state(0, 65, 2, 0));
    {
        ss::SmallBoxList fboxes;
        ss::get_block_collision_boxes_fast(0, 64, 1, 85u << 4, &pillar_w, fboxes);
        SS_CHECK(fboxes.count == 1u && std::abs(fboxes.data[0].max_y - 65.5) < 1e-6);

        spawn_player_at(307, 16, 64 * 32, 80);  // z=2.5 behind fence
        const ss::RaycastResult over_fence =
            ss::raycast_combat_d(0.5, 65.25, 0.0, 0.0f, 0.0f, 4.5, 3.0, 1, pillar_w, mgr);
        SS_CHECK(over_fence.kind == ss::RaycastResult::Kind::ENTITY && over_fence.entity_id == 307);
    }

    // 9. Dynamic Baby Zombie & Slime S1C hitbox scaling
    {
        auto spawn_mob = [&](int32_t meid, uint8_t mtype) {
            ss::ByteWriter sm;
            sm.write_varint(meid);
            sm.write_u8(mtype);
            sm.write_i32(0); sm.write_i32(64 * 32); sm.write_i32(0);
            sm.write_i8(0); sm.write_i8(0); sm.write_i8(0);
            sm.write_i16(0); sm.write_i16(0); sm.write_i16(0);
            sm.write_u8(0x7F);
            SS_CHECK(mgr.handle_packet(0x0F, sm.buf.data(), sm.buf.size()));
        };
        spawn_mob(308, 54);
        ss::ByteWriter bz;
        bz.write_varint(308);
        bz.write_u8(static_cast<uint8_t>(12u));  // type=0 byte, idx=12
        bz.write_i8(1);
        bz.write_u8(0x7F);
        SS_CHECK(mgr.handle_packet(0x1C, bz.buf.data(), bz.buf.size()));
        SS_CHECK(mgr.find(308) && std::abs(mgr.find(308)->half_width - 0.15f) < 1e-5f &&
                 std::abs(mgr.find(308)->height - 0.975f) < 1e-5f);

        spawn_mob(309, 55);
        ss::ByteWriter sl;
        sl.write_varint(309);
        sl.write_u8(static_cast<uint8_t>(16u));  // type=0 byte, idx=16
        sl.write_i8(4);
        sl.write_u8(0x7F);
        SS_CHECK(mgr.handle_packet(0x1C, sl.buf.data(), sl.buf.size()));
        SS_CHECK(mgr.find(309) && std::abs(mgr.find(309)->half_width - 1.02f) < 1e-5f &&
                 std::abs(mgr.find(309)->height - 2.04f) < 1e-5f);
    }

    // 10. ArmorStand (S0F type=30 / S0E type=78) holograms vs NPCs & EnderCrystal raycast
    {
        mgr.clear();
        // Player NPC behind hologram at z=2.5 (x=0.5, y=64.0, z=2.5)
        spawn_player_at(400, 16, 64 * 32, 80);

        // S0F type=30 Marker ArmorStand stacked directly in front at z=1.5
        ss::ByteWriter sm;
        sm.write_varint(401);
        sm.write_u8(30);  // ArmorStand
        sm.write_i32(16); sm.write_i32(64 * 32); sm.write_i32(48);
        sm.write_i8(0); sm.write_i8(0); sm.write_i8(0);
        sm.write_i16(0); sm.write_i16(0); sm.write_i16(0);
        sm.write_u8(0x00); sm.write_i8(0x20);                      // idx=0 invisible
        sm.write_u8(static_cast<uint8_t>((4u << 5) | 2u));         // idx=2 string CustomName
        sm.write_string("\xC2\xA7" "aJoin Room");
        sm.write_u8(3u); sm.write_i8(1);                           // idx=3 CustomNameVisible
        sm.write_u8(10u); sm.write_i8(0x10);                       // idx=10 Marker flag
        sm.write_u8(0x7F);
        SS_CHECK(mgr.handle_packet(0x0F, sm.buf.data(), sm.buf.size()));
        const ss::Entity* mstand = mgr.find(401);
        SS_CHECK(mstand && mstand->kind == ss::Entity::Kind::ARMOR_STAND &&
                 mstand->armor_stand_marker && mstand->half_width == 0.0f &&
                 mstand->height == 0.0f && mstand->name == "Join Room" &&
                 mstand->custom_name_visible);

        // Marker ArmorStand must NEVER steal raycast from Player NPC behind it
        const ss::RaycastResult hit_npc =
            ss::raycast_combat_d(0.5, 65.0, 0.0, 0.0f, 0.0f, 4.5, 3.0, 1, clear_w, mgr);
        SS_CHECK(hit_npc.kind == ss::RaycastResult::Kind::ENTITY && hit_npc.entity_id == 400);

        // Legacy invisible non-marker ArmorStand in front at z=1.5 still yields to primary Player NPC behind it
        ss::ByteWriter unmark;
        unmark.write_varint(401);
        unmark.write_u8(10u); unmark.write_i8(0x00);
        unmark.write_u8(0x7F);
        SS_CHECK(mgr.handle_packet(0x1C, unmark.buf.data(), unmark.buf.size()));
        SS_CHECK(!mstand->armor_stand_marker && std::abs(mstand->half_width - 0.25f) < 1e-5f);
        const ss::RaycastResult hit_npc2 =
            ss::raycast_combat_d(0.5, 65.0, 0.0, 0.0f, 0.0f, 4.5, 3.0, 1, clear_w, mgr);
        SS_CHECK(hit_npc2.kind == ss::RaycastResult::Kind::ENTITY && hit_npc2.entity_id == 400);

        // Standalone invisible non-marker ArmorStand remains clickable when no primary entity is hit
        mgr.entities.erase(400);
        const ss::RaycastResult hit_invis_stand =
            ss::raycast_combat_d(0.5, 65.0, 0.0, 0.0f, 0.0f, 4.5, 3.0, 1, clear_w, mgr);
        SS_CHECK(hit_invis_stand.kind == ss::RaycastResult::Kind::ENTITY && hit_invis_stand.entity_id == 401);

        // S0E type=78 ArmorStand with Small flag (0x01) + CustomName
        mgr.clear();
        ss::ByteWriter so;
        so.write_varint(402);
        so.write_i8(78);
        so.write_i32(16); so.write_i32(64 * 32); so.write_i32(64);
        so.write_i8(0); so.write_i8(0);
        so.write_i32(0);
        SS_CHECK(mgr.handle_packet(0x0E, so.buf.data(), so.buf.size()));

        ss::ByteWriter sm_small;
        sm_small.write_varint(402);
        sm_small.write_u8(10u); sm_small.write_i8(0x01);
        sm_small.write_u8(static_cast<uint8_t>((4u << 5) | 2u));
        sm_small.write_string("\xC2\xA7" "eBedWars NPC");
        sm_small.write_u8(0x7F);
        SS_CHECK(mgr.handle_packet(0x1C, sm_small.buf.data(), sm_small.buf.size()));
        const ss::Entity* s78 = mgr.find(402);
        SS_CHECK(s78 && s78->kind == ss::Entity::Kind::ARMOR_STAND && s78->armor_stand_small &&
                 std::abs(s78->half_width - 0.125f) < 1e-5f &&
                 std::abs(s78->height - 0.9875f) < 1e-5f &&
                 s78->name == "BedWars NPC");
        const ss::RaycastResult hit_s78 =
            ss::raycast_combat_d(0.5, 64.5, 0.0, 0.0f, 0.0f, 4.5, 3.0, 1, clear_w, mgr);
        SS_CHECK(hit_s78.kind == ss::RaycastResult::Kind::ENTITY && hit_s78.entity_id == 402);

        // S0E type=51 EnderCrystal is clickable
        mgr.clear();
        ss::ByteWriter ec;
        ec.write_varint(403);
        ec.write_i8(51);
        ec.write_i32(16); ec.write_i32(64 * 32); ec.write_i32(80);
        ec.write_i8(0); ec.write_i8(0);
        ec.write_i32(0);
        SS_CHECK(mgr.handle_packet(0x0E, ec.buf.data(), ec.buf.size()));
        const ss::RaycastResult hit_ec =
            ss::raycast_combat_d(0.5, 65.0, 0.0, 0.0f, 0.0f, 4.5, 3.0, 1, clear_w, mgr);
        SS_CHECK(hit_ec.kind == ss::RaycastResult::Kind::ENTITY && hit_ec.entity_id == 403);
    }

    // 11. S04 EntityEquipment dyed leather color + enchant mask + empty slot clear
    {
        mgr.clear();
        spawn_player_at(500, 16, 64 * 32, 64);

        auto write_nbt_str = [](ss::ByteWriter& w, std::string_view s) {
            w.write_u16(static_cast<uint16_t>(s.size()));
            w.write_bytes(reinterpret_cast<const uint8_t*>(s.data()), s.size());
        };
        ss::ByteWriter eq;
        eq.write_varint(500);
        eq.write_i16(3);   // chestplate slot
        eq.write_i16(299); // Leather Chestplate
        eq.write_i8(1);
        eq.write_i16(0);
        eq.write_u8(10); write_nbt_str(eq, "");
        eq.write_u8(10); write_nbt_str(eq, "display");
        eq.write_u8(3);  write_nbt_str(eq, "color");
        eq.write_i32(0xE53935);
        eq.write_u8(0);
        eq.write_u8(9);  write_nbt_str(eq, "ench");
        eq.write_u8(10);
        eq.write_i32(1);
        eq.write_u8(2); write_nbt_str(eq, "id"); eq.write_i16(0);
        eq.write_u8(2); write_nbt_str(eq, "lvl"); eq.write_i16(4);
        eq.write_u8(0);
        eq.write_u8(0);
        SS_CHECK(mgr.handle_packet(0x04, eq.buf.data(), eq.buf.size()));

        const ss::Entity* pe = mgr.find(500);
        SS_CHECK(pe && pe->equipment_id[3] == 299 &&
                 pe->equipment_rgba[3] == 0xFFE53935u &&
                 (pe->equipment_enchant_mask & (1u << 3)) != 0u);

        ss::ByteWriter eq_clr;
        eq_clr.write_varint(500);
        eq_clr.write_i16(3);
        eq_clr.write_i16(-1);
        SS_CHECK(mgr.handle_packet(0x04, eq_clr.buf.data(), eq_clr.buf.size()));
        SS_CHECK(pe->equipment_id[3] == -1 &&
                 pe->equipment_rgba[3] == 0u &&
                 (pe->equipment_enchant_mask & (1u << 3)) == 0u);
    }

    std::printf("[PASS] test_entities_and_combat\n");
}

void test_hud_state_and_audio() {
    ss::HudState hs;
    uint8_t u1[16]{}, u2[16]{};
    u1[15] = 1;
    u2[15] = 2;

    // 1. S38 PlayerListItem add (2 players) + ping update + remove
    ss::ByteWriter tab_add;
    tab_add.write_varint(0);
    tab_add.write_varint(2);
    auto write_tab_entry = [&](const uint8_t* u, const char* name, int32_t ping) {
        tab_add.write_bytes(u, 16);
        tab_add.write_string(name);
        tab_add.write_varint(0);
        tab_add.write_varint(0);
        tab_add.write_varint(ping);
        tab_add.write_bool(false);
    };
    write_tab_entry(u1, "Slipper_1", 14);
    write_tab_entry(u2, "BotPvP", 28);
    SS_CHECK(hs.handle_packet(0x38, tab_add.buf.data(), tab_add.buf.size(), 1000));
    SS_CHECK(hs.tab_players.size() == 2);
    SS_CHECK(hs.lookup_player_name(u2) == "BotPvP");
    SS_CHECK(hs.lookup_self_ping("Slipper_1") == 14);

    ss::ByteWriter tab_ping;
    tab_ping.write_varint(2);
    tab_ping.write_varint(1);
    tab_ping.write_bytes(u1, 16);
    tab_ping.write_varint(9);
    SS_CHECK(hs.handle_packet(0x38, tab_ping.buf.data(), tab_ping.buf.size(), 1000));
    SS_CHECK(hs.lookup_self_ping("Slipper_1") == 9);

    // 2. S3B/S3D/S3E/S3C Scoreboard sidebar with team prefix/suffix + color
    ss::ByteWriter obj;
    obj.write_string("pvp");
    obj.write_i8(0);
    obj.write_string("\xC2\xA7" "eSLIPPER PVP");
    obj.write_string("integer");
    SS_CHECK(hs.handle_packet(0x3B, obj.buf.data(), obj.buf.size(), 1000));

    ss::ByteWriter disp;
    disp.write_i8(1);
    disp.write_string("pvp");
    SS_CHECK(hs.handle_packet(0x3D, disp.buf.data(), disp.buf.size(), 1000));

    ss::ByteWriter tm;
    tm.write_string("red");
    tm.write_i8(0);
    tm.write_string("Red");
    tm.write_string("\xC2\xA7" "c[RED] ");
    tm.write_string("\xC2\xA7" "7*");
    tm.write_i8(1);
    tm.write_string("always");
    tm.write_i8(12);
    tm.write_varint(1);
    tm.write_string("BotPvP");
    SS_CHECK(hs.handle_packet(0x3E, tm.buf.data(), tm.buf.size(), 1000));
    SS_CHECK(hs.team_color_for("BotPvP") == ss::mc_color_rgba(12));

    ss::ByteWriter sc1, sc2;
    sc1.write_string("Kills: 3"); sc1.write_varint(0); sc1.write_string("pvp"); sc1.write_varint(1);
    sc2.write_string("BotPvP"); sc2.write_varint(0); sc2.write_string("pvp"); sc2.write_varint(5);
    SS_CHECK(hs.handle_packet(0x3C, sc1.buf.data(), sc1.buf.size(), 1000));
    SS_CHECK(hs.handle_packet(0x3C, sc2.buf.data(), sc2.buf.size(), 1000));

    std::string sb_title;
    std::vector<ss::SidebarLine> sb_lines;
    hs.build_sidebar(sb_title, sb_lines);
    SS_CHECK(sb_title == "SLIPPER PVP" && sb_lines.size() == 2);
    SS_CHECK(sb_lines[0].score == 5 && sb_lines[0].text == "[RED] BotPvP*");
    SS_CHECK(sb_lines[1].score == 1 && sb_lines[1].text == "Kills: 3");

    // 3. S45 Title + ActionBar expiry
    ss::ByteWriter ttl;
    ttl.write_varint(0);
    ttl.write_string("{\"text\":\"FIGHT!\"}");
    SS_CHECK(hs.handle_packet(0x45, ttl.buf.data(), ttl.buf.size(), 1000));
    SS_CHECK(hs.title_text == "FIGHT!" && hs.title_until_ns > 1000);
    hs.set_actionbar("Ready", 1000);
    SS_CHECK(hs.actionbar_text == "Ready" && hs.actionbar_until_ns > 1000);

    // 3b. S38 ADD + REMOVE preserves cached UUID->name, S3E prefix/color precedence, on_respawn(), JSON color
    {
        uint8_t u3[16]{};
        u3[15] = 3;
        ss::ByteWriter tab_add3;
        tab_add3.write_varint(0);
        tab_add3.write_varint(1);
        tab_add3.write_bytes(u3, 16);
        tab_add3.write_string("SunPlayer");
        tab_add3.write_varint(0);
        tab_add3.write_varint(0);
        tab_add3.write_varint(21);
        tab_add3.write_bool(true);
        tab_add3.write_string("{\"color\":\"yellow\",\"text\":\"SunPlayer\"}");
        SS_CHECK(hs.handle_packet(0x38, tab_add3.buf.data(), tab_add3.buf.size(), 2000));
        SS_CHECK(hs.player_display_color(u3) == ss::mc_color_rgba(14));

        ss::ByteWriter tab_rm;
        tab_rm.write_varint(4);
        tab_rm.write_varint(1);
        tab_rm.write_bytes(u2, 16);
        SS_CHECK(hs.handle_packet(0x38, tab_rm.buf.data(), tab_rm.buf.size(), 2000));
        SS_CHECK(hs.tab_players.size() == 2u);
        SS_CHECK(hs.lookup_player_name(u2) == "BotPvP");

        ss::ByteWriter tm_pfx;
        tm_pfx.write_string("red_pfx");
        tm_pfx.write_i8(0);
        tm_pfx.write_string("RedPfx");
        tm_pfx.write_string("\xC2\xA7" "7[\xC2\xA7" "cR\xC2\xA7" "7] \xC2\xA7" "c");
        tm_pfx.write_string("");
        tm_pfx.write_i8(1);
        tm_pfx.write_string("always");
        tm_pfx.write_i8(15);  // Spigot default white, must lose to last prefix code (§c = 12)
        tm_pfx.write_varint(1);
        tm_pfx.write_string("RedPlayer");
        SS_CHECK(hs.handle_packet(0x3E, tm_pfx.buf.data(), tm_pfx.buf.size(), 2000));
        SS_CHECK(hs.team_color_for("RedPlayer") == ss::mc_color_rgba(12));
        SS_CHECK(hs.team_prefix_for("RedPlayer") == "[R] ");

        ss::ByteWriter tm_via;
        tm_via.write_string("blue_via");
        tm_via.write_i8(0);
        tm_via.write_string("BlueVia");
        tm_via.write_string("");
        tm_via.write_string("");
        tm_via.write_i8(1);
        tm_via.write_string("always");
        tm_via.write_i8(9);
        tm_via.write_varint(1);
        tm_via.write_string("BluePlayer");
        SS_CHECK(hs.handle_packet(0x3E, tm_via.buf.data(), tm_via.buf.size(), 2000));
        SS_CHECK(hs.team_color_for("BluePlayer") == ss::mc_color_rgba(9));

        hs.on_respawn();
        SS_CHECK(hs.title_text.empty() && hs.actionbar_text.empty());
        SS_CHECK(hs.lookup_player_name(u2) == "BotPvP");
        SS_CHECK(hs.team_color_for("RedPlayer") == ss::mc_color_rgba(12));

        hs.clear();
        SS_CHECK(hs.lookup_player_name(u2).empty());
        SS_CHECK(hs.team_color_for("RedPlayer") == 0u);
    }

    // 4. Q3 PCM cue synthesis validation
    for (ss::SoundCue c : {ss::SoundCue::Hit, ss::SoundCue::Crit, ss::SoundCue::Hurt, ss::SoundCue::Block}) {
        const auto pcm = ss::generate_cue_pcm(c);
        SS_CHECK(pcm.size() > 1000u && pcm.back() == 0);
        int max_amp = 0;
        for (int16_t s : pcm) max_amp = std::max(max_amp, std::abs(static_cast<int>(s)));
        SS_CHECK(max_amp > 1000 && max_amp <= 32767);
    }

    // 5. Simple ItemTextureAtlas procedural fallbacks + Config UX defaults
    ss::ItemTextureAtlas atlas;
    atlas.init_fallbacks();
    SS_CHECK(atlas.pixels.size() == 512u * 256u * 4u);
    const ss::IconUV uv_sw = atlas.lookup(276, 0);   // Diamond sword -> kFbSword (no tint_fallback)
    const ss::IconUV uv_cp = atlas.lookup(345, 0);   // Compass -> kFbCompass
    const ss::IconUV uv_bw = atlas.lookup(261, 0);   // Bow -> kFbCompass fallback
    const ss::IconUV uv_ap = atlas.lookup(260, 0);   // Apple -> kFbApple fallback
    const ss::IconUV uv_st = atlas.lookup(364, 0);   // Steak -> kFbApple fallback
    const ss::IconUV uv_pr = atlas.lookup(368, 0);   // Pearl -> kFbOrb fallback
    const ss::IconUV uv_rd = atlas.lookup(346, 0);   // Rod -> kFbCompass fallback
    const ss::IconUV uv_sh = atlas.lookup(359, 0);   // Shears -> kFbSword fallback
    const ss::IconUV uv_fb = atlas.lookup(385, 0);   // Fireball -> kFbOrb fallback
    const ss::IconUV uv_wb = atlas.lookup(326, 0);   // Water bucket -> generic tint fallback
    const ss::IconUV uv_bd = atlas.lookup(355, 14);  // Bed -> kFbBed
    const ss::IconUV uv_un = atlas.lookup(999, 0);   // Unknown -> tint_fallback == true
    SS_CHECK(uv_sw.u0 >= 0.0f && uv_sw.u1 <= 1.0f && !uv_sw.tint_fallback);
    SS_CHECK(uv_cp.u0 != uv_sw.u0 && !uv_cp.tint_fallback);
    SS_CHECK(uv_bw.u0 == uv_cp.u0 && !uv_bw.tint_fallback);
    SS_CHECK(!uv_ap.tint_fallback && uv_ap.u0 == uv_st.u0);
    SS_CHECK(!uv_pr.tint_fallback && uv_pr.u0 == uv_fb.u0);
    SS_CHECK(!uv_rd.tint_fallback && !uv_sh.tint_fallback && uv_wb.tint_fallback);
    SS_CHECK(uv_bd.u0 != uv_sw.u0 && !uv_bd.tint_fallback);
    SS_CHECK(uv_un.tint_fallback);

    ss::Config ux_cfg;
    SS_CHECK(ux_cfg.always_sprint && !ux_cfg.show_keystrokes && !ux_cfg.show_armor_hud &&
             !ux_cfg.show_scoreboard && !ux_cfg.scoreboard_numbers && !ux_cfg.show_coords);

    // 6. Persistent disk cache round-trip for BlockPalette + ItemTextureAtlas
    {
        const char* old_xdg = std::getenv("XDG_CACHE_HOME");
        std::string saved_xdg = old_xdg ? old_xdg : "";
        const std::string tmp_root = "/tmp/ss_test_cache_" + std::to_string(static_cast<long>(getpid()));
        const std::string tmp_cache = tmp_root + "/cache";
        const std::string tmp_packs = tmp_root + "/packs";
        mkdir(tmp_root.c_str(), 0755);
        mkdir(tmp_cache.c_str(), 0755);
        mkdir(tmp_packs.c_str(), 0755);
        setenv("XDG_CACHE_HOME", tmp_cache.c_str(), 1);

        // Build minimal 1x1 RGBA PNG for stone.png and diamond_sword.png inside a stored ZIP
        std::vector<uint8_t> png_1x1;
        {
            const uint8_t ihdr[13] = {0, 0, 0, 1, 0, 0, 0, 1, 8, 6, 0, 0, 0};
            const uint8_t raw_row[5] = {0, 0x33, 0x66, 0x99, 0xFF};
            uint8_t zdat[32]{};
            uLongf zlen = sizeof(zdat);
            SS_CHECK(compress2(zdat, &zlen, raw_row, sizeof(raw_row), Z_DEFAULT_COMPRESSION) == Z_OK);
            auto push_chunk = [&](const char* tag, const uint8_t* payload, size_t plen) {
                const uint32_t len_be = static_cast<uint32_t>(plen);
                png_1x1.push_back((len_be >> 24) & 0xFF); png_1x1.push_back((len_be >> 16) & 0xFF);
                png_1x1.push_back((len_be >> 8) & 0xFF); png_1x1.push_back(len_be & 0xFF);
                const size_t crc_start = png_1x1.size();
                png_1x1.insert(png_1x1.end(), tag, tag + 4);
                if (plen) png_1x1.insert(png_1x1.end(), payload, payload + plen);
                const uint32_t crc = static_cast<uint32_t>(crc32(0L, png_1x1.data() + crc_start, static_cast<uInt>(4 + plen)));
                png_1x1.push_back((crc >> 24) & 0xFF); png_1x1.push_back((crc >> 16) & 0xFF);
                png_1x1.push_back((crc >> 8) & 0xFF); png_1x1.push_back(crc & 0xFF);
            };
            const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
            png_1x1.insert(png_1x1.end(), sig, sig + 8);
            push_chunk("IHDR", ihdr, sizeof(ihdr));
            push_chunk("IDAT", zdat, zlen);
            push_chunk("IEND", nullptr, 0);
        }
        auto write_le16 = [](std::vector<uint8_t>& b, uint16_t v) {
            b.push_back(v & 0xFF); b.push_back((v >> 8) & 0xFF);
        };
        auto write_le32 = [](std::vector<uint8_t>& b, uint32_t v) {
            b.push_back(v & 0xFF); b.push_back((v >> 8) & 0xFF);
            b.push_back((v >> 16) & 0xFF); b.push_back((v >> 24) & 0xFF);
        };
        std::vector<uint8_t> zip_bytes;
        struct ZipRec { std::string name; uint32_t off; uint32_t sz; uint32_t crc; };
        std::vector<ZipRec> recs;
        const char* names[2] = {
            "assets/minecraft/textures/blocks/stone.png",
            "assets/minecraft/textures/items/diamond_sword.png",
        };
        const uint32_t pcrc = static_cast<uint32_t>(crc32(0L, png_1x1.data(), static_cast<uInt>(png_1x1.size())));
        const uint32_t psz = static_cast<uint32_t>(png_1x1.size());
        for (const char* nm : names) {
            const uint32_t off = static_cast<uint32_t>(zip_bytes.size());
            const uint16_t nlen = static_cast<uint16_t>(std::strlen(nm));
            write_le32(zip_bytes, 0x04034B50u);
            write_le16(zip_bytes, 20); write_le16(zip_bytes, 0); write_le16(zip_bytes, 0);
            write_le16(zip_bytes, 0); write_le16(zip_bytes, 0);
            write_le32(zip_bytes, pcrc); write_le32(zip_bytes, psz); write_le32(zip_bytes, psz);
            write_le16(zip_bytes, nlen); write_le16(zip_bytes, 0);
            zip_bytes.insert(zip_bytes.end(), nm, nm + nlen);
            zip_bytes.insert(zip_bytes.end(), png_1x1.begin(), png_1x1.end());
            recs.push_back({nm, off, psz, pcrc});
        }
        const uint32_t cd_off = static_cast<uint32_t>(zip_bytes.size());
        for (const auto& rc : recs) {
            const uint16_t nlen = static_cast<uint16_t>(rc.name.size());
            write_le32(zip_bytes, 0x02014B50u);
            write_le16(zip_bytes, 20); write_le16(zip_bytes, 20); write_le16(zip_bytes, 0); write_le16(zip_bytes, 0);
            write_le16(zip_bytes, 0); write_le16(zip_bytes, 0);
            write_le32(zip_bytes, rc.crc); write_le32(zip_bytes, rc.sz); write_le32(zip_bytes, rc.sz);
            write_le16(zip_bytes, nlen); write_le16(zip_bytes, 0); write_le16(zip_bytes, 0);
            write_le16(zip_bytes, 0); write_le16(zip_bytes, 0); write_le32(zip_bytes, 0);
            write_le32(zip_bytes, rc.off);
            zip_bytes.insert(zip_bytes.end(), rc.name.begin(), rc.name.end());
        }
        const uint32_t cd_sz = static_cast<uint32_t>(zip_bytes.size()) - cd_off;
        write_le32(zip_bytes, 0x06054B50u);
        write_le16(zip_bytes, 0); write_le16(zip_bytes, 0);
        write_le16(zip_bytes, 2); write_le16(zip_bytes, 2);
        write_le32(zip_bytes, cd_sz); write_le32(zip_bytes, cd_off);
        write_le16(zip_bytes, 0);

        const std::string zip_path = tmp_packs + "/OneCraft-1.8.zip";
        SS_CHECK(ss::atomic_write_file(zip_path, zip_bytes.data(), zip_bytes.size()));

        ss::BlockPalette pal1, pal2;
        pal1.load_from_local_packs(tmp_packs, "", true);
        pal2.load_from_local_packs(tmp_packs, "", true);
        SS_CHECK(pal1.loaded_pack_textures == 1 && pal2.loaded_pack_textures == 1);
        SS_CHECK(pal1.color_for_state(1 << 4) == pal2.color_for_state(1 << 4));

        ss::ItemTextureAtlas ia1, ia2;
        ia1.load(tmp_packs, "");
        ia2.load(tmp_packs, "");
        SS_CHECK(ia1.loaded_pack_icons == 2 && ia2.loaded_pack_icons == 2);
        SS_CHECK(ia1.pixels == ia2.pixels);
        const ss::IconUV uv1 = ia1.lookup(276, 0);
        const ss::IconUV uv2 = ia2.lookup(276, 0);
        SS_CHECK(!uv2.tint_fallback && uv1.u0 == uv2.u0 && uv1.v0 == uv2.v0);

        unlink(zip_path.c_str());
        unlink((tmp_cache + "/slippersteve/palette_v2.bin").c_str());
        unlink((tmp_cache + "/slippersteve/item_atlas_v2.bin").c_str());
        rmdir((tmp_cache + "/slippersteve").c_str());
        rmdir(tmp_cache.c_str());
        rmdir(tmp_packs.c_str());
        rmdir(tmp_root.c_str());
        if (old_xdg) setenv("XDG_CACHE_HOME", saved_xdg.c_str(), 1);
        else unsetenv("XDG_CACHE_HOME");
    }

    std::printf("[PASS] test_hud_state_and_audio\n");
}

void test_optimizations_and_autotool() {
    // 1. CLI flags & defaults for new optimizations + --autotool
    auto run_cli = [](std::initializer_list<const char*> args, ss::Config& out) -> ss::CliParseStatus {
        std::vector<std::string> storage;
        storage.reserve(args.size());
        for (const char* a : args) storage.emplace_back(a);
        std::vector<char*> argv;
        argv.reserve(storage.size());
        for (std::string& s : storage) argv.push_back(s.data());
        return ss::parse_cli(static_cast<int>(argv.size()), argv.data(), out);
    };
    {
        ss::Config c;
        SS_CHECK(!c.auto_tool && c.spherical_culling && c.entity_culling &&
                 c.dynamic_fps && c.unfocused_fps == 15 && c.fps_limit == 0);
        SS_CHECK(run_cli({"slippersteve", "--autotool", "--no-spherical-cull",
                          "--no-entity-cull", "--no-dynamic-fps",
                          "--unfocused-fps=10", "--fps-limit=120"}, c) == ss::CliParseStatus::Ok);
        SS_CHECK(c.auto_tool && !c.spherical_culling && !c.entity_culling &&
                 !c.dynamic_fps && c.unfocused_fps == 10 && c.fps_limit == 120);
        SS_CHECK(run_cli({"slippersteve", "--no-autotool"}, c) == ss::CliParseStatus::Ok);
        SS_CHECK(!c.auto_tool);
    }

    // 2. Bit-parallel greedy_mesh_section & greedy_mesh_section_world face-area parity vs brute-force oracle
    {
        ss::PaddedSection psec;
        psec.clear();
        uint32_t rng = 0x12345678u;
        auto next_u32 = [&]() {
            rng ^= rng << 13;
            rng ^= rng >> 17;
            rng ^= rng << 5;
            return rng;
        };
        for (int py = 0; py < 18; ++py) {
            for (int pz = 0; pz < 18; ++pz) {
                for (int px = 0; px < 18; ++px) {
                    const uint32_t r = next_u32() % 10u;
                    psec.set_padded(px, py, pz, (r < 4u) ? static_cast<uint16_t>((r % 3u) + 1u) : 0u);
                }
            }
        }
        static constexpr int kDx[6] = {1, -1, 0, 0, 0, 0};
        static constexpr int kDy[6] = {0, 0, 1, -1, 0, 0};
        static constexpr int kDz[6] = {0, 0, 0, 0, 1, -1};
        // Each exposed face must be covered exactly once in its own color. Any other covered cell must
        // sit behind an opaque block, where the quad cannot be seen.
        auto check_cover = [&](const std::vector<ss::PackedQuad>& quads, const ss::PaddedSection& sec,
                               auto&& color_of, auto&& exposed, auto&& opaque) {
            std::vector<uint8_t> hits(6u * 4096u, 0u);
            for (const auto& q : quads) {
                const ss::SectionCover::Box b = ss::quad_local_box(q);
                const uint32_t f = ss::quad_face(q);
                const int axis = static_cast<int>(f / 2u);
                int lo[3], hi[3];
                for (int a = 0; a < 3; ++a) { lo[a] = b.lo[a]; hi[a] = b.hi[a]; }
                if ((f & 1u) == 0u) --lo[axis];
                hi[axis] = lo[axis] + 1;
                for (int y = lo[1]; y < hi[1]; ++y) {
                    for (int z = lo[2]; z < hi[2]; ++z) {
                        for (int x = lo[0]; x < hi[0]; ++x) {
                            const uint16_t st = sec.get_local(x, y, z);
                            const uint16_t nst = sec.blocks[ss::PaddedSection::index(x + 1 + kDx[f], y + 1 + kDy[f], z + 1 + kDz[f])];
                            if (exposed(st, nst)) {
                                SS_CHECK(color_of(st) == q.word1);
                                ++hits[f * 4096u + static_cast<uint32_t>((y * 16 + z) * 16 + x)];
                            } else {
                                SS_CHECK(opaque(nst));
                            }
                        }
                    }
                }
            }
            for (uint32_t f = 0; f < 6u; ++f) {
                for (int y = 0; y < 16; ++y) {
                    for (int z = 0; z < 16; ++z) {
                        for (int x = 0; x < 16; ++x) {
                            const uint16_t st = sec.get_local(x, y, z);
                            const uint16_t nst = sec.blocks[ss::PaddedSection::index(x + 1 + kDx[f], y + 1 + kDy[f], z + 1 + kDz[f])];
                            const uint8_t h = hits[f * 4096u + static_cast<uint32_t>((y * 16 + z) * 16 + x)];
                            SS_CHECK(h == (exposed(st, nst) ? 1u : 0u));
                        }
                    }
                }
            }
        };
        std::vector<ss::PackedQuad> quads;
        ss::greedy_mesh_section(psec, kTestPalette, 4, quads);
        check_cover(quads, psec,
                    [&](uint16_t st) { return kTestPalette[st]; },
                    [](uint16_t st, uint16_t nst) { return st != 0u && nst == 0u; },
                    [](uint16_t nst) { return nst != 0u; });

        // A floor split by a one-block-wide wall merges into one top quad running under the wall
        ss::PaddedSection wall;
        wall.clear();
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) wall.set_local(x, 0, z, 1);
            wall.set_local(8, 1, z, 2);
        }
        quads.clear();
        ss::greedy_mesh_section(wall, kTestPalette, 4, quads);
        uint32_t floor_tops = 0;
        for (const auto& q : quads) {
            if (ss::quad_face(q) == ss::FACE_POS_Y && ss::quad_y(q) == 0u) ++floor_tops;
        }
        SS_CHECK(floor_tops == 1u);

        ss::BlockPalette pal;
        pal.init_defaults(true);
        ss::PaddedSection wsec;
        wsec.clear();
        for (int py = 0; py < 18; ++py) {
            for (int pz = 0; pz < 18; ++pz) {
                for (int px = 0; px < 18; ++px) {
                    const uint32_t r = next_u32() % 12u;
                    uint16_t st = 0u;
                    if (r == 0 || r == 1) st = 1u << 4;         // stone (opaque)
                    else if (r == 2) st = (35u << 4) | 14u;     // red wool (opaque)
                    else if (r == 3) st = 20u << 4;             // glass (translucent)
                    else if (r == 4) st = 9u << 4;              // water (translucent)
                    wsec.set_padded(px, py, pz, st);
                }
            }
        }
        std::vector<ss::PackedQuad> op_q, tr_q;
        ss::greedy_mesh_section_world(wsec, pal, op_q, tr_q);
        auto color = [&](uint16_t st) { return pal.color_for_state(st); };
        auto is_opaque = [&](uint16_t st) { return pal.kind_for_state(st) == ss::BLK_KIND_OPAQUE; };
        check_cover(op_q, wsec, color,
                    [&](uint16_t st, uint16_t nst) { return is_opaque(st) && !is_opaque(nst) && color(st) != 0u; },
                    is_opaque);
        check_cover(tr_q, wsec, color,
                    [&](uint16_t st, uint16_t nst) {
                        const uint8_t nk = pal.kind_for_state(nst);
                        return pal.kind_for_state(st) == ss::BLK_KIND_TRANSLUCENT && color(st) != 0u &&
                               (nk == ss::BLK_KIND_AIR || (nk == ss::BLK_KIND_TRANSLUCENT && (st >> 4) != (nst >> 4)));
                    },
                    [](uint16_t) { return false; });

        // The simplified mesh covers exactly the same faces, with no more quads
        std::vector<ss::PackedQuad> op2, tr2, far_q;
        ss::greedy_mesh_section_world(wsec, pal, op2, tr2, &far_q);
        SS_CHECK(op2.size() == op_q.size() && tr2.size() == tr_q.size());
        SS_CHECK(!far_q.empty() && far_q.size() <= op_q.size());
        {
            auto cells = [&](const std::vector<ss::PackedQuad>& qs) {
                std::vector<uint8_t> hit(6u * 4096u, 0u);
                for (const auto& q : qs) {
                    const ss::SectionCover::Box b = ss::quad_local_box(q);
                    const uint32_t f = ss::quad_face(q);
                    const int axis = static_cast<int>(f / 2u);
                    int lo[3] = {b.lo[0], b.lo[1], b.lo[2]}, hi[3] = {b.hi[0], b.hi[1], b.hi[2]};
                    if ((f & 1u) == 0u) --lo[axis];
                    hi[axis] = lo[axis] + 1;
                    for (int y = lo[1]; y < hi[1]; ++y)
                        for (int z = lo[2]; z < hi[2]; ++z)
                            for (int x = lo[0]; x < hi[0]; ++x) {
                                const uint16_t st = wsec.get_local(x, y, z);
                                const uint16_t nst = wsec.blocks[ss::PaddedSection::index(x + 1 + kDx[f], y + 1 + kDy[f], z + 1 + kDz[f])];
                                if (is_opaque(st) && !is_opaque(nst)) hit[f * 4096u + static_cast<uint32_t>((y * 16 + z) * 16 + x)] = 1u;
                            }
                }
                return hit;
            };
            SS_CHECK(cells(far_q) == cells(op_q));
        }
        // One color stays exact, two mixed colors average
        uint32_t face_mask[256], soft[256];
        uint16_t face_rows[16];
        for (uint32_t i = 0; i < 256u; ++i) face_mask[i] = (i % 16u < 8u) ? 0xFF102030u : ((i & 1u) ? 0xFF000000u : 0xFF404040u);
        for (uint16_t& r : face_rows) r = 0xFFFFu;
        ss::soften_face_colors(face_mask, face_rows, soft);
        SS_CHECK(soft[0] == 0xFF102030u && soft[15] == 0xFF202020u);

        // Section cover boxes contain every quad, at any density
        for (const auto* set : {&quads, &op_q, &tr_q}) {
            for (size_t n : {size_t{1}, set->size() / 9u + 1u, set->size()}) {
                ss::SectionCoverBuilder cb;
                cb.add(set->data(), static_cast<uint32_t>(n));
                const ss::SectionCover cover = cb.build();
                SS_CHECK(cover.count >= 1u && cover.count <= ss::SectionCover::kMaxBoxes);
                for (size_t i = 0; i < n; ++i) {
                    const ss::SectionCover::Box q = ss::quad_local_box((*set)[i]);
                    // Half-block samples across the quad, each inside at least one box
                    for (int a2 = q.lo[0] * 2; a2 <= q.hi[0] * 2; ++a2)
                        for (int b2 = q.lo[1] * 2; b2 <= q.hi[1] * 2; ++b2)
                            for (int c2 = q.lo[2] * 2; c2 <= q.hi[2] * 2; ++c2) {
                                bool in = false;
                                for (uint32_t k = 0; k < cover.count && !in; ++k) {
                                    const auto& b = cover.box[k];
                                    in = a2 >= b.lo[0] * 2 && a2 <= b.hi[0] * 2 && b2 >= b.lo[1] * 2 &&
                                         b2 <= b.hi[1] * 2 && c2 >= b.lo[2] * 2 && c2 <= b.hi[2] * 2;
                                }
                                SS_CHECK(in);
                            }
                }
            }
        }
        ss::SectionCoverBuilder flat;
        const ss::PackedQuad floor_q = ss::pack_quad(0, 0, 0, 16, 16, ss::FACE_POS_Y, 0, 0, 1u);
        flat.add(&floor_q, 1u);
        SS_CHECK(flat.build().count == 1u);

        // Fast visibility shortcuts
        ss::PaddedSection vsec;
        vsec.clear();
        SS_CHECK(ss::compute_section_visibility(vsec, pal) == 0xFFFFFFFFFULL);
        for (int x = 0; x < 16; ++x)
            for (int z = 0; z < 10; ++z)
                vsec.set_local(x, 0, z, 1u << 4);  // 160 < 256 opaque blocks
        SS_CHECK(ss::compute_section_visibility(vsec, pal) == 0xFFFFFFFFFULL);
        vsec.clear();
        for (int y = 0; y < 16; ++y)
            for (int z = 0; z < 16; ++z)
                for (int x = 0; x < 16; ++x)
                    vsec.set_local(x, y, z, 1u << 4);  // 4096 solid
        SS_CHECK(ss::compute_section_visibility(vsec, pal) == 0ULL);
    }

    // 3. ChunkWorld all-air reclamation, camera-distance priority & edit-priority popping
    {
        auto send_s21 = [](ss::ChunkWorld& w, int32_t cx, int32_t cz, bool empty_sec) {
            ss::ByteWriter b;
            b.write_i32(cx); b.write_i32(cz); b.write_bool(true);
            b.write_u16(1u << 4);
            b.write_varint(8192 + 2048 + 2048 + 256);
            std::vector<uint8_t> sec(8192, 0);
            if (!empty_sec) sec[0] = static_cast<uint8_t>((1u << 4) & 0xFFu);
            b.write_bytes(sec.data(), sec.size());
            b.buf.resize(b.buf.size() + 2048 + 2048 + 256, 0xFFu);
            SS_CHECK(w.apply_map_chunk(b.buf.data(), b.buf.size()));
        };
        ss::ChunkWorld w;
        send_s21(w, 5, 0, false);
        send_s21(w, 2, 0, true);   // all-air section must NOT allocate
        send_s21(w, 1, 0, false);
        send_s21(w, 0, 0, false);
        SS_CHECK(w.find_chunk(2, 0) != nullptr && w.find_chunk(2, 0)->sections[4] == nullptr);

        std::vector<ss::ChunkWorld::DirtySnapshot> snaps;
        w.pop_dirty_snapshots(1, snaps, 0, 4, 0);
        SS_CHECK(snaps.size() == 1 && snaps[0].key.cx == 0);
        w.pop_dirty_snapshots(1, snaps, 0, 4, 0);
        SS_CHECK(snaps.size() == 1 && snaps[0].key.cx == 1);
        w.pop_dirty_snapshots(1, snaps, 0, 4, 0);
        SS_CHECK(snaps.size() == 1 && snaps[0].key.cx == 5);

        // Edit priority beats closer non-edited dirty section
        send_s21(w, 0, 0, false);
        send_s21(w, 5, 0, false);
        const uint32_t ver0 = w.edit_version();
        SS_CHECK(w.set_block_state(5 * 16 + 1, 64, 1, 1u << 4));
        SS_CHECK(w.edit_version() > ver0);
        w.pop_dirty_snapshots(1, snaps, 0, 4, 0);
        SS_CHECK(snaps.size() == 1 && snaps[0].key.cx == 5);

        // Breaking last block frees section memory and emits unload notification
        send_s21(w, 6, 0, false);
        w.clear_unloaded_sections();
        SS_CHECK(w.find_chunk(6, 0)->sections[4] != nullptr);
        SS_CHECK(w.set_block_state(6 * 16, 64, 0, 0u));
        SS_CHECK(w.find_chunk(6, 0)->sections[4] == nullptr);
        bool saw_unload = false;
        for (const auto& k : w.take_unloaded_sections()) {
            if (k.cx == 6 && k.sy == 4 && k.cz == 0) saw_unload = true;
        }
        SS_CHECK(saw_unload);
    }

    // 4. Voxel DDA entity occlusion culling & edit_version cache invalidation
    {
        ss::BlockPalette pal;
        pal.init_defaults(true);
        SS_CHECK(pal.occludes_for_state(1u << 4));
        SS_CHECK(!pal.occludes_for_state(20u << 4));  // glass
        SS_CHECK(!pal.occludes_for_state(44u << 4));  // slab

        ss::ChunkWorld w;
        ss::ByteWriter b;
        b.write_i32(0); b.write_i32(0); b.write_bool(true);
        b.write_u16(1u << 4);
        b.write_varint(8192 + 2048 + 2048 + 256);
        std::vector<uint8_t> sec(8192, 0);
        b.write_bytes(sec.data(), sec.size());
        b.buf.resize(b.buf.size() + 2048 + 2048 + 256, 0xFFu);
        SS_CHECK(w.apply_map_chunk(b.buf.data(), b.buf.size()));

        for (int y = 64; y <= 66; ++y) {
            for (int x = 7; x <= 9; ++x) {
                SS_CHECK(w.set_block_state(x, y, 6, 1u << 4));
            }
        }
        ss::Entity ent;
        ent.id = 99;
        ent.kind = ss::Entity::Kind::PLAYER;
        ent.pos_x = ent.prev_x = 8.5;
        ent.pos_y = ent.prev_y = 64.0;
        ent.pos_z = ent.prev_z = 12.5;
        const ss::Vec3 eye{8.5f, 65.6f, 0.5f};
        SS_CHECK(!ss::is_aabb_visible_from_eye(eye, ent.bounding_box_at(1.0), w, pal, 6.0f));
        SS_CHECK(!ss::check_entity_occluded_cached(ent, eye, 1.0, w, pal));
        SS_CHECK(!ss::check_entity_occluded_cached(ent, eye, 1.0, w, pal));  // cache hit

        // Replacing center wall block with Glass invalidates cache & exposes entity
        SS_CHECK(w.set_block_state(8, 65, 6, 20u << 4));
        SS_CHECK(ss::check_entity_occluded_cached(ent, eye, 1.0, w, pal));
        SS_CHECK(w.set_block_state(8, 65, 6, 44u << 4));
        SS_CHECK(ss::check_entity_occluded_cached(ent, eye, 1.0, w, pal));

        // Solid wall restored, entity within close combat radius (< 6.0) stays visible
        SS_CHECK(w.set_block_state(8, 65, 6, 1u << 4));
        SS_CHECK(!ss::check_entity_occluded_cached(ent, eye, 1.0, w, pal));
        ent.pos_z = ent.prev_z = 8.5;
        const ss::Vec3 near_eye{8.5f, 65.6f, 4.5f};
        SS_CHECK(ss::is_aabb_visible_from_eye(near_eye, ent.bounding_box_at(1.0), w, pal, 6.0f));
    }

    // 5. AutoTool hotbar selection & tie preservation
    {
        ss::InventoryState inv;
        auto put = [&](int slot, int16_t id, uint8_t eff = 0) {
            inv.player_slots[static_cast<size_t>(36 + slot)].id = id;
            inv.player_slots[static_cast<size_t>(36 + slot)].count = 1;
            inv.player_slots[static_cast<size_t>(36 + slot)].efficiency_level = eff;
        };
        put(0, 276);      // Diamond sword
        put(1, 278);      // Diamond pickaxe
        put(2, 359);      // Shears
        put(3, 257);      // Iron pickaxe
        put(4, 257, 4);   // Efficiency IV Iron pickaxe
        put(5, 258);      // Iron axe
        put(6, 359);      // Second Shears (tie check)

        SS_CHECK(ss::select_best_hotbar_tool(35, inv, 0, true, false, -1, -1) == 2);  // wool -> shears
        SS_CHECK(ss::select_best_hotbar_tool(49, inv, 0, true, false, -1, -1) == 1);  // obsidian -> diamond pick beats Eff IV iron (divisor 30 vs 100)
        SS_CHECK(ss::select_best_hotbar_tool(1, inv, 0, true, false, -1, -1) == 4);   // stone -> Eff IV iron beats diamond pick
        SS_CHECK(ss::select_best_hotbar_tool(5, inv, 0, true, false, -1, -1) == 5);   // planks -> iron axe
        SS_CHECK(ss::select_best_hotbar_tool(7, inv, 0, true, false, -1, -1) == 0);   // bedrock -> keep current
        SS_CHECK(ss::select_best_hotbar_tool(46, inv, 0, true, false, -1, -1) == 0);  // TNT instant -> keep current
        SS_CHECK(ss::select_best_hotbar_tool(35, inv, 6, true, false, -1, -1) == 6);  // tie with held -> keep 6

        // AutoTool switch-back state transitions
        ss::AutoToolState at;
        SS_CHECK(!at.active());
        inv.selected_hotbar = 0;
        SS_CHECK(at.on_dig_block(35, inv, true, false, -1, -1) == 2);  // wool -> shears
        SS_CHECK(at.active() && at.prev_slot == 0);
        SS_CHECK(at.take_restore_slot() == 0);
        SS_CHECK(!at.active());
        SS_CHECK(at.take_restore_slot() == -1);

        // Chained multi-block mining preserves original slot 0
        inv.selected_hotbar = 0;
        SS_CHECK(at.on_dig_block(35, inv, true, false, -1, -1) == 2);  // wool -> shears
        inv.selected_hotbar = 2;
        SS_CHECK(at.prev_slot == 0);
        SS_CHECK(at.on_dig_block(1, inv, true, false, -1, -1) == 4);   // stone -> Eff IV iron pick
        inv.selected_hotbar = 4;
        SS_CHECK(at.prev_slot == 0);
        SS_CHECK(at.on_dig_block(5, inv, true, false, -1, -1) == 5);   // planks -> iron axe
        inv.selected_hotbar = 5;
        SS_CHECK(at.prev_slot == 0);
        SS_CHECK(at.take_restore_slot() == 0 && !at.active());

        // Sliding onto unbreakable / instant-break returns original slot and clears active
        inv.selected_hotbar = 0;
        SS_CHECK(at.on_dig_block(35, inv, true, false, -1, -1) == 2);
        inv.selected_hotbar = 2;
        SS_CHECK(at.on_dig_block(7, inv, true, false, -1, -1) == 0 && !at.active());
        inv.selected_hotbar = 0;
        SS_CHECK(at.on_dig_block(35, inv, true, false, -1, -1) == 2);
        inv.selected_hotbar = 2;
        SS_CHECK(at.on_dig_block(46, inv, true, false, -1, -1) == 0 && !at.active());

        // Manual override cancels switch-back
        inv.selected_hotbar = 0;
        SS_CHECK(at.on_dig_block(35, inv, true, false, -1, -1) == 2 && at.active());
        at.reset();
        SS_CHECK(!at.active() && at.take_restore_slot() == -1);
    }

    // 6. HUD version counters & ItemStack::label_view()
    {
        ss::HudState hs;
        const uint64_t sb0 = hs.sidebar_version;
        const uint64_t tb0 = hs.tab_version;
        ss::ByteWriter obj;
        obj.write_string("o"); obj.write_i8(0); obj.write_string("Title"); obj.write_string("integer");
        SS_CHECK(hs.handle_packet(0x3B, obj.buf.data(), obj.buf.size(), 1000));
        SS_CHECK(hs.sidebar_version > sb0);
        ss::ByteWriter disp;
        disp.write_i8(1); disp.write_string("o");
        const uint64_t sb1 = hs.sidebar_version;
        SS_CHECK(hs.handle_packet(0x3D, disp.buf.data(), disp.buf.size(), 1000));
        SS_CHECK(hs.sidebar_version > sb1);
        ss::ByteWriter tab_rm;
        tab_rm.write_varint(4); tab_rm.write_varint(0);
        SS_CHECK(hs.handle_packet(0x38, tab_rm.buf.data(), tab_rm.buf.size(), 1000));
        SS_CHECK(hs.tab_version > tb0);

        ss::ItemStack it;
        it.id = 276; it.count = 1;
        SS_CHECK(it.label_view() == it.label());
        it.display_name = "Custom Blade";
        SS_CHECK(it.label_view() == "Custom Blade" && it.label_view() == it.label());
    }

    // 7. Output mode parsing, CLI flags, pack_yaw_cs_snorm, and BenchRecorder latency stats
    {
        ss::OutputModeSpec om;
        SS_CHECK(ss::parse_output_mode("640x480", om) && om.requested && !om.list_only &&
                 om.width == 640 && om.height == 480 && om.refresh_mhz == 0);
        SS_CHECK(ss::parse_output_mode("800x600@75", om) && om.requested && !om.list_only &&
                 om.width == 800 && om.height == 600 && om.refresh_mhz == 75000);
        SS_CHECK(ss::parse_output_mode("1024x768@76.94", om) && om.requested && !om.list_only &&
                 om.width == 1024 && om.height == 768 && om.refresh_mhz == 76940);
        SS_CHECK(ss::parse_output_mode("list", om) && om.requested && om.list_only);
        SS_CHECK(!ss::parse_output_mode("", om));
        SS_CHECK(!ss::parse_output_mode("100x100", om));
        SS_CHECK(!ss::parse_output_mode("abc", om));
        SS_CHECK(!ss::parse_output_mode("640x480@0", om));

        ss::Config c;
        const char* argv1[] = {"ss", "--output-mode=640x480", "--no-vsync-pace"};
        SS_CHECK(ss::parse_cli(3, const_cast<char**>(argv1), c) == ss::CliParseStatus::Ok);
        SS_CHECK(c.output_mode.requested && c.output_mode.width == 640 && c.output_mode.height == 480);
        SS_CHECK(!c.vsync_pace);
        const char* argv2[] = {"ss", "--vsync-pace"};
        SS_CHECK(ss::parse_cli(2, const_cast<char**>(argv2), c) == ss::CliParseStatus::Ok);
        SS_CHECK(c.vsync_pace);

        auto unpack_snorm = [](uint32_t p, float& oc, float& os) {
            const int16_t ic = static_cast<int16_t>(p & 0xFFFFu);
            const int16_t is = static_cast<int16_t>((p >> 16u) & 0xFFFFu);
            oc = std::clamp(static_cast<float>(ic) / 32767.0f, -1.0f, 1.0f);
            os = std::clamp(static_cast<float>(is) / 32767.0f, -1.0f, 1.0f);
        };
        float uc = 0.0f, us = 0.0f;
        unpack_snorm(ss::pack_yaw_cs_snorm(0.0f), uc, us);
        SS_CHECK(uc == 1.0f && us == 0.0f);
        constexpr float kPi = 3.14159265358979323846f;
        for (float ang : {kPi * 0.25f, kPi * 0.5f, -kPi / 3.0f, kPi}) {
            unpack_snorm(ss::pack_yaw_cs_snorm(ang), uc, us);
            SS_CHECK(std::fabs(uc - std::cos(ang)) < 1e-4f);
            SS_CHECK(std::fabs(us - std::sin(ang)) < 1e-4f);
        }

        ss::BenchRecorder br;
        br.record(10000000ULL, 100000ULL, 500000ULL, 400000ULL, 10u, 1000000ULL);
        br.record(10000000ULL, 100000ULL, 500000ULL, 400000ULL, 10u, 2000000ULL);
        br.record(10000000ULL, 100000ULL, 500000ULL, 400000ULL, 10u, 6000000ULL);
        const ss::BenchStats st = br.finalize(0.03, 50.0, 40.0, 1u, 100u, 1.0);
        SS_CHECK(std::fabs(st.avg_lat_ms - 3.0) < 1e-6);
        SS_CHECK(std::fabs(st.lat_p50_ms - 2.0) < 1e-6);
    }

    std::printf("[PASS] test_optimizations_and_autotool\n");
}

void test_sky_tiles() {
    uint32_t seed = 12345u;
    auto rnd = [&](float lo, float hi) {
        seed = seed * 1664525u + 1013904223u;
        return lo + (hi - lo) * (static_cast<float>(seed >> 8) / 16777216.0f);
    };
    auto tile_set = [](const ss::TileMask& m, uint32_t x, uint32_t y) { return ((m.row[y] >> x) & 1u) != 0u; };

    // Every on-screen point of a marked box must land in a marked tile, including near-plane straddlers
    const uint32_t sizes[4][2] = {{1024, 768}, {1366, 768}, {1920, 1080}, {640, 480}};
    uint32_t points_on_screen = 0;
    for (int iter = 0; iter < 4000; ++iter) {
        const uint32_t w = sizes[iter % 4][0];
        const uint32_t h = sizes[iter % 4][1];
        ss::SkyTiles sky;
        sky.configure(w, h);
        SS_CHECK(sky.cols() <= 64u && sky.rows() <= 64u);
        SS_CHECK(sky.cols() * sky.tile_w() >= w && sky.rows() * sky.tile_h() >= h);
        const ss::Vec3 eye{rnd(-20, 20), rnd(60, 80), rnd(-20, 20)};
        const ss::Mat4 vp = ss::mat4_mul(
            ss::mat4_perspective_reversed_z(1.55f, static_cast<float>(w) / static_cast<float>(h), 0.05f, 2048.0f),
            ss::mat4_look_mc(eye, rnd(-180, 180), rnd(-90, 90)));
        const float ex = rnd(0.0f, 8.0f), ey = rnd(0.0f, 8.0f), ez = rnd(0.0f, 8.0f);
        const float spread = (iter & 1) ? 10.0f : 90.0f;
        const float cx = eye.x + rnd(-spread, spread), cy = eye.y + rnd(-spread, spread), cz = eye.z + rnd(-spread, spread);
        sky.begin_frame(vp);
        sky.mark_box(cx, cy, cz, ex, ey, ez);
        for (int k = 0; k < 64; ++k) {
            const float x = cx + rnd(-ex, ex), y = cy + rnd(-ey, ey), z = cz + rnd(-ez, ez);
            const float cw = vp.m[3] * x + vp.m[7] * y + vp.m[11] * z + vp.m[15];
            if (cw < 0.05f) continue;
            const float nx = (vp.m[0] * x + vp.m[4] * y + vp.m[8] * z + vp.m[12]) / cw;
            const float ny = (vp.m[1] * x + vp.m[5] * y + vp.m[9] * z + vp.m[13]) / cw;
            if (nx <= -1.0f || nx >= 1.0f || ny <= -1.0f || ny >= 1.0f) continue;
            const uint32_t tx = static_cast<uint32_t>((nx * 0.5f + 0.5f) * static_cast<float>(w)) / sky.tile_w();
            const uint32_t ty = static_cast<uint32_t>((ny * 0.5f + 0.5f) * static_cast<float>(h)) / sky.tile_h();
            SS_CHECK(tile_set(sky.touched(), std::min(tx, sky.cols() - 1u), std::min(ty, sky.rows() - 1u)));
            ++points_on_screen;
        }
    }
    SS_CHECK(points_on_screen > 10000u);

    // A flat slab seen at an angle marks its outline, not its bounding rect
    {
        ss::SkyTiles t;
        t.configure(1024, 768);
        const ss::Mat4 vp = ss::mat4_mul(ss::mat4_perspective_reversed_z(1.55f, 4.0f / 3.0f, 0.05f, 2048.0f),
                                         ss::mat4_look_mc({0.0f, 80.0f, 0.0f}, 45.0f, 60.0f));
        t.begin_frame(vp);
        t.mark_box(-8.0f, 64.0f, 8.0f, 8.0f, 0.0f, 8.0f);
        uint32_t tiles = 0, rows = 0;
        uint64_t cols = 0;
        for (uint64_t r : t.touched().row) {
            tiles += static_cast<uint32_t>(std::popcount(r));
            rows += (r != 0u) ? 1u : 0u;
            cols |= r;
        }
        const uint32_t rect = rows * static_cast<uint32_t>(std::popcount(cols));
        SS_CHECK(tiles > 100u && tiles * 10u < rect * 7u);
    }

    ss::SkyTiles sky;
    sky.configure(1024, 768);
    SS_CHECK(sky.cols() == 64u && sky.rows() == 48u && sky.tile_w() == 16u && sky.tile_h() == 16u);

    // Rects tile the mask exactly once
    std::vector<ss::TileRect> rects(ss::SkyTiles::kMaxRects);
    for (int iter = 0; iter < 200; ++iter) {
        ss::TileMask m{};
        for (uint32_t y = 0; y < sky.rows(); ++y) {
            m.row[y] = (iter == 0) ? ~0ULL : (iter == 1) ? 0x5555555555555555ULL
                     : (iter % 3 == 0 && y > 0) ? m.row[y - 1] : (static_cast<uint64_t>(rnd(0, 1) * 4294967040.0f) << 32) ^ static_cast<uint64_t>(rnd(0, 1) * 4294967040.0f);
        }
        const uint32_t n = sky.build_rects(m, rects.data());
        SS_CHECK(n <= ss::SkyTiles::kMaxRects);
        if (iter == 0) SS_CHECK(n == 1u);
        ss::TileMask back{};
        for (uint32_t i = 0; i < n; ++i) {
            for (uint32_t y = rects[i].y0; y < rects[i].y1; ++y) {
                for (uint32_t x = rects[i].x0; x < rects[i].x1; ++x) {
                    SS_CHECK(!tile_set(back, x, y));
                    back.row[y] |= 1ULL << x;
                }
            }
        }
        SS_CHECK(back == m);
    }

    // HUD rects use a top-left origin; off-screen rects mark nothing
    sky.begin_frame();
    sky.mark_rect_top_left(2.0f, 2.0f, 10.0f, 10.0f);
    SS_CHECK(sky.touched().row[47] == 1u && sky.touched().row[0] == 0u);
    sky.begin_frame();
    sky.mark_rect_top_left(-50.0f, -50.0f, -10.0f, -10.0f);
    sky.mark_rect_top_left(2000.0f, 10.0f, 2100.0f, 20.0f);
    SS_CHECK(sky.touched() == ss::TileMask{});

    // Buffer age lookup: age N is the frame swapped N frames ago; unknown contents are refused
    ss::SkyTiles hist;
    hist.configure(1024, 768);
    ss::TileMask out{};
    SS_CHECK(!hist.stale_tiles(1, out));
    for (uint32_t f = 0; f < 12; ++f) {
        hist.begin_frame();
        hist.mark_rect_top_left(static_cast<float>(f) * 16.0f + 8.0f, 8.0f, static_cast<float>(f) * 16.0f + 9.0f, 9.0f);
        hist.end_frame();
    }
    SS_CHECK(!hist.stale_tiles(0, out) && !hist.stale_tiles(9, out));
    SS_CHECK(hist.stale_tiles(1, out) && out.row[47] == (1u << 11));
    SS_CHECK(hist.stale_tiles(3, out) && out.row[47] == (1u << 9));
    hist.end_untracked_frame();
    SS_CHECK(!hist.stale_tiles(1, out));
    SS_CHECK(hist.stale_tiles(2, out) && out.row[47] == (1u << 11));
    hist.configure(800, 600);
    SS_CHECK(!hist.stale_tiles(2, out));

    ss::Config cfg;
    const char* argv[] = {"slippersteve", "--no-sky-reuse", "--verify-sky"};
    SS_CHECK(cfg.sky_reuse && !cfg.verify_sky);
    SS_CHECK(ss::parse_cli(3, const_cast<char**>(argv), cfg) == ss::CliParseStatus::Ok);
    SS_CHECK(!cfg.sky_reuse && cfg.verify_sky);
}

// Compositor model: a commit is latched at once when no flip is pending, else at the next refresh. A latched
// frame is shown at the first refresh at least `cost` after the latch. A probe adds a repaint after that.
void test_vblank_pacer() {
    constexpr int64_t kPeriod = 12'997'000;       // what the output reports
    constexpr int64_t kRealPeriod = 13'040'000;   // what it does (LG W1943 over HDMI)
    auto simulate = [&](int64_t cost, int64_t stall_every, double& mean_ms, int& late,
                        std::initializer_list<int64_t> probe_delays = {}, int warm = 1000) {
        size_t probes = 0;
        ss::VblankPacer p(kPeriod);
        SS_CHECK(!p.locked());
        const int64_t t0 = 5'000'000'000;
        auto vblank_after = [&](int64_t t) { return t0 + ((t - t0) / kRealPeriod + 1) * kRealPeriod; };
        int64_t now = t0 + 4'000'000;
        int64_t busy_until = 0;
        double sum = 0.0;
        late = 0;
        constexpr int kFrames = 6000;
        for (int i = 0; i < kFrames; ++i) {
            const int64_t submit = now;
            const int64_t latch = (busy_until > submit) ? busy_until + 60'000 : submit + 200'000;
            const int64_t shown = vblank_after(latch + cost);
            busy_until = shown;
            p.on_submit(submit);
            const int64_t latch_cb = latch + 50'000 + (i * 7919) % 90'000;
            int64_t probe_cb = INT64_MAX;
            bool latched = false;
            for (;;) {
                const int64_t target = p.locked() ? p.next_submit(now) : submit + 40'000'000;
                const int64_t next_ev = latched ? probe_cb : latch_cb;
                if (next_ev >= target) {
                    SS_CHECK(target >= now && target - now <= 3 * kPeriod + 40'000'000);
                    now = target;
                    break;
                }
                now = std::max(now, next_ev);
                if (!latched) {
                    latched = true;
                    p.on_latch(now);
                    if (p.wants_probe(now)) {
                        probe_cb = shown + 80'000 + (i * 104729) % 200'000;
                        if (probes < probe_delays.size()) probe_cb += probe_delays.begin()[probes];
                        ++probes;
                        p.on_probe_sent(now);
                        busy_until = shown + kRealPeriod;
                    }
                } else {
                    probe_cb = INT64_MAX;
                    p.on_vblank(now);
                }
            }
            if (stall_every > 0 && i % stall_every == stall_every - 1) now += 9'000'000;  // hitch
            if (i >= warm) {
                sum += static_cast<double>(shown - submit) * 1e-6;
                late += (shown - submit > 9'000'000) ? 1 : 0;
            }
        }
        mean_ms = sum / (kFrames - warm);
        SS_CHECK(std::abs(p.period_ns() - kRealPeriod) < 2'000);
        return p.margin_ns();
    };
    double ms = 0.0;
    int n = 0;
    // Fast frames: on screen a few ms after submission, with only rare probe or adaptation misses
    int64_t margin = simulate(900'000, 0, ms, n);
    SS_CHECK(ms < 2.8 && margin <= 2'600'000 && n < 50);
    // Slow frames: the margin grows until they make their refresh
    margin = simulate(4'000'000, 0, ms, n);
    SS_CHECK(margin >= 3'500'000 && ms < 5.3 && n < 100);
    // Probe answers held up by other work must not leave the timing wrong for long
    const std::initializer_list<int64_t> delays[] = {
        {0, 5'000'000}, {0, 0, 5'000'000}, {0, 0, 0, 6'000'000}, {3'000'000, 0, 4'000'000},
        {0, 2'000'000, 2'000'000}, {6'000'000, 6'000'000, 6'000'000}, {0, 0, 0, 0, 8'000'000}};
    for (const auto& d : delays) {
        simulate(900'000, 0, ms, n, d, 60);
        SS_CHECK(ms < 3.2 && n < 300);
    }
    // Hitches must not leave frames queued behind each other for good
    simulate(900'000, 50, ms, n);
    SS_CHECK(ms < 5.0 && n < 250);
}

// One empty chunk at (0, 0) whose section y=48..63 has a stone floor at y=63
void load_flat_chunk(ss::ChunkWorld& w) {
    ss::ByteWriter b;
    b.write_i32(0);
    b.write_i32(0);
    b.write_bool(true);
    b.write_u16(1u << 3);
    b.write_varint(8192 + 2048 + 2048 + 256);
    std::vector<uint8_t> sec(8192, 0);
    for (size_t i = 0; i < 256u; ++i) sec[(15u * 256u + i) * 2u] = 1u << 4;
    b.write_bytes(sec.data(), sec.size());
    b.buf.resize(b.buf.size() + 2048 + 2048 + 256, 0xFFu);
    SS_CHECK(w.apply_map_chunk(b.buf.data(), b.buf.size()));
}

void test_ladders_and_shapes() {
    auto st = [](int id, int meta = 0) { return static_cast<uint16_t>((id << 4) | meta); };
    constexpr double kMaxZ = 8.875 - 0.3;  // ladder plate front minus half a player

    // Climbing: wall at z=9 from y=64..69, ladders on its north face (meta 2)
    for (const int climbable : {65, 106}) {
        ss::ChunkWorld w;
        load_flat_chunk(w);
        for (int y = 64; y < 70; ++y) {
            SS_CHECK(w.set_block_state(8, y, 9, st(1)));
            SS_CHECK(w.set_block_state(8, y, 8, climbable == 65 ? st(65, 2) : st(106, 1)));
        }
        const double stop_z = (climbable == 65) ? kMaxZ : 8.7;  // vines are not solid, the wall behind is
        ss::PlayerPhysics p;
        p.reset_spawn(8.5, 64.0, 7.5, 0.0f, 0.0f);
        p.on_ground = true;
        ss::PlayerInput in{};
        in.forward = true;
        for (int t = 0; t < 20; ++t) p.tick(in, w);
        SS_CHECK(std::abs(p.pos_z - stop_z) < 1e-9);
        SS_CHECK(p.pos_y > 64.5);
        // Steady vanilla climb speed: (0.2 - 0.08) * 0.98
        const double y0 = p.pos_y;
        for (int t = 0; t < 10; ++t) p.tick(in, w);
        SS_CHECK(std::abs((p.pos_y - y0) / 10.0 - 0.1176) < 1e-4);

        // Sneaking holds still, letting go slides down at no more than 0.15 per tick
        in = ss::PlayerInput{};
        in.sneak = true;
        for (int t = 0; t < 3; ++t) p.tick(in, w);
        const double held = p.pos_y;
        for (int t = 0; t < 10; ++t) p.tick(in, w);
        SS_CHECK(std::abs(p.pos_y - held) < 1e-9);
        in.sneak = false;
        for (int t = 0; t < 8; ++t) {
            const double before = p.pos_y;
            p.tick(in, w);
            SS_CHECK(before - p.pos_y <= 0.15 + 1e-9);
        }
        SS_CHECK(p.pos_y < held - 0.5);

        // All the way up and onto the wall
        in.forward = true;
        for (int t = 0; t < 120 && !(p.on_ground && p.pos_y >= 70.0); ++t) p.tick(in, w);
        SS_CHECK(p.pos_y >= 70.0 && p.on_ground);
    }

    // Only the block at the feet counts: a ladder at head height does not stop a fall
    {
        ss::ChunkWorld w;
        load_flat_chunk(w);
        SS_CHECK(w.set_block_state(8, 70, 8, st(65, 2)));
        ss::PlayerPhysics p;
        p.reset_spawn(8.5, 69.0, 8.3, 0.0f, 0.0f);
        p.motion_y = -0.5;
        p.tick(ss::PlayerInput{}, w);
        SS_CHECK(p.pos_y < 68.6);
    }

    // Solid shapes
    ss::ChunkWorld w;
    load_flat_chunk(w);
    ss::SmallBoxList b;
    auto boxes_of = [&](int id, int meta) {
        SS_CHECK(w.set_block_state(5, 64, 5, st(id, meta)));
        ss::get_block_collision_boxes_fast(5, 64, 5, st(id, meta), &w, b);
        return b.count;
    };
    SS_CHECK(boxes_of(60, 7) == 1 && b.data[0].max_y == 65.0);     // farmland is a full cube to walk on
    SS_CHECK(boxes_of(154, 0) == 5);                                // hopper has walls
    SS_CHECK(boxes_of(140, 0) == 1 && b.data[0].max_y == 64.375);   // flower pot
    SS_CHECK(boxes_of(144, 3) == 1 && b.data[0].max_z == 5.5);      // skull on a wall
    SS_CHECK(boxes_of(34, 1) == 2);                                 // piston head and arm
    SS_CHECK(boxes_of(77, 1) == 0 && boxes_of(68, 2) == 0 && boxes_of(106, 1) == 0);

    // Fences join cubes, gates and their own kind, not chests, glass, ladders or the other fence material
    auto fence_width = [&](int neighbor) {
        SS_CHECK(w.set_block_state(6, 64, 5, neighbor < 0 ? uint16_t{0} : st(neighbor)));
        boxes_of(85, 0);
        return b.data[b.count - 1u].max_x;
    };
    for (const int joins : {1, 5, 85, 107, 188, 52, 165}) SS_CHECK(fence_width(joins) == 6.0);
    for (const int apart : {-1, 20, 54, 65, 44, 53, 86, 113, 139, 166, 18}) SS_CHECK(fence_width(apart) == 5.625);
    // Wall between two walls is one 1.5 tall box
    SS_CHECK(w.set_block_state(6, 64, 5, st(139)) && w.set_block_state(4, 64, 5, st(139)));
    SS_CHECK(boxes_of(139, 0) == 1 && b.data[0].min_x == 5.0 && b.data[0].max_x == 6.0 &&
             b.data[0].min_z == 5.3125 && b.data[0].max_y == 65.5);
    // Pane with one neighbor reaches exactly to the middle
    SS_CHECK(w.set_block_state(4, 64, 5, 0));
    SS_CHECK(w.set_block_state(6, 64, 5, st(1)));
    SS_CHECK(boxes_of(102, 0) == 1 && b.data[0].min_x == 5.5 && b.data[0].max_x == 6.0);
    // Stairs: straight, outer corner (step shrinks to a quarter), inner corner (extra quarter)
    SS_CHECK(w.set_block_state(6, 64, 5, 0));
    SS_CHECK(boxes_of(53, 0) == 2 && b.data[1].min_x == 5.5 && b.data[1].max_z == 6.0);
    SS_CHECK(w.set_block_state(6, 64, 5, st(53, 3)));  // north-facing stair ahead of an east-facing one
    SS_CHECK(boxes_of(53, 0) == 2 && b.data[1].min_x == 5.5 && b.data[1].max_z == 5.5);
    SS_CHECK(w.set_block_state(6, 64, 5, 0) && w.set_block_state(4, 64, 5, st(53, 3)));
    SS_CHECK(boxes_of(53, 0) == 3 && b.data[2].max_x == 5.5 && b.data[2].max_z == 5.5);
}

void test_reach() {
    auto st = [](int id, int meta = 0) { return static_cast<uint16_t>((id << 4) | meta); };
    ss::ChunkWorld w;
    load_flat_chunk(w);

    // Every targetable block has a selection shape the ray through its center line can hit, inside its own cell
    for (int id = 1; id < 198; ++id) {
        const bool never = (id >= 8 && id <= 11) || id == 36 || id == 51;
        for (int meta = 0; meta < 16; ++meta) {
            SS_CHECK(w.set_block_state(5, 65, 5, st(id, meta)));
            ss::SmallBoxList b;
            ss::get_block_selection_boxes(5, 65, 5, st(id, meta), &w, b);
            if (never) {
                SS_CHECK(b.empty());
                continue;
            }
            if (id == 106 && meta == 0) continue;  // vine attached to nothing
            if (id == 92 && meta > 6) continue;    // cakes have six bites
            SS_CHECK(!b.empty());
            for (const ss::AABB& box : b) {
                SS_CHECK(box.min_x >= 5.0 && box.max_x <= 6.0 && box.min_y >= 65.0 && box.max_y <= 66.0 &&
                         box.min_z >= 5.0 && box.max_z <= 6.0);
                SS_CHECK(box.min_x < box.max_x && box.min_y < box.max_y && box.min_z < box.max_z);
                // Aim straight down at the middle of each box
                const double cx = (box.min_x + box.max_x) * 0.5, cz = (box.min_z + box.max_z) * 0.5;
                ss::RaycastResult r{};
                SS_CHECK(ss::raycast_world_block_d(cx, 68.0, cz, 0.0, -1.0, 0.0, 4.5, w, r));
                SS_CHECK(r.bx == 5 && r.by == 65 && r.bz == 5 && r.face == 1);
            }
        }
    }
    SS_CHECK(w.set_block_state(5, 65, 5, 0));

    // Button on a wall: hit when aimed at, and the wall beside it otherwise
    SS_CHECK(w.set_block_state(5, 65, 6, st(1)) && w.set_block_state(5, 65, 5, st(77, 4)));
    ss::RaycastResult r{};
    SS_CHECK(ss::raycast_world_block_d(5.5, 65.5, 2.0, 0.0, 0.0, 1.0, 4.5, w, r) && r.bz == 5 && r.face == 2);
    SS_CHECK(ss::raycast_world_block_d(5.1, 65.5, 2.0, 0.0, 0.0, 1.0, 4.5, w, r) && r.bz == 6);
    // From inside a shape the ray hits its far side
    SS_CHECK(w.set_block_state(5, 65, 5, st(30)));
    SS_CHECK(ss::raycast_world_block_d(5.5, 65.5, 5.25, 0.0, 0.0, 1.0, 4.5, w, r));
    SS_CHECK(r.bz == 5 && r.face == 3 && std::abs(r.dist - 0.75) < 1e-9);
    // 4.5 block reach is inclusive to the last bit and not beyond
    SS_CHECK(w.set_block_state(5, 65, 5, 0));
    SS_CHECK(ss::raycast_world_block_d(5.5, 65.5, 1.501, 0.0, 0.0, 1.0, 4.5, w, r) && r.bz == 6);
    SS_CHECK(!ss::raycast_world_block_d(5.5, 65.5, 1.499, 0.0, 0.0, 1.0, 4.5, w, r));

    // A miss blocks clicks only while the button stays down
    ss::CombatTracker ct;
    ct.on_miss(false);
    ct.end_tick(true);
    SS_CHECK(!ct.can_left_click(false));
    ct.end_tick(false);
    SS_CHECK(ct.can_left_click(false));

    // Objects: what can be targeted, with vanilla sizes
    ss::ChunkWorld air;
    ss::EntityManager mgr;
    auto spawn_object = [&](int32_t eid, int8_t type, double z, int32_t data = 0) {
        ss::ByteWriter o;
        o.write_varint(eid);
        o.write_i8(type);
        o.write_i32(16);
        o.write_i32(64 * 32);
        o.write_i32(static_cast<int32_t>(z * 32.0));
        o.write_i8(0);
        o.write_i8(0);
        o.write_i32(data);
        if (data != 0) { o.write_i16(0); o.write_i16(0); o.write_i16(0); }
        SS_CHECK(mgr.handle_packet(0x0E, o.buf.data(), o.buf.size()));
    };
    auto look = [&](double eye_y, double reach_e = 3.0) {
        return ss::raycast_combat_d(0.5, eye_y, 0.0, 0.0f, 0.0f, reach_e > 3.0 ? 5.0 : 4.5, reach_e, 1, air, mgr);
    };
    for (const int8_t type : {int8_t{1}, int8_t{10}, int8_t{50}, int8_t{51}, int8_t{63}, int8_t{70}}) {
        mgr.clear();
        spawn_object(7, type, 2.5);
        SS_CHECK(look(64.3).entity_id == 7);
    }
    for (const int8_t type : {int8_t{2}, int8_t{60}, int8_t{61}, int8_t{64}, int8_t{65}, int8_t{66}}) {
        mgr.clear();
        spawn_object(7, type, 2.0);
        SS_CHECK(look(64.1).kind == ss::RaycastResult::Kind::MISS);
    }
    // Item frame in block z=2 hanging on the south wall, facing north: plate at z=2.9375..3.0
    mgr.clear();
    spawn_object(8, 71, 2.0, 2);
    const ss::AABB fb = mgr.find(8)->bounding_box();
    SS_CHECK(std::abs(fb.min_z - 2.9375) < 1e-6 && std::abs(fb.max_z - 3.0) < 1e-6);
    SS_CHECK(std::abs(fb.min_y - 64.125) < 1e-6 && std::abs(fb.max_x - 0.875) < 1e-6);
    SS_CHECK(look(64.5).entity_id == 8 && look(64.05).kind == ss::RaycastResult::Kind::MISS);

    // Entity reach: 3.0 in survival, 6.0 in creative
    mgr.clear();
    ss::ByteWriter sp;
    sp.write_varint(9);
    for (int i = 0; i < 16; ++i) sp.write_u8(9);
    sp.write_i32(16); sp.write_i32(64 * 32); sp.write_i32(5 * 32);
    sp.write_i8(0); sp.write_i8(0); sp.write_i16(-1); sp.write_u8(0x7F);
    SS_CHECK(mgr.handle_packet(0x0C, sp.buf.data(), sp.buf.size()));
    SS_CHECK(look(65.0).kind == ss::RaycastResult::Kind::MISS);
    SS_CHECK(look(65.0, 6.0).entity_id == 9);
}

}  // namespace

int main() {
    test_packed_quad();
    test_greedy_mesher();
    test_frustum();
    test_config_and_bench();
    test_protocol47_codec_and_framer();
    test_png_and_palette();
    test_chunk_world_mesher_and_pool();
    test_physics_and_collisions();
    test_inventory_and_servers_dat();
    test_entities_and_combat();
    test_hud_state_and_audio();
    test_optimizations_and_autotool();
    test_sky_tiles();
    test_vblank_pacer();
    test_ladders_and_shapes();
    test_reach();
    std::printf("All SlipperSteve M1-M7 tests passed.\n");
    return 0;
}

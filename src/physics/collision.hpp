#pragma once

#include <cstdint>
#include <vector>

namespace ss {

class ChunkWorld;

struct AABB {
    double min_x = 0.0;
    double min_y = 0.0;
    double min_z = 0.0;
    double max_x = 0.0;
    double max_y = 0.0;
    double max_z = 0.0;

    AABB offset(double dx, double dy, double dz) const {
        return {min_x + dx, min_y + dy, min_z + dz, max_x + dx, max_y + dy, max_z + dz};
    }

    AABB expand(double x, double y, double z) const {
        return {min_x - x, min_y - y, min_z - z, max_x + x, max_y + y, max_z + z};
    }

    AABB contract(double x, double y, double z) const {
        return {min_x + x, min_y + y, min_z + z, max_x - x, max_y - y, max_z - z};
    }

    AABB add_coord(double x, double y, double z) const {
        AABB r = *this;
        if (x < 0.0) r.min_x += x; else if (x > 0.0) r.max_x += x;
        if (y < 0.0) r.min_y += y; else if (y > 0.0) r.max_y += y;
        if (z < 0.0) r.min_z += z; else if (z > 0.0) r.max_z += z;
        return r;
    }

    bool intersects(const AABB& o) const {
        return o.max_x > min_x && o.min_x < max_x &&
               o.max_y > min_y && o.min_y < max_y &&
               o.max_z > min_z && o.min_z < max_z;
    }

    double calculate_x_offset(const AABB& other, double offset_x) const {
        if (other.max_y > min_y && other.min_y < max_y &&
            other.max_z > min_z && other.min_z < max_z) {
            if (offset_x > 0.0 && other.max_x <= min_x) {
                const double d = min_x - other.max_x;
                if (d < offset_x) offset_x = d;
            } else if (offset_x < 0.0 && other.min_x >= max_x) {
                const double d = max_x - other.min_x;
                if (d > offset_x) offset_x = d;
            }
        }
        return offset_x;
    }

    double calculate_y_offset(const AABB& other, double offset_y) const {
        if (other.max_x > min_x && other.min_x < max_x &&
            other.max_z > min_z && other.min_z < max_z) {
            if (offset_y > 0.0 && other.max_y <= min_y) {
                const double d = min_y - other.max_y;
                if (d < offset_y) offset_y = d;
            } else if (offset_y < 0.0 && other.min_y >= max_y) {
                const double d = max_y - other.min_y;
                if (d > offset_y) offset_y = d;
            }
        }
        return offset_y;
    }

    double calculate_z_offset(const AABB& other, double offset_z) const {
        if (other.max_x > min_x && other.min_x < max_x &&
            other.max_y > min_y && other.min_y < max_y) {
            if (offset_z > 0.0 && other.max_z <= min_z) {
                const double d = min_z - other.max_z;
                if (d < offset_z) offset_z = d;
            } else if (offset_z < 0.0 && other.min_z >= max_z) {
                const double d = max_z - other.min_z;
                if (d > offset_z) offset_z = d;
            }
        }
        return offset_z;
    }
};

struct SmallBoxList {
    AABB data[8]{};
    uint8_t count = 0;

    void clear() { count = 0; }
    void push_back(const AABB& b) {
        if (count < 8u) data[count++] = b;
    }
    bool empty() const { return count == 0u; }
    const AABB* begin() const { return data; }
    const AABB* end() const { return data + count; }
};

float block_slipperiness(uint16_t state);
bool is_block_liquid(uint16_t state);
bool is_block_ladder(uint16_t state);
bool block_affects_movement(uint16_t state);

void get_block_collision_boxes_fast(
    int wx, int wy, int wz,
    uint16_t state,
    const ChunkWorld* world,
    SmallBoxList& out);

/// Shapes the crosshair can target (Block.collisionRayTrace), which often differ from the solid shape.
void get_block_selection_boxes(
    int wx, int wy, int wz,
    uint16_t state,
    const ChunkWorld* world,
    SmallBoxList& out);

void get_block_collision_boxes(
    int wx, int wy, int wz,
    uint16_t state,
    const ChunkWorld* world,
    std::vector<AABB>& out);

void collect_colliding_boxes(
    const ChunkWorld& world,
    const AABB& query,
    std::vector<AABB>& out);

}  // namespace ss

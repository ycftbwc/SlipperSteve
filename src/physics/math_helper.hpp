#pragma once

#include <array>
#include <cmath>
#include <cstdint>

namespace ss {

namespace detail {

inline const std::array<float, 65536>& sin_table() {
    static const std::array<float, 65536> kSinTable = []() {
        std::array<float, 65536> t{};
        constexpr double kTwoPi = 3.14159265358979323846 * 2.0;
        for (int i = 0; i < 65536; ++i) {
            t[static_cast<size_t>(i)] = static_cast<float>(std::sin(static_cast<double>(i) * kTwoPi / 65536.0));
        }
        return t;
    }();
    return kSinTable;
}

}  // namespace detail

inline float mc_sin(float value) {
    return detail::sin_table()[static_cast<size_t>(static_cast<int32_t>(value * 10430.378f) & 65535)];
}

inline float mc_cos(float value) {
    return detail::sin_table()[static_cast<size_t>(static_cast<int32_t>(value * 10430.378f + 16384.0f) & 65535)];
}

inline int32_t mc_floor_double(double value) {
    const int32_t i = static_cast<int32_t>(value);
    return value < static_cast<double>(i) ? (i - 1) : i;
}

inline int32_t mc_floor_float(float value) {
    const int32_t i = static_cast<int32_t>(value);
    return value < static_cast<float>(i) ? (i - 1) : i;
}

inline float mc_wrap_angle_180_float(float value) {
    value = std::fmod(value, 360.0f);
    if (value >= 180.0f) value -= 360.0f;
    if (value < -180.0f) value += 360.0f;
    return value;
}

}  // namespace ss

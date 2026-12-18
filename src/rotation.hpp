#pragma once

#include <array>
#include <cmath>

// Invert animationMatrix's Z * Y * X rotation for three unit basis columns.
// At a vertical X axis only the combined X/Z rotation is observable.
inline std::array<float,3> rotationDegrees(const std::array<float,3>& x,
                                           const std::array<float,3>& y,
                                           const std::array<float,3>& z) {
    constexpr float verticalTolerance = 1.e-5f;
    constexpr float degreesPerRadian = 57.2957795f;
    const float horizontal = std::hypot(x[0],x[1]);
    const bool vertical = horizontal <= verticalTolerance;
    return {degreesPerRadian * (vertical ? std::atan2(-z[1],y[1]) : std::atan2(y[2],z[2])),
            degreesPerRadian * std::atan2(-x[2],horizontal),
            vertical ? 0.f : degreesPerRadian * std::atan2(x[1],x[0])};
}

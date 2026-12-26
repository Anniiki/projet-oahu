#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace tdur::render {

// SetGammaRamp of D3D9 only acts in exclusive full screen, where the display
// applies the ramp to the image. Both renderers present in a window: they
// apply it themselves, in their last draw. The game's brightness setting is
// the only user, with one power curve for the three channels.
//
// The exponent of that curve, 1 for a neutral ramp. Nothing when a channel is
// not such a curve: the caller then keeps the image as it is, and says so.
[[nodiscard]] inline std::optional<float>
gamma_ramp_exponent(std::span<const std::uint16_t, 256> red,
                    std::span<const std::uint16_t, 256> green,
                    std::span<const std::uint16_t, 256> blue) {
    constexpr double kFull = 65535.0;
    constexpr double kTolerance = 257.0; // one step of an 8-bit channel
    const double middle = green[128] / kFull;
    if (middle <= 0.0 || middle >= 1.0)
        return std::nullopt;
    double exponent = std::log(middle) / std::log(128.0 / 255.0);
    if (std::abs(exponent - 1.0) < 0.01)
        exponent = 1.0;
    if (exponent < 0.2 || exponent > 5.0)
        return std::nullopt;
    for (std::size_t i = 0; i < 256; ++i) {
        const double wanted =
            kFull * std::pow(static_cast<double>(i) / 255.0, exponent);
        for (const std::uint16_t value : {red[i], green[i], blue[i]})
            if (std::abs(value - wanted) > kTolerance)
                return std::nullopt;
    }
    return static_cast<float>(exponent);
}

} // namespace tdur::render

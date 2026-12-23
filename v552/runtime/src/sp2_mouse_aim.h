#pragma once
#include <algorithm>
#include <cmath>
#include <nx/runtime.h>

#ifdef _WIN32
namespace nx::plat {
bool take_direct_mouse_aim(double& yaw_radians, double& pitch_degrees);
}
#endif

namespace nx::sp2 {

inline void apply_direct_mouse_aim(CPU& cpu) {
#ifdef _WIN32
    // The local player's normal camera update keeps a horizontal look vector
    // and a separate pitch angle in degrees. Apply counts after stick input
    // so the game keeps its camera collision, reset and transition logic.
    const uint64_t camera = cpu.x[19];
    if (ld<uint32_t>(camera + 0x30) != 0) return;
    double yaw, pitch;
    if (!plat::take_direct_mouse_aim(yaw, pitch)) return;
    if (yaw != 0) {
        const double sine = std::sin(yaw);
        const double cosine = std::cos(yaw);
        const float x = ld<float>(camera + 0x25c);
        const float z = ld<float>(camera + 0x264);
        st<float>(camera + 0x25c, float(x * cosine + z * sine));
        st<float>(camera + 0x264, float(z * cosine - x * sine));
    }
    if (pitch != 0) {
        const float current = ld<float>(camera + 0x10c);
        st<float>(camera + 0x10c, float(std::clamp(current + pitch, -90.0, 90.0)));
    }
#endif
}

} // namespace nx::sp2

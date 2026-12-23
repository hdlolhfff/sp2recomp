#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>

namespace nx::plat {

// Raw relative events can arrive on either side of a Windows cursor message.
// Delay cursor-only movement briefly so a raw event can take precedence.
class MousePointerFallback {
    static constexpr uint64_t kRawGraceNs = 20'000'000;
    uint64_t last_raw_ = 0;
    int64_t dx_ = 0;
    int64_t dy_ = 0;
    bool has_raw_ = false;

public:
    void reset() {
        last_raw_ = 0;
        dx_ = dy_ = 0;
        has_raw_ = false;
    }

    void relative(uint64_t now) {
        last_raw_ = now;
        dx_ = dy_ = 0;
        has_raw_ = true;
    }

    bool pointer(int32_t dx, int32_t dy, uint64_t now) {
        if ((!dx && !dy) || (has_raw_ && now - last_raw_ < kRawGraceNs)) return false;
        dx_ += dx;
        dy_ += dy;
        return true;
    }

    bool take(int32_t& dx, int32_t& dy) {
        constexpr auto minimum = int64_t(std::numeric_limits<int32_t>::min());
        constexpr auto maximum = int64_t(std::numeric_limits<int32_t>::max());
        dx = int32_t(std::clamp(dx_, minimum, maximum));
        dy = int32_t(std::clamp(dy_, minimum, maximum));
        dx_ = dy_ = 0;
        return dx || dy;
    }
};

} // namespace nx::plat

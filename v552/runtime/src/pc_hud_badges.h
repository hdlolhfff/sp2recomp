#pragma once

#include <cstdint>
#include <span>
#include <string>

namespace nx::plat {
std::u16string pc_key_label(unsigned key);
void apply_pc_hud_badges(std::span<uint8_t> font);
}

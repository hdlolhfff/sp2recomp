#pragma once
#include <cstddef>
#include <cstdint>

namespace nx {
// Replace verified button tags within the game's decoded message archives.
void apply_pc_button_prompts(uint64_t address, size_t size);
}

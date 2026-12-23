#include <nx/pc_button_prompts.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <string_view>

#include "pc_input_bindings.h"
#include "pc_hud_badges.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace nx::plat {
std::u16string pc_key_label(unsigned key) {
    if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) return {char16_t(key)};
    if (key >= 112 && key <= 135) {
        const auto number = std::to_string(key - 111);
        return u"F" + std::u16string(number.begin(), number.end());
    }
    switch (key) {
        case 0: return u"Unbound";
        case 1: return u"LMB";
        case 2: return u"RMB";
        case 4: return u"MMB";
        case 5: return u"Mouse 4";
        case 6: return u"Mouse 5";
        case 8: return u"Bksp";
        case 9: return u"Tab";
        case 13: return u"Enter";
        case 16: case 160: case 161: return u"Shift";
        case 17: case 162: case 163: return u"Ctrl";
        case 18: case 164: case 165: return u"Alt";
        case 27: return u"Esc";
        case 32: return u"Space";
        case 37: return u"Left";
        case 38: return u"Up";
        case 39: return u"Right";
        case 40: return u"Down";
        case 33: return u"PgUp";
        case 34: return u"PgDn";
        case 35: return u"End";
        case 36: return u"Home";
        case 45: return u"Ins";
        case 46: return u"Del";
    }
#ifdef _WIN32
    wchar_t name[48]{};
    const UINT scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
    const int length = GetKeyNameTextW(LONG((scan & 255) << 16 | ((scan & 0xff00) ? 1u << 24 : 0)),
                                       name, int(std::size(name)));
    if (length > 0) return {name, name + length};
#endif
    return {};
}
} // namespace nx::plat

namespace nx {
namespace {
using plat::PcAction;
using Bytes = std::span<uint8_t>;

unsigned read16(Bytes bytes, size_t pos) {
    return unsigned(bytes[pos]) | (unsigned(bytes[pos + 1]) << 8);
}

uint32_t read32(Bytes bytes, size_t pos) {
    return read16(bytes, pos) | (uint32_t(read16(bytes, pos + 2)) << 16);
}

bool starts_with(Bytes bytes, std::string_view magic) {
    return bytes.size() >= magic.size() && std::memcmp(bytes.data(), magic.data(), magic.size()) == 0;
}

std::u16string binding_label(PcAction action) {
    return plat::pc_key_label(plat::pc_inputs().primary_key(action));
}

std::u16string tag_label(unsigned tag) {
    switch (tag) {
        case 0: case 23: return binding_label(PcAction::A);
        case 1: case 24: return binding_label(PcAction::B);
        case 2: case 25: return binding_label(PcAction::X);
        case 3: case 26: return binding_label(PcAction::Y);
        case 4: case 27: return binding_label(PcAction::L);
        case 5: case 28: return binding_label(PcAction::R);
        case 6: case 29: return binding_label(PcAction::ZL);
        case 7: case 30: return binding_label(PcAction::ZR);
        case 9: return binding_label(PcAction::DpadDown);
        case 12: {
            auto movement = binding_label(PcAction::Up) + binding_label(PcAction::Left) +
                            binding_label(PcAction::Down) + binding_label(PcAction::Right);
            return movement.size() == 4 ? movement : std::u16string{};
        }
        case 13: return u"Mouse";
        case 32: return binding_label(PcAction::Plus);
        default: return {};
    }
}

size_t tag_bytes(Bytes string, size_t pos, unsigned code) {
    if (code == 15) return 6;
    if (code != 14) return 2;
    if (string.size() - pos < 8) return 0;
    return 8 + read16(string, pos + 6);
}

void patch_string(Bytes string) {
    // Establish a complete string before moving bytes. The tag parameters can
    // contain zeros and cannot be scanned as ordinary UTF-16 characters.
    size_t end = 0;
    for (; end + 2 <= string.size(); ) {
        const unsigned code = read16(string, end);
        if (!code) break;
        const size_t bytes = tag_bytes(string, end, code);
        if (!bytes || (bytes & 1) || bytes > string.size() - end) return;
        end += bytes;
    }
    if (end + 2 > string.size()) return;

    size_t out = 0;
    for (size_t pos = 0; pos < end; ) {
        const unsigned code = read16(string, pos);
        const size_t bytes = tag_bytes(string, pos, code);
        const auto label = code == 14 && read16(string, pos + 2) == 2 ?
                           tag_label(read16(string, pos + 4)) : std::u16string{};
        if (!label.empty() && label.size() <= bytes / 2) {
            for (char16_t ch : label) {
                string[out++] = uint8_t(ch);
                string[out++] = uint8_t(ch >> 8);
            }
        } else {
            if (out != pos) std::memmove(string.data() + out, string.data() + pos, bytes);
            out += bytes;
        }
        pos += bytes;
    }
    std::fill(string.begin() + out, string.begin() + end + 2, 0);
}

void patch_messages(Bytes file) {
    if (file.size() < 32 || !starts_with(file, "MsgStdBn") || read16(file, 8) != 0xfeff ||
        file[12] != 1) return; // UTF-16, little endian.
    const auto section_count = read16(file, 14);
    size_t offset = 32;
    for (unsigned i = 0; i < section_count && file.size() - offset >= 16; ++i) {
        const size_t length = read32(file, offset + 4);
        const size_t aligned = (length + 15) & ~size_t(15);
        if (aligned > file.size() - offset - 16) return;
        if (length >= 4 && starts_with(file.subspan(offset), "TXT2")) {
            auto text = file.subspan(offset + 16, length);
            const unsigned count = read32(text, 0);
            if (count > (text.size() - 4) / 4) return;
            for (unsigned j = 0; j < count; ++j) {
                const size_t begin = read32(text, 4 + j * 4);
                const size_t end = j + 1 == count ? text.size() : read32(text, 8 + j * 4);
                if (begin >= 4 + size_t(count) * 4 && begin < end && end <= text.size() && !(begin & 1))
                    patch_string(text.subspan(begin, end - begin));
            }
            return;
        }
        offset += 16 + aligned;
    }
}

void patch_prompt_asset(Bytes file) {
    if (starts_with(file, "FFNT")) {
        plat::apply_pc_hud_badges(file);
    } else {
        patch_messages(file);
    }
}
} // namespace

void apply_pc_button_prompts(uint64_t address, size_t size) {
    static const bool enabled = [] {
        const char* mode = std::getenv("NX_PC_PROMPTS");
        return !mode || mode[0] != '0';
    }();
    if (!enabled || !address || size < 32) return;
    Bytes bytes(reinterpret_cast<uint8_t*>(address), size);
    if (!starts_with(bytes, "SARC") || read16(bytes, 4) != 20 || read16(bytes, 6) != 0xfeff ||
        !starts_with(bytes.subspan(20), "SFAT") || read16(bytes, 24) != 12) {
        patch_prompt_asset(bytes);
        return;
    }
    const size_t blobs = read32(bytes, 12);
    const auto count = read16(bytes, 26);
    if (blobs > size || blobs < 32 + size_t(count) * 16) return;
    for (unsigned i = 0; i < count; ++i) {
        const size_t node = 32 + i * 16;
        const size_t begin = read32(bytes, node + 8);
        const size_t end = read32(bytes, node + 12);
        if (begin < end && end <= size - blobs)
            patch_prompt_asset(bytes.subspan(blobs + begin, end - begin));
    }
}
} // namespace nx

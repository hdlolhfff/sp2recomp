#include "pc_hud_badges.h"

#ifdef _WIN32
#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <string_view>
#include <windows.h>

#include "nvn/nvn_tiling.h"
#include "pc_input_bindings.h"

namespace nx::plat {
namespace {
// The US, EU and JP copies of GambitPic in USA 5.5.2 share this sheet.
constexpr size_t kFontSize = 0x40238c;
constexpr size_t kTextureInfo = 0x11e8;
constexpr size_t kSheetOffset = 0x2000;
constexpr unsigned kSheetSize = 1024;
constexpr unsigned kCell = 100;
constexpr unsigned kColumns = 10;
constexpr unsigned kBlockHeight = 16;

unsigned read32(std::span<const uint8_t> file, size_t offset) {
    return unsigned(file[offset]) | unsigned(file[offset + 1]) << 8 |
           unsigned(file[offset + 2]) << 16 | unsigned(file[offset + 3]) << 24;
}

bool is_gambit_sheet(std::span<const uint8_t> file) {
    return file.size() == kFontSize &&
           std::memcmp(file.data(), "FFNT\xff\xfe\x14\x00", 8) == 0 &&
           read32(file, 0x08) == 0x04010000 && read32(file, 0x0c) == kFontSize &&
           std::memcmp(file.data() + 0x34, "TGLP", 4) == 0 &&
           read32(file, 0x3c) == 0x64016464 && read32(file, 0x48) == 0x000a000a &&
           read32(file, 0x50) == 0x1000 &&
           std::memcmp(file.data() + 0x1020, "NX  ", 4) == 0 &&
           read32(file, 0x1024) == 1 && read32(file, 0x1028) == 0x198 &&
           read32(file, 0x1198) == kTextureInfo - 0x1000 &&
           std::memcmp(file.data() + kTextureInfo, "BRTI", 4) == 0 &&
           read32(file, kTextureInfo + 0x1c) == 0x0b06 &&
           read32(file, kTextureInfo + 0x24) == kSheetSize &&
           read32(file, kTextureInfo + 0x28) == kSheetSize &&
           (read32(file, kTextureInfo + 0x34) & 7) == 4 &&
           read32(file, kTextureInfo + 0x50) == kSheetSize * kSheetSize * 4 &&
           read32(file, kTextureInfo + 0x70) == 0x488 &&
           read32(file, 0x1488) == kSheetOffset - 0x1000 &&
           std::memcmp(file.data() + 0x402068, "CWDH", 4) == 0 &&
           std::memcmp(file.data() + 0x402268, "CMAP", 4) == 0;
}

// Inverse of the NVN upload's block-linear walk for one RGBA8 pixel. Only
// addressed glyph cells need to be written. The sheet stores rows bottom-up.
size_t pixel_offset(unsigned x, unsigned y) {
    using namespace nx::nvn;
    const unsigned column = x * 4;
    const unsigned row = kSheetSize - 1 - y;
    const unsigned block_size = kGobSize * kBlockHeight;
    const unsigned block_row = (kSheetSize * 4 / kGobWidth) * block_size;
    const unsigned gob_x = column / kGobWidth;
    const unsigned gob_y = row / kGobHeight;
    const unsigned inside_x = column % kGobWidth;
    const unsigned inside_y = row % kGobHeight;
    return kSheetOffset + (gob_y / kBlockHeight) * block_row + gob_x * block_size +
           (gob_y % kBlockHeight) * kGobSize +
           (inside_x / 32) * 256 + (inside_y / 2) * 64 +
           (inside_x / 16 % 2) * 32 + (inside_y % 2) * 16 + inside_x % 16;
}

std::u16string short_binding(PcAction action) {
    const unsigned key = pc_inputs().primary_key(action);
    if (!key) return u"—";
    if (key == 5) return u"MB4";
    if (key == 6) return u"MB5";
    auto label = pc_key_label(key);
    if (!label.empty()) return label;
    const auto number = std::to_string(key);
    return u"Key " + std::u16string(number.begin(), number.end());
}

std::u16string group_label(std::initializer_list<PcAction> actions) {
    std::u16string label;
    for (auto action : actions) {
        if (!pc_inputs().primary_key(action)) continue;
        auto key = short_binding(action);
        if (key.size() > 1 && !label.empty()) label += u"/";
        label += key;
    }
    return label.empty() ? std::u16string(u"—") : label;
}

struct BadgeMask {
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    uint32_t* data = nullptr;

    BadgeMask() {
        if (!dc) return;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = kCell;
        info.bmiHeader.biHeight = -int(kCell);
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* pixels = nullptr;
        bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!bitmap) return;
        previous = SelectObject(dc, bitmap);
        if (!previous || previous == HGDI_ERROR) return;
        data = static_cast<uint32_t*>(pixels);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
    }

    ~BadgeMask() {
        if (data) SelectObject(dc, previous);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
    }
};

void draw_badge(std::span<uint8_t> sheet, BadgeMask& mask, unsigned index, std::u16string_view label) {
    const std::wstring text(label.begin(), label.end());
    const int width = label.size() == 1 ? 44 : 76;
    constexpr int top = 36, height = 42;
    const int left = (int(kCell) - width) / 2;
    int point_size = label.size() <= 2 ? 35 : 29;
    auto make_font = [](int size) {
        return CreateFontW(-size, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    };
    HFONT font = make_font(point_size);
    if (!font) return;
    HGDIOBJ previous = SelectObject(mask.dc, font);
    if (!previous || previous == HGDI_ERROR) {
        DeleteObject(font);
        return;
    }
    SIZE extent{};
    GetTextExtentPoint32W(mask.dc, text.c_str(), int(text.size()), &extent);
    if (extent.cx > width - 10) {
        point_size = std::max(7, point_size * (width - 10) / int(extent.cx));
        if (HFONT smaller = make_font(point_size)) {
            SelectObject(mask.dc, smaller);
            DeleteObject(font);
            font = smaller;
        }
    }
    std::fill_n(mask.data, kCell * kCell, 0);
    RECT bounds{left + 3, top - 1, left + width - 3, top + height - 1};
    DrawTextW(mask.dc, text.c_str(), int(text.size()), &bounds,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    GdiFlush();
    SelectObject(mask.dc, previous);
    DeleteObject(font);

    const unsigned cell_x = (index % kColumns) * (kCell + 1) + 1;
    const unsigned cell_y = (index / kColumns) * (kCell + 1) + 1;
    for (int y = 0; y < int(kCell); ++y) {
        for (int x = 0; x < int(kCell); ++x) {
            uint8_t* pixel = sheet.data() + pixel_offset(cell_x + x, cell_y + y);
            const int edge = std::min({x - left, left + width - 1 - x, y - top, top + height - 1 - y});
            if (edge < 0 || (edge < 2 &&
                std::min(x - left, left + width - 1 - x) +
                std::min(y - top, top + height - 1 - y) < 3)) {
                std::memset(pixel, 0, 4);
                continue;
            }
            const unsigned ink = mask.data[y * kCell + x] & 255;
            const unsigned base = edge < 2 ? 103 : 27;
            pixel[0] = pixel[1] = pixel[2] = uint8_t(base + (255 - base) * ink / 255);
            pixel[3] = 255;
        }
    }
}
} // namespace

void apply_pc_hud_badges(std::span<uint8_t> font) {
    if (!is_gambit_sheet(font)) return;
    BadgeMask mask;
    if (!mask.data) return;
    // This font includes separate face-button glyphs for normal and alternate
    // layouts. Update both sets so layout and language changes retain PC labels.
    struct Button { unsigned regular, alternate; PcAction action; };
    static constexpr Button buttons[] = {
        {0, 68, PcAction::A}, {1, 69, PcAction::B}, {2, 70, PcAction::X}, {3, 71, PcAction::Y},
        {6, 73, PcAction::Plus}, {7, 74, PcAction::Minus},
        {11, 76, PcAction::L}, {12, 77, PcAction::R}, {13, 78, PcAction::ZL}, {14, 79, PcAction::ZR},
    };
    for (const auto& button : buttons) {
        const auto label = short_binding(button.action);
        draw_badge(font, mask, button.regular, label);
        draw_badge(font, mask, button.alternate, label);
    }
    draw_badge(font, mask, 4, group_label({PcAction::DpadUp, PcAction::DpadLeft,
                                          PcAction::DpadDown, PcAction::DpadRight}));
    draw_badge(font, mask, 42, group_label({PcAction::DpadUp, PcAction::DpadDown}));
    draw_badge(font, mask, 9, short_binding(PcAction::StickL));
    draw_badge(font, mask, 10, short_binding(PcAction::StickR));
    const auto move = group_label({PcAction::Up, PcAction::Left, PcAction::Down, PcAction::Right});
    for (unsigned glyph = 81; glyph <= 84; ++glyph) draw_badge(font, mask, glyph, move);
    for (unsigned glyph = 85; glyph <= 88; ++glyph) draw_badge(font, mask, glyph, u"Mouse");
}
} // namespace nx::plat

#else
void nx::plat::apply_pc_hud_badges(std::span<uint8_t>) {}
#endif

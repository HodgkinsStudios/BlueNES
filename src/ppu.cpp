#include "bluenes/ppu.hpp"

#include "bluenes/cartridge.hpp"
#include "bluenes/oam.hpp"

namespace bluenes {

namespace {

constexpr std::uint64_t kDotsPerFrame = 89342;
constexpr std::uint64_t kVblankStart = 241 * 341 + 1;
constexpr std::uint64_t kVblankEnd   = 261 * 341 + 1;

constexpr std::uint8_t kStatusVblank = 0x80;
constexpr std::uint8_t kCtrlNmiEnable = 0x80;
constexpr std::uint8_t kCtrlIncrement32 = 0x04;
constexpr std::uint8_t kCtrlSpritePattern = 0x08;
constexpr std::uint8_t kCtrlBgPattern = 0x10;
constexpr std::uint8_t kMaskShowBg = 0x08;
constexpr std::uint8_t kMaskShowBgLeft = 0x02;
constexpr std::uint8_t kMaskShowSprites = 0x10;
constexpr std::uint8_t kMaskShowSpritesLeft = 0x04;
constexpr std::uint8_t kStatusSprite0 = 0x40;
constexpr std::uint8_t kStatusOverflow = 0x20;
constexpr std::uint8_t kCtrlSpriteSize = 0x20;

constexpr std::uint8_t kPalette[64][3] = {
    { 84, 84, 84},{  0, 30,116},{  8, 16,144},{ 48,  0,136},
    { 68,  0,100},{ 92,  0, 48},{ 84,  4,  0},{ 60, 24,  0},
    { 32, 42,  0},{  8, 58,  0},{  0, 64,  0},{  0, 60,  0},
    {  0, 50, 60},{  0,  0,  0},{  0,  0,  0},{  0,  0,  0},
    {152,150,152},{  8, 76,196},{ 48, 50,236},{ 92, 30,228},
    {136, 20,176},{160, 20,100},{152, 34, 32},{120, 60,  0},
    { 84, 90,  0},{ 40,114,  0},{  8,124,  0},{  0,118, 40},
    {  0,102,120},{  0,  0,  0},{  0,  0,  0},{  0,  0,  0},
    {236,238,236},{ 76,154,236},{120,124,236},{176, 98,236},
    {228, 84,236},{236, 88,180},{236,106,100},{212,136, 32},
    {160,170,  0},{116,196,  0},{ 76,208, 32},{ 56,204,108},
    { 56,180,204},{ 60, 60, 60},{  0,  0,  0},{  0,  0,  0},
    {236,238,236},{168,204,236},{188,188,236},{212,178,236},
    {236,174,236},{236,174,212},{236,180,176},{228,196,144},
    {204,210,120},{180,222,120},{168,226,144},{152,226,180},
    {160,214,228},{160,162,160},{  0,  0,  0},{  0,  0,  0},
};

std::uint8_t palette_alias(std::uint8_t idx) {
    idx &= 0x1F;
    if ((idx & 0x13) == 0x10) {
        idx &= 0x0F;
    }
    return idx;
}

}  // namespace

Ppu::Ppu(Cartridge& cart) : cart_(cart) {}

void Ppu::reset() {
    dot_ = 0;
    frame_ = 0;
    nmi_event_ = false;
    ctrl_ = 0;
    mask_ = 0;
    status_ = 0;
    latch_ = 0;
    latch_toggle_ = false;
    v_ = 0;
    t_ = 0;
    read_buffer_ = 0;
    io_data_bus_ = 0;
    for (auto& r : io_bit_remaining_) r = 0;
    io_now_ = 0;
    for (auto& b : oam2_secondary_) b = 0;
    oam2_valid_mask_ = 0;
    oam2_n_ = 0;
    oam2_m_ = 0;
    oam2_sec_ = 0;
    oam2_odd_ = true;
    oam2_cur_selected_ = false;
    oam2_slot_open_ = false;
    oam2_full_ = false;
    oam2_exhausted_ = false;
    oam2_active_ = false;
    oam2_eval_latch_ = 0;
    oam_read_bus_ = 0;
    for (auto& b : nametable_ram_) b = 0;
    for (auto& b : palette_ram_) b = 0;
    oam_.reset();
    fb_.clear(0, 0, 0);
}

void Ppu::oam_bus_begin_line(int scanline) {
    for (auto& b : oam2_secondary_) b = 0;
    oam2_valid_mask_ = 0;
    oam2_n_ = 0;
    oam2_m_ = 0;
    oam2_sec_ = 0;
    oam2_odd_ = true;
    oam2_cur_selected_ = false;
    oam2_slot_open_ = false;
    oam2_full_ = false;
    oam2_exhausted_ = false;
    oam2_active_ = true;
    oam2_eval_latch_ = 0;
    (void)scanline;
}

void Ppu::oam_bus_advance_one_dot(std::uint64_t dot_before) {
    const std::uint64_t line = dot_before / 341u;
    const std::uint64_t di = dot_before % 341u;
    if (line > 239u) return;
    if (di == 0u) {
        oam_bus_begin_line(static_cast<int>(line));
        return;
    }
    if (!oam2_active_) return;
    if (di >= 1u && di <= 64u) {
        // CP023 clear window: $2004 branch returns $FF verbatim. Keep latch
        // coherent for the transition into evaluation at dot 65.
        oam_read_bus_ = 0xFF;
        return;
    }
    if (di >= 65u && di <= 256u) {
        // Evaluation. Target scanline is scanline+1 with no wrap (renderer
        // uses a signed range check; we mirror it exactly).
        const int scanline = static_cast<int>(line);
        const int target = scanline + 1;
        const int height = (ctrl_ & kCtrlSpriteSize) ? 16 : 8;
        if (oam2_full_ || oam2_exhausted_) {
            // Unsupported fallback: latch holds the last consumed value;
            // $2004 falls back to CP023 primary-OAM for these dots.
            return;
        }
        if (oam2_odd_) {
            // Odd dot: read exactly one primary byte at [n*4 + m].
            const int idx = static_cast<int>(oam2_n_) * 4 + static_cast<int>(oam2_m_);
            const std::uint8_t byte = oam_.byte_at(idx);
            oam2_eval_latch_ = byte;
            oam_read_bus_ = byte;
            if (oam2_m_ == 0u) {
                const int spr_y = static_cast<int>(byte) + 1;
                oam2_cur_selected_ =
                    (target >= spr_y) && (target < spr_y + height);
            }
            oam2_odd_ = false;
            return;
        }
        // Even dot: consume the latched byte.
        oam_read_bus_ = oam2_eval_latch_;
        oam2_odd_ = true;
        if (oam2_m_ == 0u) {
            if (!oam2_cur_selected_) {
                // Out-of-range Y: advance n, keep m=0.
                oam2_n_ = static_cast<std::uint8_t>(oam2_n_ + 1);
                if (oam2_n_ >= 64u) oam2_exhausted_ = true;
            } else {
                // In-range Y: store Y into secondary slot sec_, open slot,
                // advance to byte 1 of this sprite (same n).
                const int sec = static_cast<int>(oam2_sec_) * 4;
                oam2_secondary_[sec + 0] = oam2_eval_latch_;
                oam2_slot_open_ = true;
                oam2_m_ = 1u;
            }
            return;
        }
        // m in 1..3: store into the open slot, then advance m.
        if (oam2_slot_open_ && oam2_sec_ < 8u) {
            const int sec = static_cast<int>(oam2_sec_) * 4 + static_cast<int>(oam2_m_);
            oam2_secondary_[sec] = oam2_eval_latch_;
        }
        if (oam2_m_ < 3u) {
            oam2_m_ = static_cast<std::uint8_t>(oam2_m_ + 1u);
        } else {
            // m==3 (X byte) just consumed: slot complete.
            if (oam2_slot_open_ && oam2_sec_ < 8u) {
                oam2_valid_mask_ |= static_cast<std::uint8_t>(1u << (oam2_sec_ & 7u));
                oam2_sec_ = static_cast<std::uint8_t>(oam2_sec_ + 1u);
                if (oam2_sec_ >= 8u) {
                    oam2_full_ = true;
                } else {
                    // Move to next sprite; keep m reset.
                    oam2_n_ = static_cast<std::uint8_t>(oam2_n_ + 1);
                    if (oam2_n_ >= 64u) oam2_exhausted_ = true;
                    oam2_m_ = 0u;
                    oam2_slot_open_ = false;
                }
            }
        }
        return;
    }
    if (di >= 257u && di <= 320u) {
        // Fetch: 8 slots x 8 dots. Filled slots return Y, Tile, Attr, X,
        // X, X, X, X; empty slots return $FF for the full 8-dot window.
        const std::uint8_t slot = static_cast<std::uint8_t>((di - 257u) / 8u);
        const std::uint8_t byte_in_slot = static_cast<std::uint8_t>((di - 257u) % 8u);
        if (slot < 8u && (oam2_valid_mask_ & (1u << slot))) {
            const int base = static_cast<int>(slot) * 4;
            std::uint8_t v;
            if (byte_in_slot == 0u) v = oam2_secondary_[base + 0];
            else if (byte_in_slot == 1u) v = oam2_secondary_[base + 1];
            else if (byte_in_slot == 2u) v = oam2_secondary_[base + 2];
            else v = oam2_secondary_[base + 3];
            oam_read_bus_ = v;
        } else {
            oam_read_bus_ = 0xFF;
        }
        return;
    }
    if (di >= 321u) {
        // Background prefetch: first byte of secondary OAM, or $FF if empty.
        oam_read_bus_ = (oam2_valid_mask_ & 1u) ? oam2_secondary_[0] : 0xFF;
        return;
    }
}

bool Ppu::tick() {
    const std::uint64_t dot_before = dot_;
    // OAM bus tracker advance: visible lines 0..239 with rendering enabled.
    // Pre-render (261) and vblank/post-render are untouched.
    {
        const std::uint64_t line = dot_before / 341u;
        const bool visible = (line <= 239u);
        const bool rendering = (mask_ & (kMaskShowBg | kMaskShowSprites)) != 0;
        if (visible && rendering) {
            oam_bus_advance_one_dot(dot_before);
        } else {
            oam2_active_ = false;
        }
    }
    // Hardware OAMADDR clear: on dots 257..320 of every visible scanline
    // (0..239) and of the pre-render scanline (261), when rendering is
    // enabled (background or sprites, PPUMASK bits 3 or 4), the 2C02 forces
    // OAMADDR to 0. Outside this window (vblank, forced blank, other dots)
    // OAMADDR is untouched. This models the hardware's "OAMADDR is cleared
    // at the end of sprite evaluation" behavior and does not change OAM
    // memory contents or DMA wrap semantics.
    {
        const std::uint64_t scanline = dot_before / 341u;
        const std::uint64_t dot_in_line = dot_before % 341u;
        const bool visible_or_prerender =
            (scanline <= 239u) || (scanline == 261u);
        const bool eval_window = (dot_in_line >= 257u && dot_in_line <= 320u);
        const bool rendering_enabled =
            (mask_ & (kMaskShowBg | kMaskShowSprites)) != 0;
        if (visible_or_prerender && eval_window && rendering_enabled) {
            oam_.set_address(0);
        }
    }
    ++dot_;
    bool frame_boundary = false;

    // Produce one background scanline just before its visible dots.
    // Pre-render: clear sprite-0 hit and overflow at scanline 261, dot 0.
    if (dot_before == 261u * 341u) {
        status_ &= static_cast<std::uint8_t>(~(kStatusSprite0 | kStatusOverflow));
    }

    if (dot_before % 341 == 0 && dot_before / 341 < 240) {
        const int scanline = static_cast<int>(dot_before / 341);
        if (mask_ & kMaskShowBg) {
            render_background_scanline(scanline, bg_color_low_row_);
        }
        if (mask_ & kMaskShowSprites) {
            render_sprites_scanline(scanline, bg_color_low_row_);
        }
    }

    if (dot_ == kVblankStart) {
        status_ |= kStatusVblank;
        if (ctrl_ & kCtrlNmiEnable) {
            nmi_event_ = true;
        }
    }
    if (dot_ == kVblankEnd) {
        status_ &= static_cast<std::uint8_t>(~kStatusVblank);
    }
    if (dot_ >= kDotsPerFrame) {
        dot_ = 0;
        ++frame_;
        frame_boundary = true;
    }
    return frame_boundary;
}

bool Ppu::vblank() const { return (status_ & kStatusVblank) != 0; }

bool Ppu::take_nmi_event() {
    if (nmi_event_) {
        nmi_event_ = false;
        return true;
    }
    return false;
}

std::uint64_t Ppu::frames() const { return frame_; }

void Ppu::palette_rgb(std::uint8_t index, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) {
    const std::uint8_t i = static_cast<std::uint8_t>(index & 0x3F);
    r = kPalette[i][0];
    g = kPalette[i][1];
    b = kPalette[i][2];
}

std::uint16_t Ppu::nametable_address(std::uint16_t address) const {
    const std::uint16_t rel = static_cast<std::uint16_t>(address - 0x2000);
    const std::uint16_t table = static_cast<std::uint16_t>((rel >> 10) & 0x03);
    const std::uint16_t offset = static_cast<std::uint16_t>(rel & 0x03FF);
    std::uint16_t physical;
    switch (cart_.nametable_mirroring()) {
        case Mirroring::kFourScreen:
            // Only 2 KiB of nametable RAM exists in this build; fold as before.
            physical = table & 0x01;
            break;
        case Mirroring::kVertical:
            physical = table & 0x01;
            break;
        case Mirroring::kHorizontal:
            physical = static_cast<std::uint16_t>((table >> 1) & 0x01);
            break;
        case Mirroring::kOneScreenLo:
            physical = 0;
            break;
        case Mirroring::kOneScreenHi:
            physical = 1;
            break;
        default:
            physical = 0;
            break;
    }
    return static_cast<std::uint16_t>(physical * 0x400 + offset);
}

std::uint8_t Ppu::vram_read(std::uint16_t address) const {
    address = static_cast<std::uint16_t>(address & 0x3FFF);
    if (address < 0x2000) {
        return cart_.chr_read(address);
    }
    if (address < 0x3F00) {
        const std::uint16_t phys = nametable_address(address);
        return nametable_ram_[phys & 0x07FF];
    }
    std::uint8_t idx = palette_alias(static_cast<std::uint8_t>(address & 0x1F));
    return static_cast<std::uint8_t>(palette_ram_[idx] & 0x3F);
}

void Ppu::vram_write(std::uint16_t address, std::uint8_t value) {
    address = static_cast<std::uint16_t>(address & 0x3FFF);
    if (address < 0x2000) {
        cart_.chr_write(address, value);
        return;
    }
    if (address < 0x3F00) {
        const std::uint16_t phys = nametable_address(address);
        nametable_ram_[phys & 0x07FF] = value;
        return;
    }
    std::uint8_t idx = palette_alias(static_cast<std::uint8_t>(address & 0x1F));
    palette_ram_[idx] = static_cast<std::uint8_t>(value & 0x3F);
}

void Ppu::fetch_pattern_row(std::uint8_t tile, std::uint8_t fine_y,
                            std::uint16_t pattern_base,
                            std::uint8_t& lo, std::uint8_t& hi) const {
    const std::uint16_t addr = static_cast<std::uint16_t>(
        pattern_base + static_cast<std::uint16_t>(tile) * 16u + fine_y);
    lo = cart_.chr_read(addr);
    hi = cart_.chr_read(static_cast<std::uint16_t>(addr + 8));
}

void Ppu::render_background_scanline(int y, std::uint8_t* color_low_row) {
    // Background-only rendering over the full 256-pixel width. Scroll state
    // comes from t_ (base nametable bits 10-11, coarse Y bits 5-9, coarse X
    // bits 0-4, fine Y bits 12-14) and the fine-X latch written by $2005.
    const std::uint16_t pattern_base = (ctrl_ & kCtrlBgPattern) ? 0x1000 : 0x0000;

    const int base_nt_x = (t_ >> 10) & 1;
    const int base_nt_y = (t_ >> 11) & 1;
    const int coarse_y = (t_ >> 5) & 0x1F;
    const int coarse_x = t_ & 0x1F;
    const int fine_y = (t_ >> 12) & 0x07;
    const int fine_x = latch_ & 0x07;

    // World-space scanline position: coarse Y * 8 + fine Y + scanline.
    // The nametable height is 240; world Y wraps at 240 into the next
    // nametable row, matching the 2C02's vertical behavior.
    int world_y = coarse_y * 8 + fine_y + y;
    int nt_y_offset = 0;
    if (world_y >= 240) {
        world_y -= 240;
        nt_y_offset = 1;
    }
    const int tile_row = world_y / 8;
    const int row_in_tile = world_y & 7;

    for (int px = 0; px < 256; ++px) {
        // World-space X: coarse X * 8 + fine X + pixel.
        const int world_x = coarse_x * 8 + fine_x + px;
        int nt_x_offset = world_x / 256;
        const int pixel_x_in_nt = world_x % 256;
        const int tile_x = pixel_x_in_nt / 8;
        const int pixel_in_tile = pixel_x_in_nt & 7;

        // Nametable index combines the base nametable selection from t_
        // with the offsets accumulated by crossing 256-pixel or 240-pixel
        // boundaries.
        const int nt_x = (base_nt_x + nt_x_offset) & 1;
        const int nt_y = (base_nt_y + nt_y_offset) & 1;
        const std::uint16_t nt_base = static_cast<std::uint16_t>(
            0x2000 + ((nt_y << 1) | nt_x) * 0x400);

        // Nametable tile index for this tile cell.
        const std::uint16_t tile_addr = static_cast<std::uint16_t>(
            nt_base + static_cast<std::uint16_t>(tile_row * 32 + tile_x));
        const std::uint8_t tile = vram_read(tile_addr);

        // Attribute table: 4x4 tiles share one attribute byte.
        const std::uint16_t attr_base = static_cast<std::uint16_t>(nt_base + 0x03C0);
        const std::uint16_t attr_addr = static_cast<std::uint16_t>(
            attr_base + static_cast<std::uint16_t>((tile_row / 4) * 8 + (tile_x / 4)));
        const std::uint8_t attr_byte = vram_read(attr_addr);
        const int quad_x = (tile_x & 2) ? 1 : 0;
        const int quad_y = (tile_row & 2) ? 1 : 0;
        const int attr_shift = (quad_y * 2 + quad_x) * 2;
        const std::uint8_t palette_select =
            static_cast<std::uint8_t>((attr_byte >> attr_shift) & 0x03);

        std::uint8_t lo = 0, hi = 0;
        fetch_pattern_row(tile, static_cast<std::uint8_t>(row_in_tile),
                          pattern_base, lo, hi);
        const int bit = 7 - pixel_in_tile;
        const std::uint8_t bit_lo = static_cast<std::uint8_t>((lo >> bit) & 0x01);
        const std::uint8_t bit_hi = static_cast<std::uint8_t>((hi >> bit) & 0x01);
        const std::uint8_t color_low = static_cast<std::uint8_t>((bit_hi << 1) | bit_lo);
        color_low_row[px] = color_low;

        std::uint8_t palette_addr;
        if (color_low == 0) {
            palette_addr = 0x00;
        } else {
            palette_addr = static_cast<std::uint8_t>(palette_select * 4 + color_low);
        }
        const std::uint8_t palette_index = palette_ram_[palette_alias(palette_addr)];
        std::uint8_t r = 0, g = 0, b = 0;
        palette_rgb(palette_index, r, g, b);

        if (px < 8 && !(mask_ & kMaskShowBgLeft)) {
            const std::uint8_t u = palette_ram_[0];
            palette_rgb(u, r, g, b);
        }

        fb_.set_pixel(px, y, r, g, b);
    }
}

std::uint8_t Ppu::sprite_pixel(int oam_index, int row, int col,
                               std::uint8_t& palette_select) const {
    const int base = (oam_index * 4) & 0xFF;
    const std::uint8_t tile = oam_.byte_at(base + 1);
    const std::uint8_t attr = oam_.byte_at(base + 2);
    palette_select = static_cast<std::uint8_t>(attr & 0x03);

    const bool flip_h = (attr & 0x40) != 0;
    const bool flip_v = (attr & 0x80) != 0;
    const bool tall = (ctrl_ & kCtrlSpriteSize) != 0;

    int eff_row = row;
    if (flip_v) eff_row = (tall ? 15 : 7) - row;

    std::uint16_t pattern_base;
    std::uint8_t actual_tile;
    if (tall) {
        // 8x16: tile index bit 0 selects the pattern table for both halves.
        pattern_base = (tile & 0x01) ? 0x1000 : 0x0000;
        actual_tile = static_cast<std::uint8_t>(tile & 0xFE);
        if (eff_row >= 8) {
            actual_tile = static_cast<std::uint8_t>(actual_tile + 1);
            eff_row -= 8;
        }
    } else {
        pattern_base = (ctrl_ & kCtrlSpritePattern) ? 0x1000 : 0x0000;
        actual_tile = tile;
    }

    const int bit_col = flip_h ? col : (7 - col);
    const std::uint16_t addr = static_cast<std::uint16_t>(
        pattern_base + static_cast<std::uint16_t>(actual_tile) * 16u
        + static_cast<std::uint16_t>(eff_row));
    const std::uint8_t lo = cart_.chr_read(addr);
    const std::uint8_t hi = cart_.chr_read(static_cast<std::uint16_t>(addr + 8));
    const std::uint8_t bit_lo = static_cast<std::uint8_t>((lo >> bit_col) & 0x01);
    const std::uint8_t bit_hi = static_cast<std::uint8_t>((hi >> bit_col) & 0x01);
    return static_cast<std::uint8_t>((bit_hi << 1) | bit_lo);
}

void Ppu::render_sprites_scanline(int y, const std::uint8_t* bg_color_low) {
    const bool tall = (ctrl_ & kCtrlSpriteSize) != 0;
    const int sprite_height = tall ? 16 : 8;

    // Evaluate up to 8 sprites in OAM order whose vertical range covers y.
    int selected[8];
    int selected_count = 0;
    for (int i = 0; i < 64; ++i) {
        const int base = (i * 4) & 0xFF;
        const int spr_y = static_cast<int>(oam_.byte_at(base)) + 1;
        if (y < spr_y || y >= spr_y + sprite_height) continue;
        if (selected_count < 8) {
            selected[selected_count++] = i;
        } else {
            status_ |= kStatusOverflow;
            break;
        }
    }

    // Composite in reverse OAM order so lower-index sprites win on overlap.
    for (int s = selected_count - 1; s >= 0; --s) {
        const int oam_index = selected[s];
        const int base = (oam_index * 4) & 0xFF;
        const int spr_y = static_cast<int>(oam_.byte_at(base)) + 1;
        const int spr_x = static_cast<int>(oam_.byte_at(base + 3));
        const int row = y - spr_y;

        for (int col = 0; col < 8; ++col) {
            const int px = spr_x + col;
            if (px < 0 || px >= 256) continue;

            std::uint8_t palette_select = 0;
            const std::uint8_t color = sprite_pixel(oam_index, row, col, palette_select);
            if (color == 0) continue;

            // Left-column clipping by PPUMASK bit 2.
            if (px < 8 && !(mask_ & kMaskShowSpritesLeft)) continue;

            const bool bg_enabled = (mask_ & kMaskShowBg) != 0;
            const bool bg_opaque = bg_enabled &&
                (bg_color_low[px] != 0) &&
                !(px < 8 && !(mask_ & kMaskShowBgLeft));

            // Sprite-0 hit: sprite 0 opaque here, background opaque here,
            // both sprites and background enabled, x != 255, sprite pixel
            // not clipped. Excludes x=255 per the 2C02 rule.
            if (oam_index == 0 && bg_opaque && px != 255) {
                status_ |= kStatusSprite0;
            }

            // Priority: attribute bit 5 makes the sprite appear behind a
            // nontransparent background pixel.
            const bool behind_bg = (oam_.byte_at(base + 2) & 0x20) != 0;
            if (behind_bg && bg_opaque) continue;

            const std::uint8_t palette_addr = static_cast<std::uint8_t>(
                0x10 + palette_select * 4 + color);
            const std::uint8_t palette_index =
                palette_ram_[palette_alias(palette_addr)];
            std::uint8_t r = 0, g = 0, b = 0;
            palette_rgb(palette_index, r, g, b);
            fb_.set_pixel(px, y, r, g, b);
        }
    }
}

void Ppu::io_advance() {
    const std::uint64_t now = frame_ * 89342u + dot_;
    const std::uint64_t delta = now - io_now_;
    if (delta == 0) return;
    for (int i = 0; i < 8; ++i) {
        if (io_bit_remaining_[i] == 0) continue;
        if (io_bit_remaining_[i] > delta) {
            io_bit_remaining_[i] -= static_cast<std::uint32_t>(delta);
        } else {
            io_bit_remaining_[i] = 0;
        }
    }
    io_now_ = now;
}

void Ppu::io_drive_byte(std::uint8_t value) {
    for (int i = 0; i < 8; ++i) {
        if (value & (1u << i)) {
            io_bit_remaining_[i] = kIoLatchHoldDots;
        } else {
            io_bit_remaining_[i] = 0;
        }
    }
    io_data_bus_ = value;
}

void Ppu::io_drive_masked(std::uint8_t value, std::uint8_t drive_mask) {
    for (int i = 0; i < 8; ++i) {
        if (!(drive_mask & (1u << i))) continue;
        if (value & (1u << i)) {
            io_bit_remaining_[i] = kIoLatchHoldDots;
        } else {
            io_bit_remaining_[i] = 0;
        }
    }
    // io_data_bus_ kept in sync from remaining (all bits, driven and not).
    std::uint8_t derived = 0;
    for (int i = 0; i < 8; ++i) {
        if (io_bit_remaining_[i] > 0) derived |= static_cast<std::uint8_t>(1u << i);
    }
    io_data_bus_ = derived;
}

std::uint8_t Ppu::io_read_byte() const {
    std::uint8_t derived = 0;
    for (int i = 0; i < 8; ++i) {
        if (io_bit_remaining_[i] > 0) derived |= static_cast<std::uint8_t>(1u << i);
    }
    return derived;
}

std::uint8_t Ppu::read_register(std::uint16_t address) {
    io_advance();
    switch (address & 0x2007) {
        case 0x2002: {
            // Status read drives only bits 7-5. Bits 4-0 come from the
            // latch without refresh (undriven).
            const std::uint8_t upper = static_cast<std::uint8_t>(status_ & 0xE0);
            const std::uint8_t lower = static_cast<std::uint8_t>(io_read_byte() & 0x1F);
            const std::uint8_t result = static_cast<std::uint8_t>(upper | lower);
            io_drive_masked(upper, 0xE0);
            status_ &= static_cast<std::uint8_t>(~kStatusVblank);
            latch_toggle_ = false;
            return result;
        }
        case 0x2004: {
            // Secondary-OAM-clear window: visible scanlines 0..239, in-line
            // dots 1..64 inclusive, with rendering enabled (bg or sprites).
            // $2004 reads $FF and drives the full data latch; OAMADDR is
            // unchanged. Forced blank and vblank return primary OAM. See
            // https://forums.nesdev.org/viewtopic.php?t=9901 and
            // https://www.nesdev.org/wiki/PPU_registers.
            const std::uint64_t line = dot_ / 341u;
            const std::uint64_t dot_in_line = dot_ % 341u;
            const bool visible_line = (line < 240u);
            const bool clear_window = (dot_in_line >= 1u && dot_in_line <= 64u);
            const bool rendering_enabled =
                (mask_ & (kMaskShowBg | kMaskShowSprites)) != 0;
            if (visible_line && clear_window && rendering_enabled) {
                io_drive_byte(0xFF);
                return 0xFF;
            }
            // Observable internal OAM read bus for $2004 on enabled visible
            // lines. The tracker advances the latch per tick for the previous
            // dot, so CPU reads at dots 66..257 sample the evaluation latch,
            // and dots 258..321 sample the fetch pattern. Dot 65 falls through
            // to the primary-OAM path below (CP023 unchanged; the FF branch
            // covers dots 1..64 only, and dot 0 is idle). Requires a valid
            // per-line tracker context; late enable mid-line leaves
            // oam2_active_ false and falls back to primary OAM. During the
            // evaluation window (dots 66..257) a "full" or "exhausted"
            // evaluator has no reliable latch and falls back to primary OAM;
            // fetch/prefetch (258..340) works even when evaluation was
            // exhausted, since secondary is still fetched intact.
            if (visible_line && rendering_enabled &&
                dot_in_line >= 66u && oam2_active_) {
                const bool eval_unsupported =
                    (dot_in_line <= 257u) && (oam2_full_ || oam2_exhausted_);
                if (!eval_unsupported) {
                    const std::uint8_t bus = oam_read_bus_;
                    io_drive_byte(bus);
                    return bus;
                }
            }
            // Otherwise: OAMADDR-position data; attribute bytes (OAMADDR & 3
            // == 2) have bits 2..4 unimplemented and read 0 on $2004.
            const std::uint8_t raw = oam_.peek();
            const std::uint8_t v = (oam_.address() & 3) == 2
                ? static_cast<std::uint8_t>(raw & 0xE3)
                : raw;
            io_drive_byte(v);
            return v;
        }
        case 0x2007: {
            const std::uint16_t addr = static_cast<std::uint16_t>(v_ & 0x3FFF);
            const bool is_palette = (addr >= 0x3F00);
            const std::uint8_t old_buffer = read_buffer_;
            const std::uint8_t fresh = vram_read(addr);
            if (is_palette) {
                read_buffer_ = vram_read(static_cast<std::uint16_t>(addr - 0x1000));
                // Palette reads drive low 6 bits from palette & mask; top 2
                // come from the latch (undriven, no refresh).
                const std::uint8_t mask6 = (mask_ & 0x01) ? 0x30 : 0x3F;
                const std::uint8_t low6 = static_cast<std::uint8_t>(fresh & mask6);
                const std::uint8_t top2 = static_cast<std::uint8_t>(io_read_byte() & 0xC0);
                const std::uint8_t returned = static_cast<std::uint8_t>(low6 | top2);
                io_drive_masked(low6, 0x3F);
                const std::uint16_t inc = (ctrl_ & kCtrlIncrement32) ? 32 : 1;
                v_ = static_cast<std::uint16_t>((v_ + inc) & 0x7FFF);
                return returned;
            }
            read_buffer_ = fresh;
            const std::uint16_t inc = (ctrl_ & kCtrlIncrement32) ? 32 : 1;
            v_ = static_cast<std::uint16_t>((v_ + inc) & 0x7FFF);
            // Buffered read drives all 8 bits with the previously buffered
            // byte (old_buffer).
            io_drive_byte(old_buffer);
            return old_buffer;
        }
        default:
            // Write-only registers and mirrors: read from latch, no refresh.
            return io_read_byte();
    }
}

void Ppu::write_register(std::uint16_t address, std::uint8_t value) {
    // Every CPU write to the PPU register range loads the data latch with
    // the written value, regardless of register. This models the shared
    // data bus: subsequent reads of write-only registers return this byte
    // until another read/write updates it.
    io_advance();
    io_drive_byte(value);
    switch (address & 0x2007) {
        case 0x2000:
            ctrl_ = value;
            // PPUCTRL bits 0-1 select the base nametable, written into
            // t_ bits 10-11.
            t_ = static_cast<std::uint16_t>((t_ & ~0x0C00) | ((value & 0x03) << 10));
            if ((value & kCtrlNmiEnable) && vblank()) {
                nmi_event_ = true;
            }
            break;
        case 0x2001:
            mask_ = value;
            break;
        case 0x2003:
            oam_.set_address(value);
            break;
        case 0x2004: {
            // Active-render $2004 write: any visible (0..239) or pre-render
            // (261) line while rendering is enabled (bg or sprites) suppresses
            // primary OAM mutation entirely. OAMADDR high 6 bits increment +4
            // with wrap, low 2 preserved, at port entry. This includes the
            // forced-zero fetch window dots 257..320; the tick-level forced-
            // zero still overrides OAMADDR to 0 during those dots, but the
            // write itself never mutates OAM there. Forced blank, post-render
            // 240..260, and VBlank write normally and increment by 1. The CPU
            // write has already driven the data latch before this switch.
            const std::uint64_t line = dot_ / 341u;
            const bool visible_or_prerender = (line <= 239u) || (line == 261u);
            const bool rendering_enabled =
                (mask_ & (kMaskShowBg | kMaskShowSprites)) != 0;
            if (visible_or_prerender && rendering_enabled) {
                const std::uint8_t old = oam_.address();
                const std::uint8_t lo = static_cast<std::uint8_t>(old & 0x03);
                const std::uint8_t hi = static_cast<std::uint8_t>(old & 0xFC);
                const std::uint8_t new_hi =
                    static_cast<std::uint8_t>((hi + 0x04u) & 0xFCu);
                oam_.set_address(static_cast<std::uint8_t>(new_hi | lo));
            } else {
                oam_.write(value);
            }
            break;
        }
        case 0x2005:
            // First write: fine X in low 3 bits and coarse X in bits 3-7
            // go to t_ bits 0-4; the low 3 bits of the value are latched as
            // fine X. Second write: coarse Y in bits 5-9 and fine Y in bits
            // 12-14 of t_.
            if (!latch_toggle_) {
                latch_ = value;
                t_ = static_cast<std::uint16_t>(
                    (t_ & ~0x001F) | ((value >> 3) & 0x1F));
                latch_toggle_ = true;
            } else {
                t_ = static_cast<std::uint16_t>(
                    (t_ & ~0x73E0) |
                    ((value & 0x07) << 12) |
                    ((value >> 3) & 0x1F) << 5);
                latch_toggle_ = false;
            }
            break;
        case 0x2006:
            if (!latch_toggle_) {
                t_ = static_cast<std::uint16_t>(((value & 0x3F) << 8) | (t_ & 0x00FF));
                latch_toggle_ = true;
            } else {
                t_ = static_cast<std::uint16_t>((t_ & 0x7F00) | value);
                v_ = static_cast<std::uint16_t>(t_ & 0x3FFF);
                latch_toggle_ = false;
            }
            break;
        case 0x2007:
            vram_write(static_cast<std::uint16_t>(v_ & 0x3FFF), value);
            {
                const std::uint16_t inc = (ctrl_ & kCtrlIncrement32) ? 32 : 1;
                v_ = static_cast<std::uint16_t>((v_ + inc) & 0x7FFF);
            }
            break;
        default:
            break;
    }
}

Oam& Ppu::oam() { return oam_; }
const Oam& Ppu::oam() const { return oam_; }
const Framebuffer& Ppu::framebuffer() const { return fb_; }
std::uint16_t Ppu::debug_v() const { return v_; }

}  // namespace bluenes
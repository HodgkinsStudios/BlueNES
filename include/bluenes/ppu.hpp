#ifndef BLUENES_PPU_HPP
#define BLUENES_PPU_HPP

#include <cstdint>
#include <string>

#include "bluenes/framebuffer.hpp"
#include "bluenes/oam.hpp"

namespace bluenes {

class ByteWriter;
class ByteReader;


class Cartridge;

// Ricoh 2C02 PPU — PASS 2C-3A: timing, registers, memory, OAM, and
// background-only rendering into a 256x240 framebuffer.
//
// Rendering model (honest limitations):
//   - Pixels are produced once per scanline just before the scanline's
//     visible region, not per dot.
//   - Only background rendering (bit 3 of PPUMASK) is implemented.
//     Sprites, sprite-0 hit, sprite overflow and OAM evaluation are absent.
//   - The loopy scroll registers are honored through the coarse/fine values
//     written by $2005/$2006, and via the rendering-time increments of the
//     coarse X and vertical position used to advance down the screen.
//   - Left-column clipping, grayscale, and emphasis bits are not modeled.
//   - Not cycle-exact: the dot-level pipeline is not reproduced.
class Ppu {
public:
    static constexpr std::uint32_t kIoLatchHoldDots = 134233u;  // ~25 ms @ NTSC PPU
    explicit Ppu(Cartridge& cart);

    void reset();

    bool tick();

    std::uint8_t read_register(std::uint16_t address);
    void write_register(std::uint16_t address, std::uint8_t value);

    bool vblank() const;
    bool take_nmi_event();
    std::uint64_t frames() const;
    std::uint16_t nametable_address(std::uint16_t address) const;

    Oam& oam();
    const Oam& oam() const;

    const Framebuffer& framebuffer() const;
    // Read-only view of the current VRAM address, for the diagnostic trace.
    // Does not alter PPU state.
    std::uint16_t debug_v() const;

    // Palette color in RGB888, for the given palette RAM index 0..31.
    // Exposed so tests can assert palette lookup without duplicating the
    // color table.
    static void palette_rgb(std::uint8_t index, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b);

public:
    bool serialize(class ByteWriter& w) const;
    bool deserialize(class ByteReader& r, std::string* error);

private:
    std::uint8_t vram_read(std::uint16_t address) const;
    void vram_write(std::uint16_t address, std::uint8_t value);

    // Background rendering for one visible scanline (y in 0..239).
    void render_background_scanline(int y, std::uint8_t* color_low_row);
    void render_sprites_scanline(int y, const std::uint8_t* bg_color_low);
    std::uint8_t sprite_pixel(int oam_index, int row, int col,
                              std::uint8_t& palette_select) const;

    // Fetch the pattern row for a background tile given the tile index,
    // the fine Y within the tile, and the pattern table base ($0000 or
    // $1000). Returns two 8-bit bitplanes concatenated as a byte pair.
    void fetch_pattern_row(std::uint8_t tile, std::uint8_t fine_y,
                           std::uint16_t pattern_base,
                           std::uint8_t& lo, std::uint8_t& hi) const;

    Cartridge& cart_;

    std::uint64_t dot_ = 0;
    std::uint64_t frame_ = 0;
    bool nmi_event_ = false;

    std::uint8_t ctrl_ = 0;
    std::uint8_t mask_ = 0;
    std::uint8_t status_ = 0;
    std::uint8_t latch_ = 0;
    bool latch_toggle_ = false;
    std::uint16_t v_ = 0;
    std::uint16_t t_ = 0;
    std::uint8_t read_buffer_ = 0;
    // Persistent CPU I/O data latch (open-bus byte). Top two bits are
    // visible on $2007 palette reads; the whole byte is returned on reads
    // of write-only registers. Distinct from the scroll latch_.
    // PPU internal I/O data latch (open-bus byte) with per-bit aged hold.
    // Each bit is stored as "remaining PPU dots until decay to 0" in
    // [0, kIoLatchHoldDots]. A bit reads as 1 iff remaining > 0. Driving a
    // bit to 1 sets remaining = full hold; driving to 0 sets remaining = 0.
    // Not refreshed by reads of write-only registers or by latch reads.
    std::uint8_t io_data_bus_ = 0;  // derived from io_bit_remaining_, kept in sync
    std::uint32_t io_bit_remaining_[8] = {};
    std::uint64_t io_now_ = 0;      // last lazy-advance PPU dot position
    // Observational OAM bus tracker (runtime only; visible lines 0..239,
    // rendering enabled). Evaluation targets scanline+1 via the renderer's
    // signed in-range rule. No wrap of n; evaluation is exhausted at n==64
    // or at 8 filled slots, after which the tracker leaves the latch at the
    // last consumed value and $2004 reads fall back to CP023 primary-OAM.
    // Toggling PPUMASK between ticks is not tracked mid-line; a toggle off
    // invalidates; a toggle on mid-line leaves the line un-tracked until
    // the next dot-0 boundary (conservative fallback).
    std::uint8_t oam2_secondary_[32] = {};
    std::uint8_t oam2_valid_mask_ = 0;   // bit per 4-byte slot 0..7, set at X
    std::uint8_t oam2_n_ = 0;            // primary sprite index 0..63
    std::uint8_t oam2_m_ = 0;            // byte within sprite, 0..3
    std::uint8_t oam2_sec_ = 0;          // slot 0..7 being filled
    bool oam2_odd_ = true;               // odd/even within the current pair
    bool oam2_cur_selected_ = false;     // Y in range for current sprite
    bool oam2_slot_open_ = false;        // m>=1 pair in progress for sec_
    bool oam2_full_ = false;             // 8 slots filled
    bool oam2_exhausted_ = false;        // n reached 64 without fill
    bool oam2_active_ = false;           // valid line context established
    std::uint8_t oam2_eval_latch_ = 0;   // last primary byte read on odd dot
    std::uint8_t oam_read_bus_ = 0;      // current internal OAM line value

    void oam_bus_begin_line(int scanline);
    void oam_bus_advance_one_dot(std::uint64_t dot_before);

    // Advance per-bit remaining dots to the current PPU dot position.
    void io_advance();
    // Drive all 8 bits of the latch to `value` (PPU port write, or read of a
    // full-width port). Refreshes all 8 bits.
    void io_drive_byte(std::uint8_t value);
    // Drive only the bits set in `drive_mask`, using bits from `value`;
    // other bits untouched. Refreshes only the driven bits.
    void io_drive_masked(std::uint8_t value, std::uint8_t drive_mask);
    // Read the latch byte as it currently appears (decayed bits read 0).
    // Does not refresh any bit.
    std::uint8_t io_read_byte() const;

    std::uint8_t nametable_ram_[2048] = {};
    std::uint8_t palette_ram_[32] = {};
    std::uint8_t bg_color_low_row_[256] = {};

    Oam oam_;

    Framebuffer fb_;
};

}  // namespace bluenes

#endif  // BLUENES_PPU_HPP
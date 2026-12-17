#include "bluenes/bus.hpp"

#include "bluenes/cartridge.hpp"
#include "bluenes/controller.hpp"
#include "bluenes/cpu.hpp"
#include "bluenes/dma.hpp"
#include "bluenes/ppu.hpp"
#include "bluenes/trace.hpp"

namespace bluenes {

Bus::Bus(Cartridge& cart, Controller& controller, Ppu& ppu, Dma* dma)
    : cart_(cart), controller_(controller), ppu_(ppu), dma_(dma) {}

void Bus::set_cpu_cycle_hook(Cpu* cpu) { cpu_ = cpu; }

void Bus::set_trace(Trace* trace) { trace_ = trace; }

void Bus::reset() {
    for (auto& b : ram_) b = 0;
    open_bus_ = 0;
}

std::uint8_t Bus::open_bus() const { return open_bus_; }

std::uint8_t Bus::read(std::uint16_t address) {
    if (address < 0x2000) {
        const std::uint8_t v = ram_[address & 0x07FF];
        open_bus_ = v;
        return v;
    }
    if (address < 0x4000) {
        const std::uint8_t v = ppu_.read_register(
            static_cast<std::uint16_t>(0x2000 | (address & 0x2007)));
        open_bus_ = v;
        return v;
    }
    if (address == 0x4015) {
        // The Core intercepts $4015 and handles APU status mixing; direct
        // Bus callers see 0 as before and the latch is untouched.
        return 0;
    }
    if (address == 0x4016) {
        // Controller port 1: only bit 0 is driven (serial); bits 4..1 are
        // driven as 0 (no expansion input); bits 7..5 come from the open
        // bus latch.
        const std::uint8_t driven = static_cast<std::uint8_t>(controller_.read() & 0x01);
        const std::uint8_t v = static_cast<std::uint8_t>(driven | (open_bus_ & 0xE0));
        open_bus_ = v;
        return v;
    }
    if (address == 0x4017) {
        // No controller port 2 in this build: low five bits read 0, high
        // three bits come from the latch.
        const std::uint8_t v = static_cast<std::uint8_t>(open_bus_ & 0xE0);
        open_bus_ = v;
        return v;
    }
    if (address < 0x4015) {
        // $4000-$4014 APU I/O read paths: unimplemented here; floating.
        return open_bus_;
    }
    if (address >= 0x4018 && address < 0x6000) {
        // $4018-$5FFF: expansion / floating.
        return open_bus_;
    }
    if (address < 0x8000) {
        // $6000-$7FFF: cartridge PRG RAM window.
        const std::uint8_t v = cart_.prg_ram_read(address);
        open_bus_ = v;
        return v;
    }
    const std::uint8_t v = cart_.prg_read(address);
    open_bus_ = v;
    return v;
}

void Bus::write(std::uint16_t address, std::uint8_t value,
                bool use_timestamp, std::uint64_t timestamp) {
    // Every write drives the data bus; update the open-bus latch before the
    // address-specific handling (which may update it again for driven
    // reads, but writes themselves set the bus for the following cycle).
    open_bus_ = value;
    if (address < 0x2000) {
        ram_[address & 0x07FF] = value;
        return;
    }
    if (address < 0x4000) {
        const std::uint16_t reg = static_cast<std::uint16_t>(0x2000 | (address & 0x2007));
        if (trace_ && trace_->enabled()) {
            const std::uint8_t off = static_cast<std::uint8_t>(reg & 0x07);
            trace_->on_ppu_write(off, false, false);
            if (off == 0x07) {
                const std::uint16_t v = ppu_.debug_v();
                if (v >= 0x3F00) {
                    trace_->on_palette_write(static_cast<std::uint8_t>(v & 0x1F));
                    trace_->on_ppu_write(off, false, true);
                } else if (v >= 0x2000) {
                    trace_->on_nametable_write(static_cast<std::uint8_t>(
                        (ppu_.nametable_address(v) >> 10) & 0x01));
                    trace_->on_ppu_write(off, true, false);
                }
            }
        }
        ppu_.write_register(reg, value);
        return;
    }
    if (address == 0x4014) {
        const std::uint64_t cycle = use_timestamp
            ? timestamp
            : (cpu_ ? cpu_->cycles() : 0);
        if (dma_) dma_->request_oam_dma(value, cycle);
        return;
    }
    if (address == 0x4016) {
        // $4016 write bit 0 drives the strobe. Any write of bit 0 clear or
        // set is a strobe transition; the controller captures on the falling
        // edge and reads live A while high. Direct latch() is not called by
        // the bus; the strobe model subsumes the old "any set bit 0 latches"
        // behavior at the logical level.
        controller_.set_strobe((value & 0x01) != 0);
        return;
    }
    if (address >= 0x6000 && address < 0x8000) {
        cart_.prg_ram_write(address, value);
        return;
    }
    if (address < 0x8000) {
        return;
    }
    // Mapper register space: only mapper 1 acts on this; mapper 0 ignores.
    cart_.write_prg(address, value);
}

}  // namespace bluenes
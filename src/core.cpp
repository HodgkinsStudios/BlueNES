#include "bluenes/core.hpp"
#include "bluenes/trace.hpp"
#include "bluenes/battery_store.hpp"
#include "bluenes/rom_image.hpp"
#include "bluenes/save_state_file.hpp"
#include "bluenes/save_state_io.hpp"
#include <utility>

namespace bluenes {

namespace {

constexpr std::uint64_t kDotsPerFrame = 89342;

}  // namespace

namespace {

// NTSC frame counter thresholds in CPU cycles since the active sequence
// began. 4-step: IRQ asserted at 29828, 29829, 29830; sequence length 29830.
// 5-step: no IRQ; sequence length 37282.
constexpr std::uint64_t kFc4IrqFirst = 29828;
constexpr std::uint64_t kFc4IrqLast  = 29830;
constexpr std::uint64_t kFc4End      = 29830;
constexpr std::uint64_t kFc5End      = 37282;

}  // namespace

void Apu::reset() {
    cycles_ = 0;
    active_mode5_ = false;
    pending_mode5_ = false;
    irq_inhibit_ = false;
    frame_irq_flag_ = false;
    pending_reset_ = false;
    reset_delay_ = 0;
    phase_ = 0;
}

void Apu::tick() {
    ++cycles_;
    // During a scheduled reset delay, the OLD active sequence keeps
    // advancing. This matches the documented behavior that the frame
    // counter does not stop while the reset settles.
    if (pending_reset_) {
        // The old phase still ticks; the "last" IRQ edge of a 4-step
        // sequence that lands during the delay still asserts.
        ++phase_;
        if (!active_mode5_ &&
            !irq_inhibit_ &&
            phase_ >= kFc4IrqFirst && phase_ <= kFc4IrqLast) {
            frame_irq_flag_ = true;
        }
        const std::uint64_t end = active_mode5_ ? kFc5End : kFc4End;
        if (phase_ >= end) {
            phase_ = 0;
        }
        if (reset_delay_ > 0) {
            --reset_delay_;
            if (reset_delay_ == 0) {
                // Fire the pending reset: active mode becomes pending mode,
                // phase restarts at 0, delay ends.
                active_mode5_ = pending_mode5_;
                pending_reset_ = false;
                phase_ = 0;
            }
        }
        return;
    }
    ++phase_;
    if (!active_mode5_ &&
        !irq_inhibit_ &&
        phase_ >= kFc4IrqFirst && phase_ <= kFc4IrqLast) {
        frame_irq_flag_ = true;
    }
    const std::uint64_t end = active_mode5_ ? kFc5End : kFc4End;
    if (phase_ >= end) {
        phase_ = 0;
    }
}

void Apu::write_4017(std::uint8_t value) {
    const bool new_mode5 = (value & 0x80) != 0;
    const bool new_inhibit = (value & 0x40) != 0;
    // Inhibit is set/cleared immediately; setting it clears a latched IRQ.
    irq_inhibit_ = new_inhibit;
    if (new_inhibit) {
        frame_irq_flag_ = false;
    }
    // Mode change is scheduled: the old phase continues for the delay, then
    // the new mode becomes active. The delay is 3 or 4 CPU cycles; parity
    // chosen from the current cycle count: an even cycles_ value gives the
    // 4-cycle hold, an odd value the 3-cycle hold. This is deterministic and
    // independent of any hidden phase in the CPU bus.
    const std::uint8_t delay = ((cycles_ & 1u) == 0u) ? 4u : 3u;
    pending_mode5_ = new_mode5;
    pending_reset_ = true;
    reset_delay_ = delay;
}

std::uint8_t Apu::read_4015() {
    std::uint8_t v = 0;
    if (frame_irq_flag_) v |= 0x40;
    frame_irq_flag_ = false;
    return v;
}

bool Apu::frame_irq() const {
    return frame_irq_flag_ && !irq_inhibit_;
}

Core::Core() : ppu_(cartridge_), bus_(cartridge_, controller_, ppu_, &dma_), battery_store_(BatteryStore::default_root()) {
    cpu_.attach(
        [this](std::uint16_t a) {
            std::uint8_t v;
            if (a == 0x4015) {
                // APU status drives bits 6 (frame IRQ) and bits 4..0
                // (DMC/length counters, currently unimplemented and read
                // as 0). Bit 5 is not driven by the APU and comes from the
                // prior open bus. The mixed byte is what the CPU sees, but
                // a $4015 read does not update the open-bus latch.
                const std::uint8_t status = apu_.read_4015();
                const std::uint8_t driven = static_cast<std::uint8_t>(status & 0xDF);  // all but bit 5 driven
                v = static_cast<std::uint8_t>(driven | (bus_.open_bus() & 0x20));
            } else {
                v = bus_.read(a);
            }
            if (read_trace_.enabled()) {
                const bool is_2002 = (a >= 0x2000 && a < 0x4000 && (a & 7) == 2);
                const bool is_4015 = (a == 0x4015);
                if (is_2002 || is_4015) {
                    read_trace_.on_read(a, v, current_opcode_pc_,
                                        cpu_.cycles(), ppu_frames_,
                                        ppu_dots_this_frame_);
                }
            }
            return v;
        },
        [this](std::uint16_t a, std::uint8_t v) {
            if (a == 0x4017) {
                apu_.write_4017(v);
                bus_.write(a, v);   // ignored by Bus, but drives the open-bus latch
                return;
            }
            bus_.write(a, v);
        });
    bus_.set_cpu_cycle_hook(&cpu_);
    bus_.set_trace(&trace_);
    cpu_.set_rmw_second_write_callback([this](bool pending) { cartridge_.mmc1().set_rmw_pending(pending); });
}

const char* Core::version() { return "0.5.0-pass2c2-oam"; }

void Core::reset() {
    apu_.reset();
    cartridge_.reset();
    controller_.reset();
    ppu_.reset();
    dma_ = Dma();
    bus_.reset();
    cpu_.reset();
    ppu_dots_this_frame_ = 0;
    ppu_frames_ = 0;
}

void Core::step_ppu_dots(int dots) {
    for (int i = 0; i < dots; ++i) {
        const bool boundary = ppu_.tick();
        ++ppu_dots_this_frame_;
        if (ppu_.take_nmi_event()) {
            cpu_.set_nmi_line(true);
            cpu_.set_nmi_line(false);
        }
        if (boundary) {
            ++ppu_frames_;
            ppu_dots_this_frame_ = 0;
        }
    }
    // APU ticking is driven by the callers (one tick per CPU cycle, not per
    // PPU dot), so step_ppu_dots no longer advances the APU.
}

void Core::service_nmi() {}

bool Core::enable_trace(const char* path, bool verbose) {
    return trace_.enable(path, verbose);
}
void Core::disable_trace() { trace_.disable(); }
bool Core::open_read_trace(const std::string& path) {
    return read_trace_.open(path);
}

void Core::close_read_trace() {
    read_trace_.close();
}

BatteryStore::Status Core::battery_last_status() const { return battery_last_status_; }
const std::string& Core::battery_last_error() const { return battery_last_error_; }
bool Core::battery_blocked() const { return battery_blocked_; }

void Core::set_battery_root(const std::string& root) {
    battery_store_ = BatteryStore(root);
}

BatteryStore::Status Core::save_current_battery() {
    if (battery_key_.empty()) return BatteryStore::Status::kOk;
    if (!cartridge_.has_battery() || !cartridge_.has_prg_ram()) {
        return BatteryStore::Status::kOk;
    }
    if (battery_blocked_) return battery_last_status_;
    std::string err;
    const auto st = battery_store_.save(battery_key_, cartridge_.battery_ram(), &err);
    battery_last_status_ = st;
    battery_last_error_ = err;
    return st;
}

void Core::load_new_battery() {
    battery_key_.clear();
    battery_blocked_ = false;
    if (!cartridge_.has_battery() || !cartridge_.has_prg_ram()) {
        battery_last_status_ = BatteryStore::Status::kOk;
        battery_last_error_.clear();
        return;
    }
    battery_key_ = BatteryStore::key_for_prg(cartridge_.prg_image());
    // Fresh battery cartridge: zero the RAM before attempting a load, so a
    // missing save file leaves a clean cartridge.
    std::vector<std::uint8_t>& ram = cartridge_.battery_ram();
    for (auto& b : ram) b = 0;
    std::string err;
    const auto st = battery_store_.load(battery_key_, ram, &err);
    battery_last_status_ = st;
    battery_last_error_ = err;
    if (st == BatteryStore::Status::kBadSize ||
        st == BatteryStore::Status::kIoError) {
        // Do not silently accept mismatched or unreadable data; leave RAM
        // zeroed and block future saves until a new ROM is loaded.
        for (auto& b : ram) b = 0;
        battery_blocked_ = true;
    }
}

BatteryStore::Status Core::flush_battery() {
    save_current_battery();
    return battery_last_status_;
}

void Core::run_frame() {
    // Keyed to the PPU frame counter at entry; returns as soon as the counter
    // has advanced by one. Each CPU instruction and each DMA stall advances
    // the PPU by the full delta*3 dots without clipping at the frame
    // boundary — excess dots roll into the next frame's ppu_dots_this_frame_.
    const std::uint64_t start_frames = ppu_frames_;
    while (ppu_frames_ == start_frames) {
        if (dma_.active()) {
            dma_.consume(1, bus_, ppu_.oam());
            apu_.tick();
            cpu_.set_irq_line(apu_.frame_irq());
            step_ppu_dots(3);
            continue;
        }

        const std::uint64_t before = cpu_.cycles();
        if (!cpu_.halted()) {
            const std::uint16_t pc_before = cpu_.registers().pc;
            current_opcode_pc_ = pc_before;
            cpu_.step();
            if (trace_.enabled()) trace_.on_cpu_step(pc_before);
        }
        const std::uint64_t used = cpu_.cycles() - before;

        if (used == 0) {
            // CPU halted with no DMA: advance the remaining dots to the
            // next frame boundary in one step so we do not spin.
            const std::uint64_t dots_to_frame_end =
                (ppu_frames_ == start_frames)
                    ? (kDotsPerFrame - ppu_dots_this_frame_)
                    : 0u;
            if (dots_to_frame_end > 0) {
                step_ppu_dots(static_cast<int>(dots_to_frame_end));
            }
            continue;
        }

        for (std::uint64_t i = 0; i < used; ++i) apu_.tick();
        cpu_.set_irq_line(apu_.frame_irq());
        step_ppu_dots(static_cast<int>(used * 3));
    }
    if (trace_.enabled()) {
        trace_.on_frame(cpu_.cycles(), kDotsPerFrame);
    }
}

std::uint64_t Core::run_cpu_cycles(std::uint64_t cpu_cycles) {
    std::uint64_t used = 0;
    while (used < cpu_cycles) {
        if (dma_.active()) {
            dma_.consume(1, bus_, ppu_.oam());
            used += 1;
            apu_.tick();
            cpu_.set_irq_line(apu_.frame_irq());
            step_ppu_dots(3);
            continue;
        }
        if (cpu_.halted()) break;
        const std::uint64_t before = cpu_.cycles();
        cpu_.step();
        const std::uint64_t delta = cpu_.cycles() - before;
        if (delta == 0) break;
        used += delta;
        for (std::uint64_t i = 0; i < delta; ++i) apu_.tick();
        cpu_.set_irq_line(apu_.frame_irq());
        step_ppu_dots(static_cast<int>(delta * 3));
    }
    return used;
}

bool Core::load_rom_file(const std::string& path, std::string* error) {
    // Read and parse the new image first. If either fails, the previously
    // loaded cartridge, its PRG RAM, and its battery key are untouched.
    std::vector<std::uint8_t> bytes;
    if (!read_file(path, bytes, error)) {
        return false;
    }
    RomImage image;
    if (!parse_ines(bytes, image, error)) {
        return false;
    }

    // Build a candidate Cartridge from the already-parsed bytes. If the
    // candidate cannot load, leave the existing cartridge untouched.
    Cartridge candidate;
    if (!candidate.load_rom(bytes, error)) {
        return false;
    }

    // Flush the old cartridge's battery RAM before swapping. If the old
    // cartridge has a battery and the flush fails, report the failure and
    // do not swap — the old cartridge stays loaded so the operator can
    // recover or retry.
    if (!battery_key_.empty()) {
        const auto flush_status = save_current_battery();
        if (flush_status != BatteryStore::Status::kOk) {
            if (error) {
                *error = "previous battery save failed: " + battery_last_error_;
            }
            return false;
        }
    }

    // Commit: move the candidate into the existing Cartridge object. The
    // Bus and Ppu hold Cartridge& references to cartridge_, so assigning
    // into it (not replacing it) keeps those references valid. Cartridge
    // owns its Mmc1 by value; move-assignment moves it along with prg_,
    // chr_, and prg_ram_.
    cartridge_ = std::move(candidate);

    // Identity of the newly loaded ROM is derived from the same bytes that
    // were just parsed and committed, not re-read from the path.
    state_rom_key_ = derive_state_key_from_rom_file(bytes.data(), bytes.size());

    // Reset the battery state and attempt to load the new cartridge's save.
    battery_key_.clear();
    battery_blocked_ = false;
    battery_last_error_.clear();
    battery_last_status_ = BatteryStore::Status::kOk;

    rom_path_ = path;
    load_new_battery();
    return true;
}

const std::string& Core::rom_path() const { return rom_path_; }

std::uint64_t Core::cpu_cycles() const { return cpu_.cycles(); }
std::uint64_t Core::ppu_frames() const { return ppu_frames_; }

Cartridge& Core::cartridge() { return cartridge_; }
const Cartridge& Core::cartridge() const { return cartridge_; }
Controller& Core::controller() { return controller_; }
const Controller& Core::controller() const { return controller_; }
void Core::set_pad_mask(std::uint8_t mask) {
    controller_.clear_buttons();
    for (int b = 0; b < 8; ++b) {
        if (mask & (1u << b)) {
            controller_.set_button(static_cast<Controller::Button>(b), true);
        }
    }
}
Bus& Core::bus() { return bus_; }
const Bus& Core::bus() const { return bus_; }
Cpu& Core::cpu() { return cpu_; }
const Cpu& Core::cpu() const { return cpu_; }
Ppu& Core::ppu() { return ppu_; }
const Ppu& Core::ppu() const { return ppu_; }
Dma& Core::dma() { return dma_; }
const Dma& Core::dma() const { return dma_; }

}  // namespace bluenes
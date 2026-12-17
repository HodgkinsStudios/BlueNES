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
// APU length counter load table, indexed by bits 7-3 of $4003/$4007/$400B/
// $400F. Standard NTSC table from the NESdev APU length counter page.
constexpr std::uint8_t kLengthTable[32] = {
    10, 254, 20,  2, 40,  4, 80,  6, 160,  8, 60, 10, 14, 12, 26, 14,
    12,  16, 24, 18, 48, 20, 96, 22, 192, 24, 72, 26, 16, 28, 32, 30
};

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
    for (int i = 0; i < 4; ++i) len_[i] = 0;
    len_enable_ = 0;
    len_halt_ = 0;
    pulse1_ = PulseChannel{};
    pulse2_ = PulseChannel{};
    // Reset clears channel/mixer state but preserves the audio-enabled
    // setting: a GUI that has already opened the audio device should not
    // have to re-enable output on ROM reset.
    mixer_.reset();
}

void Apu::tick() {
    ++cycles_;
    ++phase_;
    // Quarter-frame events. These are the clock points where the pulse
    // envelope advances (7457, 14913, 22371, and 29829 in 4-step or 37281
    // in 5-step). Half-frame length clocks are at 14913 and 29829/37281.
    bool quarter_event = false;
    if (phase_ == 7457u || phase_ == 14913u || phase_ == 22371u ||
        (!active_mode5_ && phase_ == 29829u) ||
        ( active_mode5_ && phase_ == 37281u)) {
        quarter_event = true;
    }
    bool half_event = false;
    if (phase_ == 14913u) half_event = true;
    if (!active_mode5_ && phase_ == 29829u) half_event = true;
    if ( active_mode5_ && phase_ == 37281u) half_event = true;

    if (!active_mode5_ && !irq_inhibit_ &&
        phase_ >= kFc4IrqFirst && phase_ <= kFc4IrqLast) {
        frame_irq_flag_ = true;
    }
    const std::uint64_t end = active_mode5_ ? kFc5End : kFc4End;
    if (phase_ >= end) {
        phase_ = 0;
    }

    if (pending_reset_) {
        if (reset_delay_ > 0) {
            --reset_delay_;
            if (reset_delay_ == 0) {
                active_mode5_ = pending_mode5_;
                pending_reset_ = false;
                phase_ = 0;
                if (active_mode5_) {
                    half_event = true;
                    quarter_event = true;
                }
            }
        } else {
            active_mode5_ = pending_mode5_;
            pending_reset_ = false;
            phase_ = 0;
            if (active_mode5_) {
                half_event = true;
                quarter_event = true;
            }
        }
    }

    if (half_event) {
        apu_length_half_clock();
    }
    // Keep pulse length gates in sync with the shared length counters. The
    // pulse module does not own length; `active` is derived from len_[n].
    pulse1_.active = (len_[0] != 0);
    pulse2_.active = (len_[1] != 0);

    if (quarter_event) {
        mixer_.quarter_frame(pulse1_, pulse2_);
    }
    // Per-CPU-cycle sequencer/timer advance, and (when output is enabled)
    // PCM accumulator and ring write. Mixer gates emission on its own
    // output_enabled_ flag; guest state always advances.
    mixer_.tick(pulse1_, pulse2_);
}

void Apu::apu_length_half_clock() {
    for (int i = 0; i < 4; ++i) {
        if (len_halt_ & (1u << i)) continue;
        if (len_[i] > 0) --len_[i];
    }
}

void Apu::write_audio_register(std::uint16_t address, std::uint8_t value) {
    switch (address) {
        case 0x4000:  // pulse 1 control
            if (value & 0x20) len_halt_ |= 0x01; else len_halt_ &= ~0x01;
            pulse1_.duty = static_cast<std::uint8_t>((value >> 6) & 0x03);
            pulse1_.length_halt = (value & 0x20) != 0;
            pulse1_.const_volume = (value & 0x10) != 0;
            pulse1_.volume = static_cast<std::uint8_t>(value & 0x0F);
            pulse1_.env_loop = (value & 0x20) != 0;
            break;
        case 0x4001:  // pulse 1 sweep: stored, not applied in A1
            break;
        case 0x4002:  // pulse 1 timer low
            pulse1_.period = static_cast<std::uint16_t>(
                (pulse1_.period & 0x0700u) | value);
            break;
        case 0x4003:  // pulse 1 length load + timer high + envelope restart
            if (len_enable_ & 0x01) len_[0] = kLengthTable[(value >> 3) & 0x1F];
            pulse1_.period = static_cast<std::uint16_t>(
                (pulse1_.period & 0x00FFu) | ((value & 0x07u) << 8));
            pulse1_.env_start = true;
            pulse1_.phase = 0;  // duty sequencer phase reset on length load
            break;
        case 0x4004:  // pulse 2 control
            if (value & 0x20) len_halt_ |= 0x02; else len_halt_ &= ~0x02;
            pulse2_.duty = static_cast<std::uint8_t>((value >> 6) & 0x03);
            pulse2_.length_halt = (value & 0x20) != 0;
            pulse2_.const_volume = (value & 0x10) != 0;
            pulse2_.volume = static_cast<std::uint8_t>(value & 0x0F);
            pulse2_.env_loop = (value & 0x20) != 0;
            break;
        case 0x4005:  // pulse 2 sweep: stored, not applied in A1
            break;
        case 0x4006:  // pulse 2 timer low
            pulse2_.period = static_cast<std::uint16_t>(
                (pulse2_.period & 0x0700u) | value);
            break;
        case 0x4007:  // pulse 2 length load + timer high + envelope restart
            if (len_enable_ & 0x02) len_[1] = kLengthTable[(value >> 3) & 0x1F];
            pulse2_.period = static_cast<std::uint16_t>(
                (pulse2_.period & 0x00FFu) | ((value & 0x07u) << 8));
            pulse2_.env_start = true;
            pulse2_.phase = 0;
            break;
        case 0x4008:  // triangle linear counter halt bit only
            if (value & 0x80) len_halt_ |= 0x04; else len_halt_ &= ~0x04;
            break;
        case 0x400B:  // triangle length load
            if (len_enable_ & 0x04) len_[2] = kLengthTable[(value >> 3) & 0x1F];
            break;
        case 0x400C:  // noise control: halt bit only
            if (value & 0x20) len_halt_ |= 0x08; else len_halt_ &= ~0x08;
            break;
        case 0x400F:  // noise length load
            if (len_enable_ & 0x08) len_[3] = kLengthTable[(value >> 3) & 0x1F];
            break;
        case 0x4015: {
            const std::uint8_t old_en = len_enable_;
            const std::uint8_t new_en = static_cast<std::uint8_t>(value & 0x0F);
            for (int i = 0; i < 4; ++i) {
                const bool was = (old_en & (1u << i)) != 0;
                const bool now = (new_en & (1u << i)) != 0;
                if (was && !now) len_[i] = 0;
            }
            len_enable_ = new_en;
            break;
        }
        default:
            break;
    }
}

void Apu::enable_audio(bool on) { mixer_.enable_output(on); }
bool Apu::audio_enabled() const { return mixer_.output_enabled(); }
int Apu::drain_audio(std::int16_t* out, int max_samples) {
    return mixer_.drain(out, max_samples);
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
    // Bits 0-3: length counter active (counter > 0) for each channel.
    for (int i = 0; i < 4; ++i) {
        if (len_[i] > 0) v |= static_cast<std::uint8_t>(1u << i);
    }
    // Bit 6: frame IRQ flag, cleared on this read (ack).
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
            // Audio registers: let the APU update its own state (length
            // counters, halt bits) before the bus sees the write; the bus
            // write is not skipped, so open-bus latch and any other Bus
            // behavior still happen.
            if ((a >= 0x4000 && a <= 0x4013) || a == 0x4015) {
                apu_.write_audio_register(a, v);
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
void Core::enable_audio(bool on) { apu_.enable_audio(on); }
bool Core::audio_enabled() const { return apu_.audio_enabled(); }
int Core::drain_audio(std::int16_t* out, int max_samples) {
    return apu_.drain_audio(out, max_samples);
}

}  // namespace bluenes
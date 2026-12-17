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
    ack_pending_ = false;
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
    triangle_ = TriangleChannel{};
    noise_ = NoiseChannel{};
    // Reset clears channel/mixer state but preserves the audio-enabled
    // setting: a GUI that has already opened the audio device should not
    // have to re-enable output on ROM reset.
    mixer_.reset();
}

void Apu::tick() {
    ++cycles_;
    ++phase_;
    // Deferred-ack experiment: clear a pending ACK when the hardware cycle
    // enters a "get" phase. The get phase is a free-running parity of the
    // APU's own cycles_ (not the CPU's reads or cycles). Chosen convention:
    // even cycles_ are get. This runs BEFORE the natural IRQ-window assert
    // below so a reassertion on the same beat can set the flag again (the
    // pending ACK is cleared, then the IRQ window immediately re-sets the
    // flag if this beat is in the window). Result: on a get beat the flag
    // can go pending->cleared->set in the same tick, which matches the
    // "cleared at the next get, re-asserted if still in the window"
    // behavior.
    if (deferred_ack_enabled_ && ack_pending_ &&
        (((cycles_ & 1u) == 0u) == get_on_even_)) {
        ack_pending_ = false;
        frame_irq_flag_ = false;
    }
    // Natural half/quarter events.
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
        pulse1_.half_frame(true);
        pulse2_.half_frame(false);
    }
    pulse1_.active = (len_[0] != 0);
    pulse2_.active = (len_[1] != 0);
    if (quarter_event) {
        mixer_.quarter_frame(pulse1_, pulse2_);
        triangle_.quarter_frame();
        noise_.quarter_frame();
    }
    triangle_.tick(len_[2] != 0);
    noise_.tick();
    mixer_.tick(pulse1_, pulse2_, triangle_.output(), noise_.output(len_[3] != 0));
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
        case 0x4001:
            pulse1_.sweep = value;
            pulse1_.sweep_reload = true;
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
        case 0x4005:
            pulse2_.sweep = value;
            pulse2_.sweep_reload = true;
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
        case 0x4008:
            if (value & 0x80) len_halt_ |= 0x04; else len_halt_ &= ~0x04;
            triangle_.control = (value & 0x80u) != 0;
            triangle_.reload_value = value & 0x7Fu;
            break;
        case 0x400A:
            triangle_.period = static_cast<std::uint16_t>((triangle_.period & 0x700u) | value);
            break;
        case 0x400B:
            if (len_enable_ & 0x04) len_[2] = kLengthTable[(value >> 3) & 0x1F];
            triangle_.period = static_cast<std::uint16_t>((triangle_.period & 0xFFu) |
                                                          ((value & 7u) << 8));
            triangle_.reload = true;
            break;
        case 0x400C:
            if (value & 0x20) len_halt_ |= 0x08; else len_halt_ &= ~0x08;
            noise_.length_halt = (value & 0x20u) != 0;
            noise_.const_volume = (value & 0x10u) != 0;
            noise_.volume = value & 0x0Fu;
            break;
        case 0x400E:
            noise_.short_mode = (value & 0x80u) != 0;
            noise_.rate = value & 0x0Fu;
            break;
        case 0x400F:
            if (len_enable_ & 0x08) len_[3] = kLengthTable[(value >> 3) & 0x1F];
            noise_.env_start = true;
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
    // Deferred-ack experiment: writing $4017 with the IRQ-inhibit bit set
    // clears any pending deferred ACK (matching hardware: inhibit acks the
    // frame IRQ). This is an additional clear alongside the immediate
    // irq_inhibit_ handling; the pending ACK is also cleared so a later get
    // does not attempt to clear an already-acked flag.
    if (deferred_ack_enabled_ && (value & 0x40u) != 0) {
        ack_pending_ = false;
    }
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

std::uint8_t Apu::peek_status() const {
    std::uint8_t v = 0;
    for (int i = 0; i < 4; ++i) {
        if (len_[i] > 0) v |= static_cast<std::uint8_t>(1u << i);
    }
    if (frame_irq_flag_) v |= 0x40;
    // Inhibited-window status indication: during the two-cycle window at
    // sequencer phases kFc4IrqFirst and kFc4IrqFirst + 1, with the 4-step
    // mode active and inhibit set, the $4015-visible bit 6 is presented as
    // set even though the real latched flag is clear. The pin is not driven
    // by this indication (frame_irq() reads only the latch).
    if (!active_mode5_ && irq_inhibit_ &&
        (phase_ == kFc4IrqFirst || phase_ == kFc4IrqFirst + 1)) {
        v |= 0x40;
    }
    return v;
}

std::uint8_t Apu::read_4015() {
    std::uint8_t v = peek_status();
    if (deferred_ack_enabled_) {
        // Deferred mode: if the REAL latched flag is set, schedule the
        // pending ACK. The combinational inhibited-window bit does not
        // schedule an ACK (the latch is clear), so the pin stays quiet.
        if (frame_irq_flag_) ack_pending_ = true;
        // The latch is not cleared here; it clears at the next get beat.
    } else {
        // Legacy immediate-ACK fallback, preserved for the ROM-free tests
        // that disable deferred mode. Reads clear the real latch as before,
        // regardless of the combinational inhibited-window indication.
        frame_irq_flag_ = false;
    }
    return v;
}

void Apu::set_deferred_ack_enabled(bool on) {
    deferred_ack_enabled_ = on;
    ack_pending_ = false;
}

bool Apu::deferred_ack_enabled() const { return deferred_ack_enabled_; }

std::uint64_t Apu::cycles() const { return cycles_; }
bool Apu::frame_irq() const {
    return frame_irq_flag_ && !irq_inhibit_;
}

Core::Core() : ppu_(cartridge_), bus_(cartridge_, controller_, ppu_, &dma_), battery_store_(BatteryStore::default_root()) {
    cpu_.attach(
        [this](std::uint16_t a) {
            if (timing_experiment_enabled_ && in_step_window_) {
                apu_.tick();
                ++access_count_this_step_;
            }
            std::uint8_t v;
            if (a == 0x4015) {
                const std::uint8_t status = apu_.read_4015();
                const std::uint8_t driven = static_cast<std::uint8_t>(status & 0xDF);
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
            if (timing_experiment_enabled_ && in_step_window_) {
                apu_.tick();
                ++access_count_this_step_;
            }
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
            // $4014: pass the APU's actual cycle as the DMA alignment
            // timestamp only when the timing experiment is active inside a
            // CPU step window. Otherwise the default two-argument path runs
            // unchanged.
            if (a == 0x4014 && timing_experiment_enabled_ && in_step_window_) {
                bus_.write(a, v, /*use_timestamp=*/true, apu_.cycles());
            } else {
                bus_.write(a, v);
            }
        });
    // Per-CPU-callback APU tick and deferred $4015 acknowledge are always
    // enabled in normal execution. The per-instruction callbacks tick the
    // APU once per bus access; in_step_window_ protects the reset vector
    // read. No environment or runtime option exposes these; there is no
    // ROM-specific branch.
    timing_experiment_enabled_ = true;
    apu_.set_deferred_ack_enabled(true);
    bus_.set_cpu_cycle_hook(&cpu_);
    bus_.set_trace(&trace_);
    cpu_.set_rmw_second_write_callback([this](bool pending) { cartridge_.mmc1().set_rmw_pending(pending); });
}

const char* Core::version() { return "0.5.0-pass2c2-oam"; }

void Core::reset() {
    // The CPU's reset() reads the vector through the read callback; the
    // experiment ticks the APU there but the counter must be cleared so
    // the first real instruction starts at zero accesses counted.
    access_count_this_step_ = 0;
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
            access_count_this_step_ = 0;
            in_step_window_ = true;
            cpu_.step();
            in_step_window_ = false;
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

        if (timing_experiment_enabled_) {
            // Tick the remaining cycles only; the accesses above already
            // ticked one apu_ clock each. Total ticks for this instruction
            // still equal `used`, so apu_.cycles() progression is the same
            // as CP033; only the intra-instruction placement differs.
            const std::uint64_t already = static_cast<std::uint64_t>(access_count_this_step_);
            const std::uint64_t remaining = (used > already) ? (used - already) : 0;
            for (std::uint64_t i = 0; i < remaining; ++i) apu_.tick();
            access_count_this_step_ = 0;
        } else {
            for (std::uint64_t i = 0; i < used; ++i) apu_.tick();
        }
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
        access_count_this_step_ = 0;
        const std::uint64_t before = cpu_.cycles();
        in_step_window_ = true;
        cpu_.step();
        in_step_window_ = false;
        const std::uint64_t delta = cpu_.cycles() - before;
        if (delta == 0) break;
        used += delta;
        if (timing_experiment_enabled_) {
            const std::uint64_t already = static_cast<std::uint64_t>(access_count_this_step_);
            const std::uint64_t remaining = (delta > already) ? (delta - already) : 0;
            for (std::uint64_t i = 0; i < remaining; ++i) apu_.tick();
            access_count_this_step_ = 0;
        } else {
            for (std::uint64_t i = 0; i < delta; ++i) apu_.tick();
        }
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
void Core::set_timing_experiment(bool on) {
    timing_experiment_enabled_ = on;
    // The deferred-ACK experiment follows the same toggle; it is off when
    // the timing experiment is off, so the CP033 baseline is preserved.
    apu_.set_deferred_ack_enabled(on);
}
bool Core::timing_experiment() const { return timing_experiment_enabled_; }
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
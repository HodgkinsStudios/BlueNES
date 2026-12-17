#ifndef BLUENES_CORE_HPP
#define BLUENES_CORE_HPP

#include <cstdint>
#include <string>

#include "bluenes/bus.hpp"
#include "bluenes/cartridge.hpp"
#include "bluenes/controller.hpp"
#include "bluenes/cpu.hpp"
#include "bluenes/dma.hpp"
#include "bluenes/trace.hpp"
#include "bluenes/read_trace.hpp"
#include "bluenes/ppu.hpp"
#include "bluenes/battery_store.hpp"
#include "bluenes/save_state_file.hpp"
#include "bluenes/apu_channels.hpp"

namespace bluenes {

class ByteWriter;
class ByteReader;


class Apu {
public:
    void reset();
    void tick();

    // NTSC APU frame counter (no audio; frame IRQ source only).
    // $4017 write: bit 7 mode (0 = 4-step, 1 = 5-step), bit 6 IRQ inhibit.
    // $4015 read: bit 6 reports the frame IRQ flag; read clears it.
    void write_4017(std::uint8_t value);
    // Audio register writes ($4000-$4003, $4004-$4007, $4008-$400B,
    // $400C-$400F, $4015). Only the length-counter state is modeled in this
    // pass; envelope/sweep/period/linear-counter and audio output are not.
    void write_audio_register(std::uint16_t address, std::uint8_t value);
    // Audio output toggle and PCM drain for the GUI. When disabled (default),
    // PulseMixer::tick still advances channel state but emits nothing and
    // does not write to the ring; guest timing is unaffected.
    void enable_audio(bool on);
    bool audio_enabled() const;
    int drain_audio(std::int16_t* out, int max_samples);
    std::uint8_t read_4015();
    // Combinational $4015-visible status without side effects: same bits as
    // read_4015() would report, but no ACK scheduling and no flag clear.
    // Used by the CPU read hook to distinguish the inhibited-window status
    // pulse from a read that acknowledges a real latched flag.
    std::uint8_t peek_status() const;
    std::uint64_t cycles() const;
    bool frame_irq() const;
    // Test-only deferred-ack controls.
    void set_deferred_ack_enabled(bool on);
    bool deferred_ack_enabled() const;

    bool serialize(class ByteWriter& w) const;
    bool deserialize(class ByteReader& r, std::string* error);
private:
    std::uint64_t cycles_ = 0;

    // Frame counter state. Independent of cycles_ so that a future second
    // IRQ source composes outside this class without sharing the counter.
    bool active_mode5_ = false;     // currently running mode
    bool pending_mode5_ = false;    // mode that becomes active after reset
    bool irq_inhibit_ = false;      // $4017 bit 6, persistent until rewritten
    bool frame_irq_flag_ = false;   // latched frame IRQ (cleared by $4015 read
                                    // or by a $4017 write with inhibit set)
    // Deferred-ack experiment (timing-ON only). A $4015 read that observes
    // the frame IRQ sets ack_pending_. The pending ACK clears on the next
    // APU hardware "get" phase, determined by the APU's own cycles_ parity
    // (not by CPU read callbacks, not by Cpu::cycles_). Off by default; the
    // CP033 immediate-ack behavior is preserved when off.
    bool deferred_ack_enabled_ = false;
    bool ack_pending_ = false;
    // Chosen get-phase convention: even APU cycles are "get". This is a
    // free-running phase determined by cycles_ parity; it alternates every
    // device beat regardless of what the CPU is doing.
    bool get_on_even_ = true;
    bool pending_reset_ = false;    // a mode-change reset is scheduled
    std::uint8_t reset_delay_ = 0;  // cycles remaining in the 3/4-cycle delay
    std::uint64_t phase_ = 0;
    // Length counters: four channels in order pulse1, pulse2, triangle, noise.
    // Each counter holds the 8-bit length value; bit in len_enable_ gates
    // whether writes to $4003/$4007/$400B/$400F load the counter and whether
    // $4015 bit n reports it; bit in len_halt_ freezes decrement.
    // Half-frame length clock: decrement every non-halted counter that is
    // non-zero. Called by tick() at the half-frame phase points.
    void apu_length_half_clock();
    std::uint8_t len_[4] = {0, 0, 0, 0};
    std::uint8_t len_enable_ = 0;   // bits 0..3 -> channels
    std::uint8_t len_halt_ = 0;     // bits 0..3 -> channels (halt flag)       // CPU cycles since the active sequence began
    // Pulse channels and mixer (audio stage A1). Triangle/noise/sweep/DMC
    // not implemented yet; length gating uses len_[0] and len_[1].
    PulseChannel pulse1_;
    PulseChannel pulse2_;
    PulseMixer  mixer_;
};

class Core {
public:
    Core();

    static const char* version();

    void reset();

    void run_frame();

    std::uint64_t run_cpu_cycles(std::uint64_t cpu_cycles);

    bool load_rom_file(const std::string& path, std::string* error);

    const std::string& rom_path() const;
    // Battery persistence state. Exposed so the CLI can print warnings and
    // so tests can assert observable status.
    BatteryStore::Status battery_last_status() const;
    const std::string& battery_last_error() const;
    bool battery_blocked() const;

    // Flush battery RAM to disk if a battery cartridge is loaded and the
    // load was not blocked by a mismatched existing file. Intended for
    // normal quit; the CLI calls it before returning 0.
    BatteryStore::Status flush_battery();

    // Configure the save root. Tests inject a temp directory; production
    // uses BatteryStore::default_root() automatically in the constructor.
    void set_battery_root(const std::string& root);

    std::uint64_t cpu_cycles() const;
    std::uint64_t ppu_frames() const;

    Cartridge& cartridge();
    const Cartridge& cartridge() const;
    Controller& controller();
    const Controller& controller() const;
    // Apply a pad bitmask to the standard controller. Bit order matches
    // Controller::Button: A=0x01, B=0x02, Select=0x04, Start=0x08,
    // Up=0x10, Down=0x20, Left=0x40, Right=0x80.
    void set_pad_mask(std::uint8_t mask);
    Bus& bus();
    const Bus& bus() const;
    Cpu& cpu();
    const Cpu& cpu() const;
    Ppu& ppu();
    const Ppu& ppu() const;
    Dma& dma();
    // Audio controls for the GUI. Off by default; headless does not call
    // these and pays no audio cost. enable_audio(true) opens the mixer's
    // PCM path; drain_audio pulls up to `max_samples` from the ring.
    void enable_audio(bool on);
    bool audio_enabled() const;
    // Test-only toggles for the isolated timing experiment.
    void set_timing_experiment(bool on);
    bool timing_experiment() const;
    int drain_audio(std::int16_t* out, int max_samples);
    bool enable_trace(const char* path, bool verbose = false);
    void disable_trace();
    const Dma& dma() const;

    // Save/load slot 1..4. Path is BatteryStore::default_root()/<key>.ss<N>.
    // Slot out of range -> error, no state touched.
    bool save_state(int slot, std::string* error);
    bool load_state(int slot, std::string* error);
    std::string state_rom_key() const;
    // Diagnostic: open a read trace to `path` and enable read capture.
    bool open_read_trace(const std::string& path);
    void close_read_trace();

private:
    void step_ppu_dots(int dots);
    void service_nmi();

    Apu apu_;
    // Isolated timing experiment (test only; off by default). When the flag
    // is on, the CPU read/write lambdas tick one APU CPU clock per bus
    // access BEFORE the access, and increment access_count_. The post-step
    // APU loop then only ticks the *remaining* cycles (delta - access_count_)
    // so the total apu_.tick() calls per instruction equals delta, exactly
    // as before. apu_.cycles() total per instruction is unchanged; the
    // difference is *when* within the instruction the ticks happen (before
    // a read/write vs at the end). PPU advance is unchanged.
    bool timing_experiment_enabled_ = false;
    int access_count_this_step_ = 0;
    // True while the CPU is executing an instruction (set immediately
    // before cpu_.step() and cleared immediately after). The lambdas only
    // tick the APU when this is true, so the reset vector read (which
    // happens inside cpu_.reset(), outside any step window) is not
    // counted and does not perturb the APU.
    bool in_step_window_ = false;
    Cartridge cartridge_;
    Controller controller_;
    Ppu ppu_;
    Dma dma_;
    Bus bus_;
    Cpu cpu_;

    std::uint64_t ppu_dots_this_frame_ = 0;
    std::uint64_t ppu_frames_ = 0;
    std::string rom_path_;
    // Identity of the currently loaded ROM file (16 lowercase hex chars
    // from FNV-1a-64 over the complete file bytes). Empty until a ROM loads.
    // Derived only from the exact bytes read by load_rom_file; not re-read.
    std::string state_rom_key_;
    // Read-side diagnostic (opt-in). Not part of save states.
    class ReadTrace read_trace_;
    std::uint16_t read_trace_opcode_pc_ = 0;
    // Reads observed within the current CPU instruction; the CPU read lambda
    // captures the value once per read and we record it via the trace.
    std::uint16_t current_opcode_pc_ = 0;

    // Codec helpers. Save writes chunks for the current state; load decodes
    // into scratch copies, validates fully, then commits mutable fields onto
    // the already-installed subsystems without replacing objects or hooks.
    bool encode_state_chunks(std::vector<class SaveStateChunk>& out,
                             std::string* error) const;
    bool decode_and_commit_state(const std::vector<class SaveStateChunk>& chunks,
                                 std::string* error);
    BatteryStore battery_store_;
    std::string battery_key_;
    BatteryStore::Status battery_last_status_ = BatteryStore::Status::kOk;
    std::string battery_last_error_;
    bool battery_blocked_ = false;

    BatteryStore::Status save_current_battery();
    void load_new_battery();
    Trace trace_;
};

}  // namespace bluenes

#endif  // BLUENES_CORE_HPP
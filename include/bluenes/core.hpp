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
    std::uint8_t read_4015();
    bool frame_irq() const;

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
    bool pending_reset_ = false;    // a mode-change reset is scheduled
    std::uint8_t reset_delay_ = 0;  // cycles remaining in the 3/4-cycle delay
    std::uint64_t phase_ = 0;       // CPU cycles since the active sequence began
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
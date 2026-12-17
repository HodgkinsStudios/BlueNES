#ifndef BLUENES_CPU_HPP
#define BLUENES_CPU_HPP

#include <cstdint>
#include <functional>
#include <string>

namespace bluenes {

class ByteWriter;
class ByteReader;


class Bus;

// Ricoh 2A03 CPU (6502 core with decimal mode disabled and no BCD logic).
// PASS 2B: all official opcodes, reset/NMI/IRQ, correct cycle counts for the
// implemented paths, page-crossing penalties where the 6502 applies them, and
// the JMP ($xxFF) indirect wrap quirk. Illegal opcodes halt the core with a
// controlled stop; they are not executed. Cycle-exactness is claimed only for
// the instruction paths this file implements; the table below is the source
// of truth for per-opcode timing.
class Cpu {
public:
    // A memory access callback. The CPU only ever touches memory through
    // this, so the Bus (or a test) controls every read and write.
    using ReadFn  = std::function<std::uint8_t(std::uint16_t)>;
    using WriteFn = std::function<void(std::uint16_t, std::uint8_t)>;
    // Optional callback invoked to mark the *second* (modified-value) write
    // of an RMW instruction. The CPU does not know which mapper is present;
    // the Core wires this to the cartridge so the mapper can apply its
    // adjacent-write filter. The first (original-value) write is not marked.
    void set_rmw_second_write_callback(std::function<void(bool)> cb);

    enum class Halt : std::uint8_t {
        kNone = 0,
        kIllegalOpcode,
        kBrk
    };

    Cpu();

    // Wire the CPU to memory. The callbacks must outlive the CPU's use of
    // them or be rebound first. Passing empty callbacks detaches the CPU.
    void attach(ReadFn read, WriteFn write);

    void reset();

    // Raise interrupt lines. NMI is edge-triggered; IRQ is level-triggered.
    // The lines are serviced at instruction boundaries.
    void set_nmi_line(bool asserted);
    void set_irq_line(bool asserted);

    // Execute one instruction (or the current halting state). Returns the
    // number of CPU cycles consumed by that step.
    std::uint64_t step();

    // Run until `cycles` cycles have been consumed, or until halted.
    std::uint64_t step_until(std::uint64_t cycles);

    bool halted() const;
    Halt halt_reason() const;
    const std::string& halt_detail() const;

    std::uint64_t cycles() const;

    // Registers, for tests and diagnostics. Not used by the core loop.
    struct Registers {
        std::uint8_t a = 0;
        std::uint8_t x = 0;
        std::uint8_t y = 0;
        std::uint8_t s = 0xFD;
        std::uint8_t p = 0x24;
        std::uint16_t pc = 0;
    };
    const Registers& registers() const;

public:
    // Serialization. Runtime callbacks (read_, write_, rmw_second_write_callback_)
    // are not part of the serialized state and are never assigned.
    bool serialize(class ByteWriter& w) const;
    bool deserialize(class ByteReader& r, std::string* error);

private:
    void set_pc(std::uint16_t v);
    std::uint8_t read(std::uint16_t addr);
    void write(std::uint16_t addr, std::uint8_t value);
    void push(std::uint8_t v);
    std::uint8_t pop();

    void set_flag(std::uint8_t bit, bool v);
    bool get_flag(std::uint8_t bit) const;
    void set_zn(std::uint8_t v);
    void set_nz_from(std::uint16_t v, bool high_only);

    void do_adc(std::uint8_t operand);
    void do_sbc(std::uint8_t operand);
    void do_cmp(std::uint8_t reg, std::uint8_t operand);
    void do_bit(std::uint8_t operand);
    void do_shift_store(std::uint8_t value, std::uint16_t addr);
    void set_rmw_second_write(bool pending);
    std::function<void(bool)> rmw_second_write_callback_;

    std::uint64_t step_opcode();

    ReadFn read_;
    WriteFn write_;
    Registers r_;

    bool nmi_line_ = false;
    bool irq_line_ = false;
    bool nmi_prev_ = false;
    bool nmi_pending_ = false;

    bool halted_ = false;
    Halt halt_reason_ = Halt::kNone;
    std::string halt_detail_;

    std::uint64_t cycles_ = 0;
};

}  // namespace bluenes

#endif  // BLUENES_CPU_HPP
#ifndef BLUENES_BUS_HPP
#define BLUENES_BUS_HPP

#include <cstdint>
#include <string>

namespace bluenes {

class ByteWriter;
class ByteReader;


class Cartridge;
class Controller;
class Ppu;
class Dma;
class Trace;

// CPU address bus. Routes:
//   $0000-$1FFF  2 KiB CPU RAM, mirrored every $800
//   $2000-$3FFF  PPU registers, mirrored every 8 bytes
//   $4000-$4015  APU / I/O (unimplemented)
//   $4014        OAM DMA trigger (write)
//   $4016        controller latch (write) / controller read 1 (read)
//   $4017        APU frame counter (unimplemented)
//   $8000-$FFFF  cartridge PRG space (mapper decides)
class Bus {
public:
    explicit Bus(Cartridge& cart, Controller& controller, Ppu& ppu, Dma* dma = nullptr);

    void reset();

    std::uint8_t read(std::uint16_t address);
    // The optional timestamp is used only by the $4014 branch: when
    // `use_timestamp` is true, the DMA alignment uses `timestamp` (the APU
    // cycle at the write) instead of `cpu_->cycles()`. When false (the
    // default) the existing path runs unchanged. Every other branch of
    // write() is identical to the two-argument call.
    void write(std::uint16_t address, std::uint8_t value,
               bool use_timestamp = false, std::uint64_t timestamp = 0);

    // Set by Core so $4014 writes can record the current CPU cycle parity.
    void set_cpu_cycle_hook(class Cpu* cpu);
    void set_trace(Trace* trace);
    // CPU-visible open-bus latch. Shared by CPU reads and writes and by
    // DMA (which shares Bus::write); reset to 0 by reset(). Reads of
    // unmapped/floating addresses return this byte; partial-drive registers
    // ($4016/$4017) mix driven bits over it; driven reads and all writes
    // update it.
    std::uint8_t open_bus() const;

public:
    bool serialize(class ByteWriter& w) const;
    bool deserialize(class ByteReader& r, std::string* error);

private:
    Cartridge& cart_;
    Controller& controller_;
    Ppu& ppu_;
    Dma* dma_ = nullptr;
    class Cpu* cpu_ = nullptr;
    Trace* trace_ = nullptr;

    std::uint8_t ram_[2048] = {};
    std::uint8_t open_bus_ = 0;
};

}  // namespace bluenes

#endif  // BLUENES_BUS_HPP
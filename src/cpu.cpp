#include "bluenes/cpu.hpp"

#include <array>
#include <sstream>
#include <string_view>

namespace bluenes {

namespace {

constexpr std::uint8_t kFlagC = 0x01;
constexpr std::uint8_t kFlagZ = 0x02;
constexpr std::uint8_t kFlagI = 0x04;
constexpr std::uint8_t kFlagD = 0x08;
constexpr std::uint8_t kFlagB = 0x10;
constexpr std::uint8_t kFlagU = 0x20;
constexpr std::uint8_t kFlagV = 0x40;
constexpr std::uint8_t kFlagN = 0x80;

constexpr std::uint16_t kResetVector = 0xFFFC;
constexpr std::uint16_t kNmiVector   = 0xFFFA;
constexpr std::uint16_t kIrqVector   = 0xFFFE;

// Addressing mode tags. Used to keep step_opcode() a single dispatch.
enum class Mode : std::uint8_t {
    Imp, Acc, Imm, Zp, ZpX, ZpY, Abs, AbsX, AbsY, IndX, IndY, Ind, Rel, Special
};

struct OpInfo {
    std::uint8_t opcode;
    const char* name;
    Mode mode;
    std::uint8_t base_cycles;
};

// Official opcode table. Cycles are the documented 6502 base counts; page
// crossing penalties for AbsX/AbsY/IndY read paths are applied at the
// dispatch site, not baked into this table.
constexpr OpInfo kOps[] = {
    // ADC
    {0x69,"ADC",Mode::Imm,2},{0x65,"ADC",Mode::Zp,3},{0x75,"ADC",Mode::ZpX,4},
    {0x6D,"ADC",Mode::Abs,4},{0x7D,"ADC",Mode::AbsX,4},{0x79,"ADC",Mode::AbsY,4},
    {0x61,"ADC",Mode::IndX,6},{0x71,"ADC",Mode::IndY,5},
    // AND
    {0x29,"AND",Mode::Imm,2},{0x25,"AND",Mode::Zp,3},{0x35,"AND",Mode::ZpX,4},
    {0x2D,"AND",Mode::Abs,4},{0x3D,"AND",Mode::AbsX,4},{0x39,"AND",Mode::AbsY,4},
    {0x21,"AND",Mode::IndX,6},{0x31,"AND",Mode::IndY,5},
    // ASL
    {0x0A,"ASL",Mode::Acc,2},{0x06,"ASL",Mode::Zp,5},{0x16,"ASL",Mode::ZpX,6},
    {0x0E,"ASL",Mode::Abs,6},{0x1E,"ASL",Mode::AbsX,7},
    // BCC BCS BEQ BMI BNE BPL BVC BVS
    {0x90,"BCC",Mode::Rel,2},{0xB0,"BCS",Mode::Rel,2},{0xF0,"BEQ",Mode::Rel,2},
    {0x30,"BMI",Mode::Rel,2},{0xD0,"BNE",Mode::Rel,2},{0x10,"BPL",Mode::Rel,2},
    {0x50,"BVC",Mode::Rel,2},{0x70,"BVS",Mode::Rel,2},
    // BIT
    {0x24,"BIT",Mode::Zp,3},{0x2C,"BIT",Mode::Abs,4},
    // BRK
    {0x00,"BRK",Mode::Special,7},
    // CLC CLD CLI CLV
    {0x18,"CLC",Mode::Imp,2},{0xD8,"CLD",Mode::Imp,2},{0x58,"CLI",Mode::Imp,2},
    {0xB8,"CLV",Mode::Imp,2},
    // CMP
    {0xC9,"CMP",Mode::Imm,2},{0xC5,"CMP",Mode::Zp,3},{0xD5,"CMP",Mode::ZpX,4},
    {0xCD,"CMP",Mode::Abs,4},{0xDD,"CMP",Mode::AbsX,4},{0xD9,"CMP",Mode::AbsY,4},
    {0xC1,"CMP",Mode::IndX,6},{0xD1,"CMP",Mode::IndY,5},
    // CPX CPY
    {0xE0,"CPX",Mode::Imm,2},{0xE4,"CPX",Mode::Zp,3},{0xEC,"CPX",Mode::Abs,4},
    {0xC0,"CPY",Mode::Imm,2},{0xC4,"CPY",Mode::Zp,3},{0xCC,"CPY",Mode::Abs,4},
    // DEC DEX DEY
    {0xC6,"DEC",Mode::Zp,5},{0xD6,"DEC",Mode::ZpX,6},{0xCE,"DEC",Mode::Abs,6},
    {0xDE,"DEC",Mode::AbsX,7},{0xCA,"DEX",Mode::Imp,2},{0x88,"DEY",Mode::Imp,2},
    // EOR
    {0x49,"EOR",Mode::Imm,2},{0x45,"EOR",Mode::Zp,3},{0x55,"EOR",Mode::ZpX,4},
    {0x4D,"EOR",Mode::Abs,4},{0x5D,"EOR",Mode::AbsX,4},{0x59,"EOR",Mode::AbsY,4},
    {0x41,"EOR",Mode::IndX,6},{0x51,"EOR",Mode::IndY,5},
    // INC INX INY
    {0xE6,"INC",Mode::Zp,5},{0xF6,"INC",Mode::ZpX,6},{0xEE,"INC",Mode::Abs,6},
    {0xFE,"INC",Mode::AbsX,7},{0xE8,"INX",Mode::Imp,2},{0xC8,"INY",Mode::Imp,2},
    // JMP
    {0x4C,"JMP",Mode::Abs,3},{0x6C,"JMP",Mode::Ind,5},
    // JSR
    {0x20,"JSR",Mode::Special,6},
    // LDA
    {0xA9,"LDA",Mode::Imm,2},{0xA5,"LDA",Mode::Zp,3},{0xB5,"LDA",Mode::ZpX,4},
    {0xAD,"LDA",Mode::Abs,4},{0xBD,"LDA",Mode::AbsX,4},{0xB9,"LDA",Mode::AbsY,4},
    {0xA1,"LDA",Mode::IndX,6},{0xB1,"LDA",Mode::IndY,5},
    // LDX
    {0xA2,"LDX",Mode::Imm,2},{0xA6,"LDX",Mode::Zp,3},{0xB6,"LDX",Mode::ZpY,4},
    {0xAE,"LDX",Mode::Abs,4},{0xBE,"LDX",Mode::AbsY,4},
    // LDY
    {0xA0,"LDY",Mode::Imm,2},{0xA4,"LDY",Mode::Zp,3},{0xB4,"LDY",Mode::ZpX,4},
    {0xAC,"LDY",Mode::Abs,4},{0xBC,"LDY",Mode::AbsX,4},
    // LSR
    {0x4A,"LSR",Mode::Acc,2},{0x46,"LSR",Mode::Zp,5},{0x56,"LSR",Mode::ZpX,6},
    {0x4E,"LSR",Mode::Abs,6},{0x5E,"LSR",Mode::AbsX,7},
    // NOP (official $EA plus the stable undocumented NOP family).
    {0xEA,"NOP",Mode::Imp,2},
    {0x1A,"NOP",Mode::Imp,2},
    {0x3A,"NOP",Mode::Imp,2},
    {0x5A,"NOP",Mode::Imp,2},
    {0x7A,"NOP",Mode::Imp,2},
    {0xDA,"NOP",Mode::Imp,2},
    {0xFA,"NOP",Mode::Imp,2},
    {0x80,"NOP",Mode::Imm,2},
    {0x82,"NOP",Mode::Imm,2},
    {0x89,"NOP",Mode::Imm,2},
    {0xC2,"NOP",Mode::Imm,2},
    {0xE2,"NOP",Mode::Imm,2},
    {0x04,"NOP",Mode::Zp,3},
    {0x44,"NOP",Mode::Zp,3},
    {0x64,"NOP",Mode::Zp,3},
    {0x14,"NOP",Mode::ZpX,4},
    {0x34,"NOP",Mode::ZpX,4},
    {0x54,"NOP",Mode::ZpX,4},
    {0x74,"NOP",Mode::ZpX,4},
    {0xD4,"NOP",Mode::ZpX,4},
    {0xF4,"NOP",Mode::ZpX,4},
    {0x0C,"NOP",Mode::Abs,4},
    {0x1C,"NOP",Mode::AbsX,4},
    {0x3C,"NOP",Mode::AbsX,4},
    {0x5C,"NOP",Mode::AbsX,4},
    {0x7C,"NOP",Mode::AbsX,4},
    {0xDC,"NOP",Mode::AbsX,4},
    {0xFC,"NOP",Mode::AbsX,4},
    // SLO: ASL mem then ORA A with mem.
    {0x03,"SLO",Mode::IndX,8},{0x07,"SLO",Mode::Zp,5},{0x17,"SLO",Mode::ZpX,6},
    {0x0F,"SLO",Mode::Abs,6},{0x1F,"SLO",Mode::AbsX,7},{0x1B,"SLO",Mode::AbsY,7},
    {0x13,"SLO",Mode::IndY,8},
    // RLA: ROL mem then AND A with mem.
    {0x23,"RLA",Mode::IndX,8},{0x27,"RLA",Mode::Zp,5},{0x37,"RLA",Mode::ZpX,6},
    {0x2F,"RLA",Mode::Abs,6},{0x3F,"RLA",Mode::AbsX,7},{0x3B,"RLA",Mode::AbsY,7},
    {0x33,"RLA",Mode::IndY,8},
    // SRE: LSR mem then EOR A with mem.
    {0x43,"SRE",Mode::IndX,8},{0x47,"SRE",Mode::Zp,5},{0x57,"SRE",Mode::ZpX,6},
    {0x4F,"SRE",Mode::Abs,6},{0x5F,"SRE",Mode::AbsX,7},{0x5B,"SRE",Mode::AbsY,7},
    {0x53,"SRE",Mode::IndY,8},
    // RRA: ROR mem then ADC A with mem.
    {0x63,"RRA",Mode::IndX,8},{0x67,"RRA",Mode::Zp,5},{0x77,"RRA",Mode::ZpX,6},
    {0x6F,"RRA",Mode::Abs,6},{0x7F,"RRA",Mode::AbsX,7},{0x7B,"RRA",Mode::AbsY,7},
    {0x73,"RRA",Mode::IndY,8},
    // DCP: DEC mem then CMP A against mem.
    {0xC3,"DCP",Mode::IndX,8},{0xC7,"DCP",Mode::Zp,5},{0xD7,"DCP",Mode::ZpX,6},
    {0xCF,"DCP",Mode::Abs,6},{0xDF,"DCP",Mode::AbsX,7},{0xDB,"DCP",Mode::AbsY,7},
    {0xD3,"DCP",Mode::IndY,8},
    // ISC: INC mem then SBC A with mem.
    {0xE3,"ISC",Mode::IndX,8},{0xE7,"ISC",Mode::Zp,5},{0xF7,"ISC",Mode::ZpX,6},
    {0xEF,"ISC",Mode::Abs,6},{0xFF,"ISC",Mode::AbsX,7},{0xFB,"ISC",Mode::AbsY,7},
    {0xF3,"ISC",Mode::IndY,8},
    // SAX: store A & X into memory. Pure store; no operand read.
    {0x83,"SAX",Mode::IndX,6},{0x87,"SAX",Mode::Zp,3},
    {0x97,"SAX",Mode::ZpY,4},{0x8F,"SAX",Mode::Abs,4},
    // LAX: LDA then LDX from memory. Sets N/Z from the loaded byte.
    {0xA3,"LAX",Mode::IndX,6},{0xA7,"LAX",Mode::Zp,3},
    {0xB7,"LAX",Mode::ZpY,4},{0xAF,"LAX",Mode::Abs,4},
    {0xBF,"LAX",Mode::AbsY,4},{0xB3,"LAX",Mode::IndY,5},
    // ANC: A &= imm, then C = N of result.
    {0x0B,"ANC",Mode::Imm,2},{0x2B,"ANC",Mode::Imm,2},
    // ALR: A &= imm, then LSR A (sets C, N, Z).
    {0x4B,"ALR",Mode::Imm,2},
    // ARR: A &= imm, then ROR A with special C/V/N/Z behavior.
    {0x6B,"ARR",Mode::Imm,2},
    // AXS (SBX): X = (A & X) - imm, sets C/N/Z.
    {0xCB,"AXS",Mode::Imm,2},
    // $EB: unofficial SBC immediate alias, identical to $E9.
    {0xEB,"SBC",Mode::Imm,2},
    // SHA (unstable on NMOS 2A03): store (A & X) & (H+1), with high-byte
    // carry corruption when indexing crosses a page. H is the base high byte
    // before indexing. Documented intended behavior; not cycle-exact.
    {0x93,"SHA",Mode::IndY,6},
    {0x9F,"SHA",Mode::AbsY,5},
    // SHX (unstable): store X & (H+1), same high-byte corruption on crossing.
    {0x9E,"SHX",Mode::AbsY,5},
    // SHY (unstable): store Y & (H+1), same high-byte corruption on crossing.
    {0x9C,"SHY",Mode::AbsX,5},
    // TAS (unstable): S = A & X, then store (A & X) & (H+1) with corruption.
    {0x9B,"TAS",Mode::AbsY,5},
    // LAS (stable read): A = X = S = M[abs,Y] & S.
    {0xBB,"LAS",Mode::AbsY,4},
    // ANE (unstable "magic constant" opcode, immediate): A = (A | CONST) & X & imm.
    {0x8B,"ANE",Mode::Imm,2},
    // LXA (unstable "magic constant" opcode, immediate): A = X = (A | CONST) & imm.
    {0xAB,"LXA",Mode::Imm,2},
    // ORA
    {0x09,"ORA",Mode::Imm,2},{0x05,"ORA",Mode::Zp,3},{0x15,"ORA",Mode::ZpX,4},
    {0x0D,"ORA",Mode::Abs,4},{0x1D,"ORA",Mode::AbsX,4},{0x19,"ORA",Mode::AbsY,4},
    {0x01,"ORA",Mode::IndX,6},{0x11,"ORA",Mode::IndY,5},
    // PHA PHP PLA PLP
    {0x48,"PHA",Mode::Imp,3},{0x08,"PHP",Mode::Imp,3},
    {0x68,"PLA",Mode::Imp,4},{0x28,"PLP",Mode::Imp,4},
    // ROL ROR
    {0x2A,"ROL",Mode::Acc,2},{0x26,"ROL",Mode::Zp,5},{0x36,"ROL",Mode::ZpX,6},
    {0x2E,"ROL",Mode::Abs,6},{0x3E,"ROL",Mode::AbsX,7},
    {0x6A,"ROR",Mode::Acc,2},{0x66,"ROR",Mode::Zp,5},{0x76,"ROR",Mode::ZpX,6},
    {0x6E,"ROR",Mode::Abs,6},{0x7E,"ROR",Mode::AbsX,7},
    // RTI RTS
    {0x40,"RTI",Mode::Imp,6},{0x60,"RTS",Mode::Imp,6},
    // SBC
    {0xE9,"SBC",Mode::Imm,2},{0xE5,"SBC",Mode::Zp,3},{0xF5,"SBC",Mode::ZpX,4},
    {0xED,"SBC",Mode::Abs,4},{0xFD,"SBC",Mode::AbsX,4},{0xF9,"SBC",Mode::AbsY,4},
    {0xE1,"SBC",Mode::IndX,6},{0xF1,"SBC",Mode::IndY,5},
    // SEC SED SEI
    {0x38,"SEC",Mode::Imp,2},{0xF8,"SED",Mode::Imp,2},{0x78,"SEI",Mode::Imp,2},
    // STA
    {0x85,"STA",Mode::Zp,3},{0x95,"STA",Mode::ZpX,4},{0x8D,"STA",Mode::Abs,4},
    {0x9D,"STA",Mode::AbsX,5},{0x99,"STA",Mode::AbsY,5},{0x81,"STA",Mode::IndX,6},
    {0x91,"STA",Mode::IndY,6},
    // STX STY
    {0x86,"STX",Mode::Zp,3},{0x96,"STX",Mode::ZpY,4},{0x8E,"STX",Mode::Abs,4},
    {0x84,"STY",Mode::Zp,3},{0x94,"STY",Mode::ZpX,4},{0x8C,"STY",Mode::Abs,4},
    // TAX TAY TSX TXA TXS TYA
    {0xAA,"TAX",Mode::Imp,2},{0xA8,"TAY",Mode::Imp,2},{0xBA,"TSX",Mode::Imp,2},
    {0x8A,"TXA",Mode::Imp,2},{0x9A,"TXS",Mode::Imp,2},{0x98,"TYA",Mode::Imp,2},
};

const OpInfo* lookup(std::uint8_t opcode) {
    for (const auto& info : kOps) {
        if (info.opcode == opcode) return &info;
    }
    return nullptr;
}

}  // namespace

Cpu::Cpu() = default;

void Cpu::attach(ReadFn read, WriteFn write) {
    read_ = std::move(read);
    write_ = std::move(write);
}

void Cpu::set_rmw_second_write_callback(std::function<void(bool)> cb) {
    rmw_second_write_callback_ = std::move(cb);
}

void Cpu::set_rmw_second_write(bool pending) {
    if (rmw_second_write_callback_) rmw_second_write_callback_(pending);
}

void Cpu::reset() {
    r_ = Registers{};
    r_.s = 0xFD;
    r_.p = kFlagU | kFlagI;  // $24: reserved bit + IRQ disabled after reset.
    halted_ = false;
    halt_reason_ = Halt::kNone;
    halt_detail_.clear();
    cycles_ = 0;
    nmi_line_ = false;
    irq_line_ = false;
    nmi_prev_ = false;
    nmi_pending_ = false;

    // Reset sequence: 7 cycles, three dummy stack reads, then PC from $FFFC.
    // We model the cycle cost but not the dummy bus reads.
    cycles_ += 7;
    const std::uint16_t lo = read(kResetVector);
    const std::uint16_t hi = read(static_cast<std::uint16_t>(kResetVector + 1));
    r_.pc = static_cast<std::uint16_t>(lo | (hi << 8));
    // The reset sequence sets I=1.
    r_.p = static_cast<std::uint8_t>((r_.p | kFlagI) & ~kFlagB);
}

void Cpu::set_nmi_line(bool asserted) {
    if (asserted && !nmi_prev_) {
        nmi_pending_ = true;
    }
    nmi_prev_ = asserted;
    nmi_line_ = asserted;
}

void Cpu::set_irq_line(bool asserted) { irq_line_ = asserted; }

bool Cpu::halted() const { return halted_; }
Cpu::Halt Cpu::halt_reason() const { return halt_reason_; }
const std::string& Cpu::halt_detail() const { return halt_detail_; }
std::uint64_t Cpu::cycles() const { return cycles_; }
const Cpu::Registers& Cpu::registers() const { return r_; }

void Cpu::set_pc(std::uint16_t v) { r_.pc = v; }

std::uint8_t Cpu::read(std::uint16_t addr) {
    return read_ ? read_(addr) : 0;
}

void Cpu::write(std::uint16_t addr, std::uint8_t value) {
    if (write_) write_(addr, value);
}

void Cpu::push(std::uint8_t v) {
    write(static_cast<std::uint16_t>(0x0100 | r_.s), v);
    r_.s = static_cast<std::uint8_t>(r_.s - 1);
}

std::uint8_t Cpu::pop() {
    r_.s = static_cast<std::uint8_t>(r_.s + 1);
    return read(static_cast<std::uint16_t>(0x0100 | r_.s));
}

void Cpu::set_flag(std::uint8_t bit, bool v) {
    if (v) r_.p |= bit;
    else   r_.p = static_cast<std::uint8_t>(r_.p & ~bit);
}

bool Cpu::get_flag(std::uint8_t bit) const { return (r_.p & bit) != 0; }

void Cpu::set_zn(std::uint8_t v) {
    set_flag(kFlagZ, v == 0);
    set_flag(kFlagN, (v & 0x80) != 0);
}

void Cpu::set_nz_from(std::uint16_t v, bool high_only) {
    const std::uint8_t lo = static_cast<std::uint8_t>(v & 0xFF);
    set_flag(kFlagZ, lo == 0 && (!high_only || (v >> 8) == 0));
    set_flag(kFlagN, (v & 0x80) != 0);
}

void Cpu::do_adc(std::uint8_t operand) {
    // 2A03: decimal mode is disabled, so ADC is always binary. The D flag is
    // still stored and restored by PHP/PLP, but it does not change arithmetic.
    const std::uint8_t carry = get_flag(kFlagC) ? 1 : 0;
    const std::uint16_t sum =
        static_cast<std::uint16_t>(r_.a) + operand + carry;
    const std::uint8_t result = static_cast<std::uint8_t>(sum);
    set_flag(kFlagC, sum > 0xFF);
    set_flag(kFlagZ, result == 0);
    set_flag(kFlagN, (result & 0x80) != 0);
    const bool overflow = (~(r_.a ^ operand) & (r_.a ^ result) & 0x80) != 0;
    set_flag(kFlagV, overflow);
    r_.a = result;
}

void Cpu::do_sbc(std::uint8_t operand) {
    // Binary SBC = ADC(~operand). Decimal mode disabled on 2A03.
    do_adc(static_cast<std::uint8_t>(~operand));
}

void Cpu::do_cmp(std::uint8_t reg, std::uint8_t operand) {
    const std::uint16_t diff = static_cast<std::uint16_t>(reg) +
                               static_cast<std::uint16_t>(~operand) + 1;
    const std::uint8_t result = static_cast<std::uint8_t>(diff);
    set_flag(kFlagC, reg >= operand);
    set_flag(kFlagZ, result == 0);
    set_flag(kFlagN, (result & 0x80) != 0);
}

void Cpu::do_bit(std::uint8_t operand) {
    set_flag(kFlagZ, (r_.a & operand) == 0);
    set_flag(kFlagN, (operand & 0x80) != 0);
    set_flag(kFlagV, (operand & 0x40) != 0);
}

void Cpu::do_shift_store(std::uint8_t value, std::uint16_t addr) {
    // Helper retained for future use; current dispatch writes inline.
    write(addr, value);
}

std::uint64_t Cpu::step() {
    if (halted_) return 0;

    // Interrupt polling happens at instruction boundaries.
    if (nmi_pending_) {
        nmi_pending_ = false;
        push(static_cast<std::uint8_t>((r_.pc >> 8) & 0xFF));
        push(static_cast<std::uint8_t>(r_.pc & 0xFF));
        push(static_cast<std::uint8_t>((r_.p & ~kFlagB) | kFlagU));
        set_flag(kFlagI, true);
        const std::uint16_t lo = read(kNmiVector);
        const std::uint16_t hi = read(static_cast<std::uint16_t>(kNmiVector + 1));
        set_pc(static_cast<std::uint16_t>(lo | (hi << 8)));
        cycles_ += 7;
        return 7;
    }

    if (irq_line_ && !get_flag(kFlagI)) {
        push(static_cast<std::uint8_t>((r_.pc >> 8) & 0xFF));
        push(static_cast<std::uint8_t>(r_.pc & 0xFF));
        push(static_cast<std::uint8_t>((r_.p & ~kFlagB) | kFlagU));
        set_flag(kFlagI, true);
        const std::uint16_t lo = read(kIrqVector);
        const std::uint16_t hi = read(static_cast<std::uint16_t>(kIrqVector + 1));
        set_pc(static_cast<std::uint16_t>(lo | (hi << 8)));
        cycles_ += 7;
        return 7;
    }

    const std::uint64_t used = step_opcode();
    cycles_ += used;
    return used;
}

std::uint64_t Cpu::step_until(std::uint64_t budget) {
    std::uint64_t used = 0;
    while (used < budget && !halted_) {
        used += step();
    }
    return used;
}

std::uint64_t Cpu::step_opcode() {
    const std::uint8_t opcode = read(r_.pc);
    set_pc(static_cast<std::uint16_t>(r_.pc + 1));

    const OpInfo* info = lookup(opcode);
    if (!info) {
        halted_ = true;
        halt_reason_ = Halt::kIllegalOpcode;
        std::ostringstream os;
        os << "illegal opcode $";
        const char* hex = "0123456789ABCDEF";
        os << hex[(opcode >> 4) & 0xF] << hex[opcode & 0xF];
        halt_detail_ = os.str();
        return 2;
    }

    const std::string_view name = info->name;
    const Mode mode = info->mode;
    std::uint64_t used = info->base_cycles;

    // Resolve the effective address and operand for the memory modes.
    std::uint16_t addr = 0;
    std::uint8_t operand = 0;
    bool page_crossed = false;
    bool dummy_write = false;

    auto fetch_abs = [&](std::uint16_t base) -> std::uint16_t {
        const std::uint8_t lo = read(base);
        const std::uint8_t hi = read(static_cast<std::uint16_t>(base + 1));
        return static_cast<std::uint16_t>(lo | (hi << 8));
    };

    // Pure stores do not consume an operand; fetching one would perform a
    // spurious bus read (notably PPUDATA at $2007, which advances v_). JMP
    // and JSR resolve their target without reading it. RMW instructions
    // (ASL/LSR/ROL/ROR/INC/DEC memory forms) do one read and one write.
    const bool is_store = (name == "STA" || name == "STX" || name == "STY" || name == "SAX" || name == "SHA" || name == "SHX" || name == "SHY" || name == "TAS");
    const bool is_jump = (name == "JMP" || name == "JSR");
    const bool needs_operand = !is_store && !is_jump;
    std::uint8_t base_hi = 0;
    switch (mode) {
        case Mode::Imp:
        case Mode::Acc:
            break;
        case Mode::Imm: {
            operand = read(r_.pc);
            set_pc(static_cast<std::uint16_t>(r_.pc + 1));
            break;
        }
        case Mode::Zp: {
            const std::uint8_t zp = read(r_.pc);
            set_pc(static_cast<std::uint16_t>(r_.pc + 1));
            addr = zp;
            if (needs_operand) operand = read(addr);
            break;
        }
        case Mode::ZpX: {
            const std::uint8_t zp = read(r_.pc);
            set_pc(static_cast<std::uint16_t>(r_.pc + 1));
            addr = static_cast<std::uint16_t>((zp + r_.x) & 0xFF);
            if (needs_operand) operand = read(addr);
            break;
        }
        case Mode::ZpY: {
            const std::uint8_t zp = read(r_.pc);
            set_pc(static_cast<std::uint16_t>(r_.pc + 1));
            addr = static_cast<std::uint16_t>((zp + r_.y) & 0xFF);
            if (needs_operand) operand = read(addr);
            break;
        }
        case Mode::Abs: {
            addr = fetch_abs(r_.pc);
            set_pc(static_cast<std::uint16_t>(r_.pc + 2));
            if (needs_operand) operand = read(addr);
            break;
        }
        case Mode::AbsX: {
            const std::uint16_t base = fetch_abs(r_.pc);
            base_hi = static_cast<std::uint8_t>((base >> 8) & 0xFF);
            set_pc(static_cast<std::uint16_t>(r_.pc + 2));
            addr = static_cast<std::uint16_t>(base + r_.x);
            page_crossed = ((base & 0xFF00) != (addr & 0xFF00));
            // Indexed dummy bus read:
            // - Crossing indexed loads: dummy read at uncorrected high address
            //   (the cycle the CPU spends reading from the wrong page).
            // - Indexed stores: unconditional dummy read at uncorrected high
            //   (fixed cycle in the instruction's timing, same-page or crossed).
            // - Indexed RMW (fixed-cycle abs,X/abs,Y and (zp),Y forms):
            //   unconditional dummy read at uncorrected high address, because
            //   their base cycle count already includes the dummy read on both
            //   same-page and crossed indexing.
            {
                const bool is_rmw =
                    name == "ASL" || name == "LSR" || name == "ROL" || name == "ROR" ||
                    name == "INC" || name == "DEC" || name == "SLO" || name == "RLA" ||
                    name == "SRE" || name == "RRA" || name == "DCP" || name == "ISC";
                if ((needs_operand && page_crossed) || is_store || is_rmw) {
                    (void)read(static_cast<std::uint16_t>(
                        (base & 0xFF00) | (addr & 0x00FF)));
                }
            }
            if (needs_operand) operand = read(addr);
            break;
        }
        case Mode::AbsY: {
            const std::uint16_t base = fetch_abs(r_.pc);
            base_hi = static_cast<std::uint8_t>((base >> 8) & 0xFF);
            set_pc(static_cast<std::uint16_t>(r_.pc + 2));
            addr = static_cast<std::uint16_t>(base + r_.y);
            page_crossed = ((base & 0xFF00) != (addr & 0xFF00));
            // Indexed dummy bus read:
            // - Crossing indexed loads: dummy read at uncorrected high address
            //   (the cycle the CPU spends reading from the wrong page).
            // - Indexed stores: unconditional dummy read at uncorrected high
            //   (fixed cycle in the instruction's timing, same-page or crossed).
            // - Indexed RMW (fixed-cycle abs,X/abs,Y and (zp),Y forms):
            //   unconditional dummy read at uncorrected high address, because
            //   their base cycle count already includes the dummy read on both
            //   same-page and crossed indexing.
            {
                const bool is_rmw =
                    name == "ASL" || name == "LSR" || name == "ROL" || name == "ROR" ||
                    name == "INC" || name == "DEC" || name == "SLO" || name == "RLA" ||
                    name == "SRE" || name == "RRA" || name == "DCP" || name == "ISC";
                if ((needs_operand && page_crossed) || is_store || is_rmw) {
                    (void)read(static_cast<std::uint16_t>(
                        (base & 0xFF00) | (addr & 0x00FF)));
                }
            }
            if (needs_operand) operand = read(addr);
            break;
        }
        case Mode::IndX: {
            const std::uint8_t zp = read(r_.pc);
            set_pc(static_cast<std::uint16_t>(r_.pc + 1));
            const std::uint8_t ptr = static_cast<std::uint8_t>(zp + r_.x);
            const std::uint8_t lo = read(ptr);
            const std::uint8_t hi = read(static_cast<std::uint16_t>((ptr + 1) & 0xFF));
            addr = static_cast<std::uint16_t>(lo | (hi << 8));
            if (needs_operand) operand = read(addr);
            break;
        }
        case Mode::IndY: {
            const std::uint8_t zp = read(r_.pc);
            set_pc(static_cast<std::uint16_t>(r_.pc + 1));
            const std::uint8_t lo = read(zp);
            const std::uint8_t hi = read(static_cast<std::uint16_t>((zp + 1) & 0xFF));
            const std::uint16_t base = static_cast<std::uint16_t>(lo | (hi << 8));
            base_hi = static_cast<std::uint8_t>((base >> 8) & 0xFF);
            addr = static_cast<std::uint16_t>(base + r_.y);
            page_crossed = ((base & 0xFF00) != (addr & 0xFF00));
            // Indexed dummy bus read:
            // - Crossing indexed loads: dummy read at uncorrected high address
            //   (the cycle the CPU spends reading from the wrong page).
            // - Indexed stores: unconditional dummy read at uncorrected high
            //   (fixed cycle in the instruction's timing, same-page or crossed).
            // - Indexed RMW (fixed-cycle abs,X/abs,Y and (zp),Y forms):
            //   unconditional dummy read at uncorrected high address, because
            //   their base cycle count already includes the dummy read on both
            //   same-page and crossed indexing.
            {
                const bool is_rmw =
                    name == "ASL" || name == "LSR" || name == "ROL" || name == "ROR" ||
                    name == "INC" || name == "DEC" || name == "SLO" || name == "RLA" ||
                    name == "SRE" || name == "RRA" || name == "DCP" || name == "ISC";
                if ((needs_operand && page_crossed) || is_store || is_rmw) {
                    (void)read(static_cast<std::uint16_t>(
                        (base & 0xFF00) | (addr & 0x00FF)));
                }
            }
            if (needs_operand) operand = read(addr);
            break;
        }
        case Mode::Ind: {
            const std::uint16_t ptr = fetch_abs(r_.pc);
            set_pc(static_cast<std::uint16_t>(r_.pc + 2));
            // 6502 JMP indirect wrap quirk: the high byte is fetched from
            // (ptr & 0xFF00) | ((ptr + 1) & 0x00FF).
            const std::uint8_t lo = read(ptr);
            const std::uint16_t hi_addr =
                static_cast<std::uint16_t>((ptr & 0xFF00) | ((ptr + 1) & 0x00FF));
            const std::uint8_t hi = read(hi_addr);
            addr = static_cast<std::uint16_t>(lo | (hi << 8));
            break;
        }
        case Mode::Rel: {
            const std::int8_t disp = static_cast<std::int8_t>(read(r_.pc));
            set_pc(static_cast<std::uint16_t>(r_.pc + 1));
            addr = static_cast<std::uint16_t>(r_.pc + disp);
            break;
        }
        case Mode::Special:
            break;
    }

    // RMW: the first (original-value) write is a normal write and the mapper
    // accepts it. The second (modified-value) write is marked so an attached
    // mapper's adjacent-write filter can ignore it, matching real MMC1
    // behavior where the second write in the RMW pair is dropped.
    auto rmw_write_ignored = [this](std::uint16_t a, std::uint8_t v) {
        set_rmw_second_write(true);
        write(a, v);
        set_rmw_second_write(false);
    };

    // Dispatch by mnemonic. The opcode is already validated by the table.
    auto branch_taken = [&](bool taken) -> std::uint64_t {
        if (!taken) return 0;
        // Taken branch: hardware spends one extra cycle and reads from the
        // post-operand PC (the address of the next instruction, which is the
        // instruction that would have been fetched if the branch were not
        // taken). The read has no side effect on the CPU's register state
        // but is observable on the bus (e.g. a $2002 read would latch the
        // PPU status). This is the first of the "dummy read" cycles.
        (void)read(r_.pc);
        std::uint64_t extra = 1;
        if ((addr & 0xFF00) != (r_.pc & 0xFF00)) {
            // Page crossing: an additional cycle with a dummy read at the
            // address formed from the post-operand PC's high byte and the
            // target's low byte — the half-corrected address that the
            // 6502 puts on the bus before the final PC set.
            const std::uint16_t partial = static_cast<std::uint16_t>(
                (r_.pc & 0xFF00) | (addr & 0x00FF));
            (void)read(partial);
            extra += 1;
        }
        set_pc(addr);
        return extra;
    };

    if (name == "ADC") { do_adc(operand); if (mode == Mode::AbsX || mode == Mode::AbsY || mode == Mode::IndY) { if (page_crossed) used += 1; } }
    else if (name == "SBC") { do_sbc(operand); if (mode == Mode::AbsX || mode == Mode::AbsY || mode == Mode::IndY) { if (page_crossed) used += 1; } }
    else if (name == "AND") { r_.a &= operand; set_zn(r_.a); if (mode == Mode::AbsX || mode == Mode::AbsY || mode == Mode::IndY) { if (page_crossed) used += 1; } }
    else if (name == "ORA") { r_.a |= operand; set_zn(r_.a); if (mode == Mode::AbsX || mode == Mode::AbsY || mode == Mode::IndY) { if (page_crossed) used += 1; } }
    else if (name == "EOR") { r_.a ^= operand; set_zn(r_.a); if (mode == Mode::AbsX || mode == Mode::AbsY || mode == Mode::IndY) { if (page_crossed) used += 1; } }
    else if (name == "LDA") { r_.a = operand; set_zn(r_.a); if (mode == Mode::AbsX || mode == Mode::AbsY || mode == Mode::IndY) { if (page_crossed) used += 1; } }
    else if (name == "LDX") { r_.x = operand; set_zn(r_.x); if (mode == Mode::AbsY) { if (page_crossed) used += 1; } }
    else if (name == "LDY") { r_.y = operand; set_zn(r_.y); if (mode == Mode::AbsX) { if (page_crossed) used += 1; } }
    else if (name == "STA") {
        // Store modes never take a page-crossing penalty.
        write(addr, r_.a);
    }
    else if (name == "STX") { write(addr, r_.x); }
    else if (name == "STY") { write(addr, r_.y); }
    else if (name == "CMP") { do_cmp(r_.a, operand); if (mode == Mode::AbsX || mode == Mode::AbsY || mode == Mode::IndY) { if (page_crossed) used += 1; } }
    else if (name == "CPX") { do_cmp(r_.x, operand); }
    else if (name == "CPY") { do_cmp(r_.y, operand); }
    else if (name == "BIT") { do_bit(operand); }
    else if (name == "INC") { const std::uint8_t v = static_cast<std::uint8_t>(operand + 1); set_zn(v); write(addr, operand); rmw_write_ignored(addr, v); }
    else if (name == "DEC") { const std::uint8_t v = static_cast<std::uint8_t>(operand - 1); set_zn(v); write(addr, operand); rmw_write_ignored(addr, v); }
    else if (name == "INX") { r_.x = static_cast<std::uint8_t>(r_.x + 1); set_zn(r_.x); }
    else if (name == "INY") { r_.y = static_cast<std::uint8_t>(r_.y + 1); set_zn(r_.y); }
    else if (name == "DEX") { r_.x = static_cast<std::uint8_t>(r_.x - 1); set_zn(r_.x); }
    else if (name == "DEY") { r_.y = static_cast<std::uint8_t>(r_.y - 1); set_zn(r_.y); }
    else if (name == "ASL") {
        if (mode == Mode::Acc) { set_flag(kFlagC, (r_.a & 0x80) != 0); r_.a = static_cast<std::uint8_t>(r_.a << 1); set_zn(r_.a); }
        else { set_flag(kFlagC, (operand & 0x80) != 0); const std::uint8_t v = static_cast<std::uint8_t>(operand << 1); set_zn(v); write(addr, operand); rmw_write_ignored(addr, v); }
    }
    else if (name == "LSR") {
        if (mode == Mode::Acc) { set_flag(kFlagC, (r_.a & 0x01) != 0); r_.a = static_cast<std::uint8_t>(r_.a >> 1); set_zn(r_.a); }
        else { set_flag(kFlagC, (operand & 0x01) != 0); const std::uint8_t v = static_cast<std::uint8_t>(operand >> 1); set_zn(v); write(addr, operand); rmw_write_ignored(addr, v); }
    }
    else if (name == "ROL") {
        if (mode == Mode::Acc) {
            const bool carry = get_flag(kFlagC);
            set_flag(kFlagC, (r_.a & 0x80) != 0);
            r_.a = static_cast<std::uint8_t>((r_.a << 1) | (carry ? 1 : 0));
            set_zn(r_.a);
        } else {
            const bool carry = get_flag(kFlagC);
            set_flag(kFlagC, (operand & 0x80) != 0);
            const std::uint8_t v = static_cast<std::uint8_t>((operand << 1) | (carry ? 1 : 0));
            set_zn(v);
            write(addr, operand); rmw_write_ignored(addr, v);
        }
    }
    else if (name == "ROR") {
        if (mode == Mode::Acc) {
            const bool carry = get_flag(kFlagC);
            set_flag(kFlagC, (r_.a & 0x01) != 0);
            r_.a = static_cast<std::uint8_t>((r_.a >> 1) | (carry ? 0x80 : 0));
            set_zn(r_.a);
        } else {
            const bool carry = get_flag(kFlagC);
            set_flag(kFlagC, (operand & 0x01) != 0);
            const std::uint8_t v = static_cast<std::uint8_t>((operand >> 1) | (carry ? 0x80 : 0));
            set_zn(v);
            write(addr, operand); rmw_write_ignored(addr, v);
        }
    }
    else if (name == "BCC") { used += branch_taken(!get_flag(kFlagC)); }
    else if (name == "BCS") { used += branch_taken(get_flag(kFlagC)); }
    else if (name == "BEQ") { used += branch_taken(get_flag(kFlagZ)); }
    else if (name == "BNE") { used += branch_taken(!get_flag(kFlagZ)); }
    else if (name == "BMI") { used += branch_taken(get_flag(kFlagN)); }
    else if (name == "BPL") { used += branch_taken(!get_flag(kFlagN)); }
    else if (name == "BVC") { used += branch_taken(!get_flag(kFlagV)); }
    else if (name == "BVS") { used += branch_taken(get_flag(kFlagV)); }
    else if (name == "CLC") { set_flag(kFlagC, false); }
    else if (name == "SEC") { set_flag(kFlagC, true); }
    else if (name == "CLD") { set_flag(kFlagD, false); }
    else if (name == "SED") { set_flag(kFlagD, true); }
    else if (name == "CLI") { set_flag(kFlagI, false); }
    else if (name == "SEI") { set_flag(kFlagI, true); }
    else if (name == "CLV") { set_flag(kFlagV, false); }
    else if (name == "NOP") {
        // Undocumented NOPs read their effective address (already done by
        // the resolver); AbsX/AbsY/IndY forms take the usual +1 cycle on a
        // page crossing.
        if ((mode == Mode::AbsX || mode == Mode::AbsY || mode == Mode::IndY) && page_crossed) {
            used += 1;
        }
    }
    else if (name == "SLO") {
        set_flag(kFlagC, (operand & 0x80) != 0);
        const std::uint8_t shifted = static_cast<std::uint8_t>(operand << 1);
        write(addr, operand);
        rmw_write_ignored(addr, shifted);
        r_.a = static_cast<std::uint8_t>(r_.a | shifted);
        set_zn(r_.a);
    }
    else if (name == "RLA") {
        const bool carry = get_flag(kFlagC);
        set_flag(kFlagC, (operand & 0x80) != 0);
        const std::uint8_t rotated =
            static_cast<std::uint8_t>((operand << 1) | (carry ? 1 : 0));
        write(addr, operand);
        rmw_write_ignored(addr, rotated);
        r_.a = static_cast<std::uint8_t>(r_.a & rotated);
        set_zn(r_.a);
    }
    else if (name == "SRE") {
        set_flag(kFlagC, (operand & 0x01) != 0);
        const std::uint8_t shifted = static_cast<std::uint8_t>(operand >> 1);
        write(addr, operand);
        rmw_write_ignored(addr, shifted);
        r_.a = static_cast<std::uint8_t>(r_.a ^ shifted);
        set_zn(r_.a);
    }
    else if (name == "RRA") {
        const bool carry = get_flag(kFlagC);
        set_flag(kFlagC, (operand & 0x01) != 0);
        const std::uint8_t rotated =
            static_cast<std::uint8_t>((operand >> 1) | (carry ? 0x80 : 0));
        write(addr, operand);
        rmw_write_ignored(addr, rotated);
        do_adc(rotated);
    }
    else if (name == "DCP") {
        const std::uint8_t dec = static_cast<std::uint8_t>(operand - 1);
        write(addr, operand);
        rmw_write_ignored(addr, dec);
        do_cmp(r_.a, dec);
    }
    else if (name == "ISC") {
        const std::uint8_t inc = static_cast<std::uint8_t>(operand + 1);
        write(addr, operand);
        rmw_write_ignored(addr, inc);
        do_sbc(inc);
    }
    else if (name == "SAX") {
        // Pure store: writes A & X, no read performed. CMP/ADC flags untouched.
        write(addr, static_cast<std::uint8_t>(r_.a & r_.x));
    }
    else if (name == "LAX") {
        r_.a = operand;
        r_.x = operand;
        set_zn(operand);
        if (mode == Mode::AbsY || mode == Mode::IndY) {
            if (page_crossed) used += 1;
        }
    }
    else if (name == "ANC") {
        r_.a = static_cast<std::uint8_t>(r_.a & operand);
        set_zn(r_.a);
        set_flag(kFlagC, (r_.a & 0x80) != 0);
    }
    else if (name == "ALR") {
        r_.a = static_cast<std::uint8_t>(r_.a & operand);
        set_flag(kFlagC, (r_.a & 0x01) != 0);
        r_.a = static_cast<std::uint8_t>(r_.a >> 1);
        set_zn(r_.a);
    }
    else if (name == "ARR") {
        // ARR: A = ROR(A & imm) with C feeding the rotate; C result comes
        // from the rotated bit 6 (incoming masked bit 7); V from rotated
        // bits 6 xor 5; N/Z from the final A. Decimal mode does not activate
        // BCD on the 2A03; D is preserved by the flag register but does not
        // affect arithmetic.
        r_.a = static_cast<std::uint8_t>(r_.a & operand);
        const bool old_c = get_flag(kFlagC);
        const std::uint8_t rotated = static_cast<std::uint8_t>(
            (r_.a >> 1) | (old_c ? 0x80 : 0));
        r_.a = rotated;
        set_flag(kFlagC, (rotated & 0x40) != 0);
        set_flag(kFlagV, ((rotated & 0x40) != 0) != ((rotated & 0x20) != 0));
        set_zn(rotated);
    }
    else if (name == "AXS") {
        const std::uint8_t base = static_cast<std::uint8_t>(r_.a & r_.x);
        const std::uint16_t diff =
            static_cast<std::uint16_t>(base) + static_cast<std::uint16_t>(~operand) + 1;
        r_.x = static_cast<std::uint8_t>(diff);
        set_flag(kFlagC, base >= operand);
        set_zn(r_.x);
    }
    else if (name == "SHA") {
        // Store (A & X) & (H+1). On a page cross, the corrupted value also
        // replaces the high address byte, so the write lands at the
        // corrupted address. Unstable on real NMOS silicon.
        const std::uint8_t value = static_cast<std::uint8_t>(
            (r_.a & r_.x) & static_cast<std::uint8_t>(base_hi + 1));
        if (page_crossed) {
            const std::uint16_t corrupted = static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(value) << 8) | (addr & 0x00FF));
            write(corrupted, value);
        } else {
            write(addr, value);
        }
    }
    else if (name == "SHX") {
        const std::uint8_t value = static_cast<std::uint8_t>(
            r_.x & static_cast<std::uint8_t>(base_hi + 1));
        if (page_crossed) {
            const std::uint16_t corrupted = static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(value) << 8) | (addr & 0x00FF));
            write(corrupted, value);
        } else {
            write(addr, value);
        }
    }
    else if (name == "SHY") {
        const std::uint8_t value = static_cast<std::uint8_t>(
            r_.y & static_cast<std::uint8_t>(base_hi + 1));
        if (page_crossed) {
            const std::uint16_t corrupted = static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(value) << 8) | (addr & 0x00FF));
            write(corrupted, value);
        } else {
            write(addr, value);
        }
    }
    else if (name == "TAS") {
        // S = A & X, then store (A & X) & (H+1) with the same corruption.
        const std::uint8_t ax = static_cast<std::uint8_t>(r_.a & r_.x);
        r_.s = ax;
        const std::uint8_t value = static_cast<std::uint8_t>(
            ax & static_cast<std::uint8_t>(base_hi + 1));
        if (page_crossed) {
            const std::uint16_t corrupted = static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(value) << 8) | (addr & 0x00FF));
            write(corrupted, value);
        } else {
            write(addr, value);
        }
    }
    else if (name == "LAS") {
        // Stable read: A = X = S = M[abs,Y] & S.
        const std::uint8_t value = static_cast<std::uint8_t>(operand & r_.s);
        r_.a = value;
        r_.x = value;
        r_.s = value;
        set_zn(value);
        if (page_crossed) used += 1;
    }
    else if (name == "ANE") {
        // Unstable magic-constant opcode. Approximation: A = (A | 0xEE) & X & imm.
        // Real NMOS silicon depends on bus capacitance and temperature.
        r_.a = static_cast<std::uint8_t>(
            (r_.a | 0xEE) & r_.x & operand);
        set_zn(r_.a);
    }
    else if (name == "LXA") {
        // Unstable magic-constant opcode. Approximation: A = X = (A | 0xEE) & imm.
        // Real NMOS silicon depends on bus capacitance and temperature.
        const std::uint8_t v = static_cast<std::uint8_t>((r_.a | 0xEE) & operand);
        r_.a = v;
        r_.x = v;
        set_zn(v);
    }
    else if (name == "PHA") { push(r_.a); }
    else if (name == "PLA") { r_.a = pop(); set_zn(r_.a); }
    else if (name == "PHP") {
        // PHP pushes P with B set and U set.
        push(static_cast<std::uint8_t>(r_.p | kFlagB | kFlagU));
    }
    else if (name == "PLP") {
        r_.p = static_cast<std::uint8_t>((pop() & ~kFlagB) | kFlagU);
    }
    else if (name == "TAX") { r_.x = r_.a; set_zn(r_.x); }
    else if (name == "TAY") { r_.y = r_.a; set_zn(r_.y); }
    else if (name == "TXA") { r_.a = r_.x; set_zn(r_.a); }
    else if (name == "TYA") { r_.a = r_.y; set_zn(r_.a); }
    else if (name == "TSX") { r_.x = r_.s; set_zn(r_.x); }
    else if (name == "TXS") { r_.s = r_.x; }
    else if (name == "JMP") { set_pc(addr); }
    else if (name == "JSR") {
        // Hardware JSR ordering: read the low operand at r_.pc; the high
        // operand address is the next byte (r_.pc + 1). Perform the genuine
        // dummy read of the stack at the current S before the pushes (this
        // is the internal cycle the 6502 spends before pushing); then push
        // the return-address high byte, then low byte; then read the high
        // operand byte at r_.pc + 1 (which may have been overwritten by the
        // stack push if the stack aliased that address); finally set PC to
        // (lo | hi<<8). Total: 6 cycles, matching the base-cycle table.
        const std::uint8_t lo = read(r_.pc);
        const std::uint16_t ret = static_cast<std::uint16_t>(r_.pc + 1);
        (void)read(static_cast<std::uint16_t>(0x0100 | r_.s));
        push(static_cast<std::uint8_t>((ret >> 8) & 0xFF));
        push(static_cast<std::uint8_t>(ret & 0xFF));
        const std::uint8_t hi = read(ret);
        const std::uint16_t target = static_cast<std::uint16_t>(
            lo | (static_cast<std::uint16_t>(hi) << 8));
        set_pc(target);
    }
    else if (name == "RTS") {
        const std::uint8_t lo = pop();
        const std::uint8_t hi = pop();
        const std::uint16_t target = static_cast<std::uint16_t>(lo | (hi << 8));
        set_pc(static_cast<std::uint16_t>(target + 1));
    }
    else if (name == "RTI") {
        r_.p = static_cast<std::uint8_t>((pop() & ~kFlagB) | kFlagU);
        const std::uint8_t lo = pop();
        const std::uint8_t hi = pop();
        set_pc(static_cast<std::uint16_t>(lo | (hi << 8)));
    }
    else if (name == "BRK") {
        const std::uint16_t ret = static_cast<std::uint16_t>(r_.pc + 1);
        push(static_cast<std::uint8_t>((ret >> 8) & 0xFF));
        push(static_cast<std::uint8_t>(ret & 0xFF));
        push(static_cast<std::uint8_t>(r_.p | kFlagB | kFlagU));
        set_flag(kFlagI, true);
        const std::uint8_t lo = read(kIrqVector);
        const std::uint8_t hi = read(static_cast<std::uint16_t>(kIrqVector + 1));
        set_pc(static_cast<std::uint16_t>(lo | (hi << 8)));
    }

    (void)dummy_write;
    return used;
}

}  // namespace bluenes
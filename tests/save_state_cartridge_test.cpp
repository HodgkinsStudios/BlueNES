#include "bluenes/save_state_io.hpp"
#include "bluenes/save_state_file.hpp"
#include "bluenes/cartridge.hpp"
#include "bluenes/mapper.hpp"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

// Build a synthetic MMC1 image with the requested CHR shape. PRG is
// 8x16KiB (bank identifier bytes) and CHR is either 0 banks (CHR RAM) or
// 1 bank (8KiB CHR ROM). Battery set so PRG RAM is present.
std::vector<std::uint8_t> make_mmc1_image(bool chr_ram) {
    std::vector<std::uint8_t> img;
    const int prg_banks = 8;
    const int chr_banks = chr_ram ? 0 : 1;
    img.reserve(16 + prg_banks * 16 * 1024 + chr_banks * 8 * 1024);
    img.push_back('N'); img.push_back('E');
    img.push_back('S'); img.push_back(0x1A);
    img.push_back(static_cast<std::uint8_t>(prg_banks));
    img.push_back(static_cast<std::uint8_t>(chr_banks));
    img.push_back(0x12);  // mapper 1 low nibble, battery set
    img.push_back(0x00);
    for (int i = 0; i < 8; ++i) img.push_back(0);
    for (int b = 0; b < prg_banks; ++b) {
        for (int i = 0; i < 16 * 1024; ++i) {
            img.push_back(static_cast<std::uint8_t>(b));
        }
    }
    if (chr_banks) {
        for (int i = 0; i < 8 * 1024; ++i) {
            img.push_back(static_cast<std::uint8_t>(i & 0xFF));
        }
    }
    return img;
}

void write_reg(bluenes::Cartridge& cart, std::uint16_t addr, std::uint8_t value) {
    for (int i = 0; i < 5; ++i) {
        cart.write_prg(addr, static_cast<std::uint8_t>((value >> i) & 0x01));
    }
}

void test_prg_ram_roundtrip() {
    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(make_mmc1_image(true), &err), "load chr-ram image");
    // Enable WRAM (PRG reg 0x00; bit 4 clear = enable on MMC1B) and set
    // distinct bytes through the real PRG RAM path.
    write_reg(cart, 0xE000, 0x00);
    for (int i = 0; i < 64; ++i) {
        cart.prg_ram_write(static_cast<std::uint16_t>(0x6000 + i),
                           static_cast<std::uint8_t>(i * 5 + 3));
    }
    bluenes::ByteWriter w;
    check(cart.serialize(w), "cartridge serialize");
    const auto bytes = w.data();

    // Fresh cartridge with the same ROM; the fresh one has zeroed PRG RAM.
    bluenes::Cartridge cart2;
    check(cart2.load_rom(make_mmc1_image(true), &err), "load second image");
    bluenes::ByteReader r(bytes.data(), bytes.size());
    check(cart2.deserialize(r, &err), "cartridge deserialize");

    // Enable WRAM in cart2 to read back (its PRG register was restored by
    // the MMC1 payload, but we set it here to be independent of that).
    write_reg(cart2, 0xE000, 0x00);
    for (int i = 0; i < 64; ++i) {
        check(cart2.prg_ram_read(static_cast<std::uint16_t>(0x6000 + i)) ==
              static_cast<std::uint8_t>(i * 5 + 3),
              "prg ram byte " + std::to_string(i));
    }
}

void test_chr_ram_roundtrip() {
    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(make_mmc1_image(true), &err), "load chr-ram image");
    // CHR RAM writes via the CHR window.
    cart.chr_write(0x0000, 0xAA);
    cart.chr_write(0x0001, 0xBB);
    cart.chr_write(0x1FFF, 0xCC);
    bluenes::ByteWriter w;
    check(cart.serialize(w), "serialize chr-ram");
    const auto bytes = w.data();
    bluenes::Cartridge cart2;
    check(cart2.load_rom(make_mmc1_image(true), &err), "load second");
    bluenes::ByteReader r(bytes.data(), bytes.size());
    check(cart2.deserialize(r, &err), "deserialize chr-ram");
    check(cart2.chr_read(0x0000) == 0xAA, "chr ram byte 0");
    check(cart2.chr_read(0x0001) == 0xBB, "chr ram byte 1");
    check(cart2.chr_read(0x1FFF) == 0xCC, "chr ram byte at end");
}

void test_partial_serial_bank_switching_roundtrip() {
    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(make_mmc1_image(true), &err), "load image");
    // Set PRG mode 3 and switch $8000 window to bank 5 by a full five-write
    // serial sequence to $E000.
    write_reg(cart, 0x8000, 0x0C);  // control: PRG mode 3, CHR mode 0, mirror 0
    write_reg(cart, 0xE000, 0x05);  // PRG bank 5
    // Begin a partial serial write: two bits clocked into the shift register
    // without completing. Those bits are part of the state.
    cart.write_prg(0xE000, 0x01);
    cart.write_prg(0xE000, 0x00);
    bluenes::ByteWriter w;
    check(cart.serialize(w), "serialize after partial write");
    const auto bytes = w.data();

    bluenes::Cartridge cart2;
    check(cart2.load_rom(make_mmc1_image(true), &err), "load second");
    bluenes::ByteReader r(bytes.data(), bytes.size());
    check(cart2.deserialize(r, &err), "deserialize");
    // The bank selection (PRG mode 3, bank 5) must be restored so $8000 in
    // cart2 shows the same byte as cart's $8000.
    check(cart2.prg_read(0x8000) == cart.prg_read(0x8000),
          "$8000 window bank restored");
    // Now finish the partial serial write in cart2 with three more bits to
    // complete a five-bit value (bits so far 1,0; continue with 1,0,1 ->
    // value 0b10101 = 0x15). Then the PRG register in cart2 should match
    // the register in a cart that received the same total five bits.
    bluenes::Cartridge cart3;
    check(cart3.load_rom(make_mmc1_image(true), &err), "load third");
    write_reg(cart3, 0x8000, 0x0C);
    write_reg(cart3, 0xE000, 0x05);
    cart3.write_prg(0xE000, 0x01);
    cart3.write_prg(0xE000, 0x00);
    cart3.write_prg(0xE000, 0x01);
    cart3.write_prg(0xE000, 0x00);
    cart3.write_prg(0xE000, 0x01);
    // Continue the same three writes on the deserialized cart2.
    cart2.write_prg(0xE000, 0x01);
    cart2.write_prg(0xE000, 0x00);
    cart2.write_prg(0xE000, 0x01);
    // Compare: PRG register value at the class level via mmc1().prg_reg().
    check(cart2.mmc1().prg_reg() == cart3.mmc1().prg_reg(),
          "partial serial write completes to the same PRG register");
}

void test_wrong_descriptor_rejected_without_mutation() {
    // Build one cartridge with CHR RAM (chr_is_ram true, chr size 8192),
    // serialize, then deserialize into a cartridge with CHR ROM (chr size
    // 8192 as ROM; chr_is_ram false, so expected CHR RAM size is 0). The
    // state's chr_ram length (8192) does not match expected 0 -> reject,
    // and target must be unchanged (its CHR ROM bytes intact).
    bluenes::Cartridge src;
    std::string err;
    check(src.load_rom(make_mmc1_image(true), &err), "src chr-ram load");
    src.chr_write(0x0000, 0x77);
    bluenes::ByteWriter w;
    check(src.serialize(w), "src serialize");

    bluenes::Cartridge dst;
    check(dst.load_rom(make_mmc1_image(false), &err), "dst chr-rom load");
    const std::uint8_t keep_chr0 = dst.chr_read(0x0000);
    const std::uint8_t keep_chr1 = dst.chr_read(0x0001);
    check(keep_chr0 == 0x00, "dst chr rom byte 0 = 0x00 (from image)");
    check(keep_chr1 == 0x01, "dst chr rom byte 1 = 0x01 (from image)");

    bluenes::ByteReader r(w.data().data(), w.data().size());
    check(!dst.deserialize(r, &err), "mismatched chr descriptor rejected");
    check(dst.chr_read(0x0000) == keep_chr0 && dst.chr_read(0x0001) == keep_chr1,
          "dst CHR ROM unchanged after rejection");
    // PRG RAM of dst should also be zero (fresh cartridge); the state's
    // PRG RAM should not have been applied.
    write_reg(dst, 0x8000, 0x0C);
    write_reg(dst, 0xE000, 0x00);  // enable WRAM
    check(dst.prg_ram_read(0x6000) == 0, "dst prg ram unchanged after rejection");
}

void test_chr_rom_not_modified_by_deserialize() {
    // Same ROM type (CHR ROM) both sides; state's chr_ram size is 0 so the
    // deserializer must not touch chr_ (the ROM image).
    bluenes::Cartridge a;
    std::string err;
    check(a.load_rom(make_mmc1_image(false), &err), "load chr-rom a");
    bluenes::ByteWriter w;
    check(a.serialize(w), "serialize chr-rom");
    bluenes::Cartridge b;
    check(b.load_rom(make_mmc1_image(false), &err), "load chr-rom b");
    const std::uint8_t b0 = b.chr_read(0x0000);
    const std::uint8_t b1 = b.chr_read(0x00FF);
    bluenes::ByteReader r(w.data().data(), w.data().size());
    check(b.deserialize(r, &err), "deserialize chr-rom");
    check(b.chr_read(0x0000) == b0 && b.chr_read(0x00FF) == b1,
          "chr ROM bytes untouched by deserialize");
}

}  // namespace

int main() {
    test_prg_ram_roundtrip();
    test_chr_ram_roundtrip();
    test_partial_serial_bank_switching_roundtrip();
    test_wrong_descriptor_rejected_without_mutation();
    test_chr_rom_not_modified_by_deserialize();
    if (failures != 0) {
        std::cerr << "save_state_cartridge_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "save_state_cartridge_test: PASS\n";
    return 0;
}
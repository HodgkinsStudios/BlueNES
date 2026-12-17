#include "bluenes/core.hpp"
#include "bluenes/save_state_file.hpp"
#include "bluenes/save_state_io.hpp"

#include <cstring>
#include <string>
#include <vector>

namespace bluenes {

namespace {

constexpr const char* kTagCpu = "CPU ";
constexpr const char* kTagCtl = "CTL ";
constexpr const char* kTagDma = "DMA ";
constexpr const char* kTagApu = "APU ";
constexpr const char* kTagBus = "BUS ";
constexpr const char* kTagPpu = "PPU ";
constexpr const char* kTagCrt = "CRT ";
constexpr const char* kTagCor = "COR ";

// Verify that a chunk exists, has exact expected length, and if the decoder
// consumes from a reader over that payload, nothing remains.
bool check_chunk_exact(const SaveStateChunk* c, std::size_t expected_len,
                       const char* tag, std::string* error) {
    if (!c) { if (error) *error = std::string("missing chunk ") + tag; return false; }
    if (c->payload.size() != expected_len) {
        if (error) *error = std::string("chunk ") + tag + " wrong length";
        return false;
    }
    return true;
}

}  // namespace

std::string Core::state_rom_key() const { return state_rom_key_; }

bool Core::encode_state_chunks(std::vector<SaveStateChunk>& out,
                               std::string* error) const {
    ByteWriter w;
    out.clear();
    out.reserve(8);
    auto push = [&out](const char* tag, const std::vector<std::uint8_t>& bytes) {
        SaveStateChunk c;
        std::memcpy(c.tag, tag, 4);
        c.payload = bytes;
        out.push_back(std::move(c));
    };
    w.clear(); if (!cpu_.serialize(w))       { if (error) *error = "cpu encode"; return false; }       push(kTagCpu, w.data());
    w.clear(); if (!controller_.serialize(w)){ if (error) *error = "ctl encode"; return false; }       push(kTagCtl, w.data());
    w.clear(); if (!dma_.serialize(w))       { if (error) *error = "dma encode"; return false; }       push(kTagDma, w.data());
    w.clear(); if (!apu_.serialize(w))       { if (error) *error = "apu encode"; return false; }       push(kTagApu, w.data());
    w.clear(); if (!bus_.serialize(w))       { if (error) *error = "bus encode"; return false; }       push(kTagBus, w.data());
    w.clear(); if (!ppu_.serialize(w))       { if (error) *error = "ppu encode"; return false; }       push(kTagPpu, w.data());
    w.clear(); if (!cartridge_.serialize(w)) { if (error) *error = "crt encode"; return false; }       push(kTagCrt, w.data());
    w.clear();
    w.u64(ppu_dots_this_frame_);
    w.u64(ppu_frames_);
    push(kTagCor, w.data());
    return true;
}

bool Core::decode_and_commit_state(const std::vector<SaveStateChunk>& chunks,
                                   std::string* error) {
    // 1) Locate the eight required chunks; any unknown chunk is rejected.
    if (chunks.size() != 8) {
        if (error) *error = "state: expected exactly 8 chunks";
        return false;
    }
    const SaveStateChunk* c_cpu = nullptr;
    const SaveStateChunk* c_ctl = nullptr;
    const SaveStateChunk* c_dma = nullptr;
    const SaveStateChunk* c_apu = nullptr;
    const SaveStateChunk* c_bus = nullptr;
    const SaveStateChunk* c_ppu = nullptr;
    const SaveStateChunk* c_crt = nullptr;
    const SaveStateChunk* c_cor = nullptr;
    for (const auto& ch : chunks) {
        if      (std::memcmp(ch.tag, kTagCpu, 4) == 0) { if (c_cpu) { if (error)*error="dup CPU "; return false; } c_cpu = &ch; }
        else if (std::memcmp(ch.tag, kTagCtl, 4) == 0) { if (c_ctl) { if (error)*error="dup CTL "; return false; } c_ctl = &ch; }
        else if (std::memcmp(ch.tag, kTagDma, 4) == 0) { if (c_dma) { if (error)*error="dup DMA "; return false; } c_dma = &ch; }
        else if (std::memcmp(ch.tag, kTagApu, 4) == 0) { if (c_apu) { if (error)*error="dup APU "; return false; } c_apu = &ch; }
        else if (std::memcmp(ch.tag, kTagBus, 4) == 0) { if (c_bus) { if (error)*error="dup BUS "; return false; } c_bus = &ch; }
        else if (std::memcmp(ch.tag, kTagPpu, 4) == 0) { if (c_ppu) { if (error)*error="dup PPU "; return false; } c_ppu = &ch; }
        else if (std::memcmp(ch.tag, kTagCrt, 4) == 0) { if (c_crt) { if (error)*error="dup CRT "; return false; } c_crt = &ch; }
        else if (std::memcmp(ch.tag, kTagCor, 4) == 0) { if (c_cor) { if (error)*error="dup COR "; return false; } c_cor = &ch; }
        else { if (error) *error = "state: unknown chunk tag"; return false; }
    }
    if (!c_cpu || !c_ctl || !c_dma || !c_apu || !c_bus || !c_ppu || !c_crt || !c_cor) {
        if (error) *error = "state: missing required chunk";
        return false;
    }

    // 2) Decode every chunk into scratch copies that hold the same runtime
    // wiring as the live subsystems. None of these decodes can invoke
    // callbacks; they only assign fields.
    // Scratch decodes only assign fields. The scratch CPU has no callbacks
    // attached: decode never executes an instruction, and no test callback
    // is bound to the live bus through a scratch object.
    Cpu scratch_cpu;
    Controller scratch_ctl;
    Dma scratch_dma;
    Apu scratch_apu;
    Ppu scratch_ppu(cartridge_);
    Bus scratch_bus(cartridge_, controller_, ppu_, nullptr);
    // Cartridge is copyable by value; a copy of the live cartridge gives the
    // scratch decoder the immutable descriptor (ROM buffers, sizes, mapper
    // fields) it needs to validate the CRT chunk's PRG RAM / CHR RAM / MMC1
    // payload exactly the same way the live commit will, without touching
    // the live cartridge.
    Cartridge scratch_crt = cartridge_;
    // For exact-length cross-checks between Core and PPU temporal fields,
    // we first decode the COR chunk to get the Core's dots/frames and the
    // PPU chunk to get dot_/frame_ from the PPU. The two must be consistent:
    // the COR.ppu_frames must equal the PPU's frame_.
    {
        ByteReader r(c_cor->payload.data(), c_cor->payload.size());
        if (c_cor->payload.size() != 16) { if (error)*error="state: COR chunk wrong length"; return false; }
        (void)r.u64();  // ppu_dots_this_frame (validated below)
        (void)r.u64();  // ppu_frames
    }
    {
        ByteReader r(c_cpu->payload.data(), c_cpu->payload.size());
        if (!scratch_cpu.deserialize(r, error)) return false;
        if (r.remaining() != 0) { if (error) *error = "state: CPU trailing bytes"; return false; }
    }
    {
        ByteReader r(c_ctl->payload.data(), c_ctl->payload.size());
        if (!scratch_ctl.deserialize(r, error)) return false;
        if (r.remaining() != 0) { if (error) *error = "state: CTL trailing bytes"; return false; }
    }
    {
        ByteReader r(c_dma->payload.data(), c_dma->payload.size());
        if (!scratch_dma.deserialize(r, error)) return false;
        if (r.remaining() != 0) { if (error) *error = "state: DMA trailing bytes"; return false; }
    }
    {
        ByteReader r(c_apu->payload.data(), c_apu->payload.size());
        if (!scratch_apu.deserialize(r, error)) return false;
        if (r.remaining() != 0) { if (error) *error = "state: APU trailing bytes"; return false; }
    }
    {
        ByteReader r(c_bus->payload.data(), c_bus->payload.size());
        if (!scratch_bus.deserialize(r, error)) return false;
        if (r.remaining() != 0) { if (error) *error = "state: BUS trailing bytes"; return false; }
    }
    {
        ByteReader r(c_ppu->payload.data(), c_ppu->payload.size());
        if (!scratch_ppu.deserialize(r, error)) return false;
        if (r.remaining() != 0) { if (error) *error = "state: PPU trailing bytes"; return false; }
    }
    // Decode the CRT chunk into the scratch copy of the live cartridge.
    // Cartridge::deserialize validates PRG RAM size, CHR RAM size, MMC1
    // register bit ranges, and requires zero trailing bytes; because the
    // scratch is a value copy, all its immutable fields are the live ones
    // and the decode validates against the same descriptor the live commit
    // will use.
    {
        ByteReader r(c_crt->payload.data(), c_crt->payload.size());
        if (!scratch_crt.deserialize(r, error)) return false;
        if (r.remaining() != 0) { if (error) *error = "state: CRT trailing bytes"; return false; }
    }
    // Decode the COR chunk into candidate Core temporal fields.
    std::uint64_t n_dots = 0, n_frames = 0;
    {
        ByteReader r(c_cor->payload.data(), c_cor->payload.size());
        if (c_cor->payload.size() != 16) { if (error)*error="state: COR wrong length"; return false; }
        n_dots = r.u64();
        n_frames = r.u64();
        if (!r.ok() || r.remaining() != 0) { if (error)*error="state: COR trailing"; return false; }
    }
    // Cross-check both temporal counters against the PPU chunk. The PPU's
    // dot_ is the frame-local dot position; the Core's ppu_dots_this_frame_
    // is the same counter maintained by the Core. They must be equal, and
    // the Core's ppu_frames_ must equal the PPU's frame_.
    {
        ByteReader r(c_ppu->payload.data(), c_ppu->payload.size());
        const std::uint64_t ppu_dot = r.u64();
        const std::uint64_t ppu_frame = r.u64();
        if (!r.ok()) { if (error)*error="state: PPU temporal read failed"; return false; }
        if (ppu_dot != n_dots) {
            if (error) *error = "state: Core ppu_dots_this_frame != PPU dot_";
            return false;
        }
        if (ppu_frame != n_frames) {
            if (error) *error = "state: Core ppu_frames != PPU frame_";
            return false;
        }
        // The PPU dot_ itself was already range-checked by Ppu::deserialize
        // in the scratch pass (0..89341); that check is preserved by the
        // scratch_ppu decode above, so the COR value is implicitly in range
        // when it matches ppu_dot here.
    }

    // 3) Commit: every chunk has been validated. Now decode each directly
    // into the live object (they cannot fail because they just succeeded on
    // the identical bytes into scratch). Cartridge decode is last.
    {
        ByteReader r(c_cpu->payload.data(), c_cpu->payload.size());
        if (!cpu_.deserialize(r, error)) return false;
    }
    {
        ByteReader r(c_ctl->payload.data(), c_ctl->payload.size());
        if (!controller_.deserialize(r, error)) return false;
    }
    {
        ByteReader r(c_dma->payload.data(), c_dma->payload.size());
        if (!dma_.deserialize(r, error)) return false;
    }
    {
        ByteReader r(c_apu->payload.data(), c_apu->payload.size());
        if (!apu_.deserialize(r, error)) return false;
    }
    {
        ByteReader r(c_bus->payload.data(), c_bus->payload.size());
        if (!bus_.deserialize(r, error)) return false;
    }
    {
        ByteReader r(c_ppu->payload.data(), c_ppu->payload.size());
        if (!ppu_.deserialize(r, error)) return false;
    }
    // CRT is committed last from the already-validated scratch copy. Move
    // only the mutable fields (prg_ram_, chr_ when RAM, mmc1_) — copy of
    // immutable ROM buffers and mapper metadata means we can safely move the
    // whole scratch into the live cartridge, and the existing cartridge_
    // object address stays the same (Bus/Ppu hold Cartridge& references to
    // it, which are preserved because we assign into the object, not
    // replace it).
    cartridge_ = std::move(scratch_crt);
    ppu_dots_this_frame_ = n_dots;
    ppu_frames_ = n_frames;
    return true;
}

bool Core::save_state(int slot, std::string* error) {
    if (!cartridge_.loaded()) {
        if (error) *error = "save_state: no ROM loaded";
        return false;
    }
    if (state_rom_key_.size() != 16) {
        if (error) *error = "save_state: ROM identity not established";
        return false;
    }
    const std::string root = battery_store_.root().empty()
        ? BatteryStore::default_root() : battery_store_.root();
    if (root.empty()) {
        if (error) *error = "save_state: save root unavailable";
        return false;
    }
    const std::string path = save_state_path(root, state_rom_key_, slot);
    if (path.empty()) {
        if (error) *error = "save_state: slot must be 1..4";
        return false;
    }
    std::vector<SaveStateChunk> chunks;
    if (!encode_state_chunks(chunks, error)) return false;
    std::vector<std::uint8_t> file_bytes;
    if (!serialize_save_state(state_rom_key_, kSaveStateFormatVersion,
                              chunks, file_bytes, error)) {
        return false;
    }
    return save_state_write_file(path, file_bytes, error);
}

bool Core::load_state(int slot, std::string* error) {
    if (!cartridge_.loaded()) {
        if (error) *error = "load_state: no ROM loaded";
        return false;
    }
    if (state_rom_key_.size() != 16) {
        if (error) *error = "load_state: ROM identity not established";
        return false;
    }
    const std::string root = battery_store_.root().empty()
        ? BatteryStore::default_root() : battery_store_.root();
    if (root.empty()) {
        if (error) *error = "load_state: save root unavailable";
        return false;
    }
    const std::string path = save_state_path(root, state_rom_key_, slot);
    if (path.empty()) {
        if (error) *error = "load_state: slot must be 1..4";
        return false;
    }
    std::vector<std::uint8_t> file_bytes;
    if (!save_state_read_file(path, file_bytes, error)) return false;
    std::vector<SaveStateChunk> chunks;
    if (!deserialize_save_state(file_bytes.data(), file_bytes.size(),
                                state_rom_key_, kSaveStateFormatVersion,
                                chunks, error)) {
        return false;
    }
    return decode_and_commit_state(chunks, error);
}

}  // namespace bluenes
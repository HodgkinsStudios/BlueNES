#include "bluenes/save_state_file.hpp"
#include "bluenes/save_state_io.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

std::string make_temp_root() {
    std::string tmpl = "/tmp/bluenes_state_test_XXXXXX";
    std::vector<char> b(tmpl.begin(), tmpl.end());
    b.push_back('\0');
    char* d = ::mkdtemp(b.data());
    return d ? std::string(d) : std::string();
}
void rm_tree(const std::string& r) {
    const std::string cmd = "rm -rf '" + r + "'";
    (void)std::system(cmd.c_str());
}

// Rebuild the trailing checksum over an arbitrary synthetic body so a
// deliberately malformed-chunk fixture can pass the checksum and reach the
// chunk parser.
std::vector<std::uint8_t> rebuild_checksum(std::vector<std::uint8_t> body) {
    const std::uint64_t h = bluenes::fnv1a64(body.data(), body.size());
    body.push_back(static_cast<std::uint8_t>(h & 0xFF));
    body.push_back(static_cast<std::uint8_t>((h >> 8) & 0xFF));
    body.push_back(static_cast<std::uint8_t>((h >> 16) & 0xFF));
    body.push_back(static_cast<std::uint8_t>((h >> 24) & 0xFF));
    return body;
}

void test_fnv_known_vector() {
    // Standard FNV-1a-64 of the empty string is the offset basis.
    check(bluenes::fnv1a64(nullptr, 0) == 14695981039346656037ULL,
          "FNV-1a-64 offset basis on empty");
    // Known FNV-1a-64 of "a" = 0xaf63dc4c8601ec8c.
    const std::uint8_t a = 'a';
    check(bluenes::fnv1a64(&a, 1) == 0xaf63dc4c8601ec8cULL,
          "FNV-1a-64 of 'a'");
}

void test_real_magic_and_le_bytes() {
    std::vector<bluenes::SaveStateChunk> chunks(1);
    std::memcpy(chunks[0].tag, "CPU ", 4);
    chunks[0].payload = {0x01, 0x02};
    std::vector<std::uint8_t> out;
    std::string err;
    check(bluenes::serialize_save_state("0123456789abcdef", 1, chunks, out, &err),
          "serialize ok");
    // First four bytes are 'B','L','N','S'.
    check(out.size() >= 4 && out[0] == 'B' && out[1] == 'L' &&
          out[2] == 'N' && out[3] == 'S', "magic bytes are B L N S");
    check(out[4] == 1, "version byte is 1");
}

void test_valid_roundtrip_and_chunk() {
    std::vector<bluenes::SaveStateChunk> chunks;
    bluenes::SaveStateChunk c;
    std::memcpy(c.tag, "CPU ", 4);
    c.payload = {0xDE, 0xAD, 0xBE, 0xEF};
    chunks.push_back(c);
    std::vector<std::uint8_t> out;
    std::string err;
    check(bluenes::serialize_save_state("aaaaaaaaaaaaaaaa", 1, chunks, out, &err),
          "serialize");
    std::vector<bluenes::SaveStateChunk> parsed;
    check(bluenes::deserialize_save_state(out.data(), out.size(),
                                          "aaaaaaaaaaaaaaaa", 1, parsed, &err),
          "deserialize");
    check(parsed.size() == 1, "one chunk parsed");
    const auto* got = bluenes::find_chunk(parsed, "CPU ");
    check(got && got->payload == chunks[0].payload, "chunk payload round-trips");
    // Rejection leaves out unchanged.
    parsed.clear();
    parsed.push_back(bluenes::SaveStateChunk{});
    std::memcpy(parsed[0].tag, "KEEP", 4);
    check(!bluenes::deserialize_save_state(out.data(), out.size(),
                                           "aaaaaaaaaaaaaaaa", 2, parsed, &err),
          "version mismatch rejected");
    check(parsed.size() == 1 && std::memcmp(parsed[0].tag, "KEEP", 4) == 0,
          "out unchanged on version rejection");
    check(!bluenes::deserialize_save_state(out.data(), out.size(),
                                           "bbbbbbbbbbbbbbbb", 1, parsed, &err),
          "wrong rom key rejected");
    check(parsed.size() == 1 && std::memcmp(parsed[0].tag, "KEEP", 4) == 0,
          "out unchanged on wrong rom key");
}

void test_corrupt_checksum_and_truncation() {
    std::vector<bluenes::SaveStateChunk> chunks(1);
    std::memcpy(chunks[0].tag, "CPU ", 4);
    chunks[0].payload = {0x42};
    std::vector<std::uint8_t> out;
    std::string err;
    check(bluenes::serialize_save_state("cccccccccccccccc", 1, chunks, out, &err),
          "serialize");
    auto bad = out;
    bad.back() ^= 0xFF;  // flip a checksum byte
    std::vector<bluenes::SaveStateChunk> parsed;
    check(!bluenes::deserialize_save_state(bad.data(), bad.size(),
                                           "cccccccccccccccc", 1, parsed, &err),
          "corrupt checksum rejected");
    check(parsed.empty(), "out unchanged on bad checksum");
    auto short_file = out;
    short_file.resize(short_file.size() - 3);
    check(!bluenes::deserialize_save_state(short_file.data(), short_file.size(),
                                           "cccccccccccccccc", 1, parsed, &err),
          "truncated file rejected");
}

void test_duplicate_tags_rejected_both_ways() {
    std::vector<bluenes::SaveStateChunk> chunks(2);
    std::memcpy(chunks[0].tag, "DUP ", 4); chunks[0].payload = {1};
    std::memcpy(chunks[1].tag, "DUP ", 4); chunks[1].payload = {2};
    std::vector<std::uint8_t> out;
    std::string err;
    check(!bluenes::serialize_save_state("dddddddddddddddd", 1, chunks, out, &err),
          "serialize rejects duplicate tags");
    // Hand-build a body with duplicates and a valid checksum to test the
    // deserializer independent of the serializer.
    bluenes::ByteWriter w;
    w.u32(bluenes::kSaveStateMagic);
    w.u8(1);
    w.bytes("dddddddddddddddd", 16);
    w.u16(2);
    w.u8('D'); w.u8('U'); w.u8('P'); w.u8(' ');
    w.u32(1); w.u8(1);
    w.u8('D'); w.u8('U'); w.u8('P'); w.u8(' ');
    w.u32(1); w.u8(2);
    const auto bytes = rebuild_checksum(w.data());
    std::vector<bluenes::SaveStateChunk> parsed;
    check(!bluenes::deserialize_save_state(bytes.data(), bytes.size(),
                                           "dddddddddddddddd", 1, parsed, &err),
          "deserialize rejects duplicate tags");
}

void test_malformed_key_and_chunk_bounds() {
    std::vector<bluenes::SaveStateChunk> chunks(1);
    std::memcpy(chunks[0].tag, "CPU ", 4); chunks[0].payload = {1};
    std::vector<std::uint8_t> out; std::string err;
    check(!bluenes::serialize_save_state("0123456789ABCDEF", 1, chunks, out, &err),
          "uppercase key rejected");
    check(!bluenes::serialize_save_state("0123456789abcde", 1, chunks, out, &err),
          "15-char key rejected");
    check(bluenes::save_state_path("/tmp", "0123456789abcdef", 5).empty(),
          "slot 5 rejected");
    check(bluenes::save_state_path("/tmp", "0123456789abcdef", 0).empty(),
          "slot 0 rejected");
    // Chunk length lying beyond the file: checksum valid, body malformed.
    bluenes::ByteWriter w;
    w.u32(bluenes::kSaveStateMagic); w.u8(1);
    w.bytes("eeeeeeeeeeeeeeee", 16);
    w.u16(1);
    w.u8('C'); w.u8('P'); w.u8('U'); w.u8(' ');
    w.u32(999);  // claims 999 bytes but there are none
    const auto bytes = rebuild_checksum(w.data());
    std::vector<bluenes::SaveStateChunk> parsed;
    check(!bluenes::deserialize_save_state(bytes.data(), bytes.size(),
                                           "eeeeeeeeeeeeeeee", 1, parsed, &err),
          "chunk length past EOF rejected");
}

void test_oversize_rejected() {
    // A single chunk payload larger than 16 MiB.
    bluenes::SaveStateChunk big;
    std::memcpy(big.tag, "BIG ", 4);
    big.payload.assign(17u * 1024u * 1024u, 0);
    std::vector<bluenes::SaveStateChunk> chunks{big};
    std::vector<std::uint8_t> out; std::string err;
    check(!bluenes::serialize_save_state("ffffffffffffffff", 1, chunks, out, &err),
          "oversize payload rejected");
    // Deserialize refuses a file over the cap without interpreting it.
    std::vector<std::uint8_t> huge(17u * 1024u * 1024u, 0);
    std::vector<bluenes::SaveStateChunk> parsed;
    check(!bluenes::deserialize_save_state(huge.data(), huge.size(),
                                           "ffffffffffffffff", 1, parsed, &err),
          "oversize file rejected");
}

void test_rom_identity_differs_with_same_prg_different_chr() {
    // Same PRG bytes, different CHR bytes: the identity is over the whole
    // file, so the two must produce different keys.
    std::vector<std::uint8_t> a = {'N','E','S',0x1A, 0x01,0x01,0x00,0x00,
                                   0,0,0,0,0,0,0,0};
    a.insert(a.end(), 4096, 0xAA);  // PRG
    a.insert(a.end(), 1024, 0x11);  // CHR
    std::vector<std::uint8_t> b = a;
    b[b.size() - 1] = 0x22;         // only the last CHR byte differs
    const std::string ka = bluenes::derive_state_key_from_rom_file(a.data(), a.size());
    const std::string kb = bluenes::derive_state_key_from_rom_file(b.data(), b.size());
    check(ka.size() == 16 && kb.size() == 16, "keys are 16 hex chars");
    check(ka != kb, "different CHR gives different state key");
}

void test_slot_isolation_and_file_io() {
    const std::string root = make_temp_root();
    if (root.empty()) { check(false, "temp root"); return; }
    std::vector<bluenes::SaveStateChunk> chunks(1);
    std::memcpy(chunks[0].tag, "CPU ", 4);
    chunks[0].payload = {0x77};
    std::vector<std::uint8_t> out; std::string err;
    check(bluenes::serialize_save_state("1111111111111111", 1, chunks, out, &err),
          "serialize");
    const std::string p1 = bluenes::save_state_path(root, "1111111111111111", 1);
    const std::string p4 = bluenes::save_state_path(root, "1111111111111111", 4);
    check(!p1.empty() && !p4.empty() && p1 != p4, "slots 1 and 4 have distinct paths");
    check(bluenes::save_state_write_file(p1, out, &err), "write slot 1");
    std::vector<std::uint8_t> read_back;
    check(bluenes::save_state_read_file(p1, read_back, &err), "read slot 1");
    check(read_back == out, "slot 1 round-trips bytes");
    // Slot 4 not written yet: read must fail and leave out untouched.
    std::vector<std::uint8_t> untouched = {9,9,9};
    check(!bluenes::save_state_read_file(p4, untouched, &err), "slot 4 absent");
    check(untouched == std::vector<std::uint8_t>({9,9,9}),
          "out unchanged when read fails");
    // A second write to the same path replaces atomically.
    chunks[0].payload = {0x88};
    std::vector<std::uint8_t> out2; std::string err2;
    check(bluenes::serialize_save_state("1111111111111111", 1, chunks, out2, &err2),
          "serialize v2");
    check(bluenes::save_state_write_file(p1, out2, &err), "write slot 1 again");
    check(bluenes::save_state_read_file(p1, read_back, &err), "read slot 1 again");
    check(read_back == out2, "slot 1 replaced");
    rm_tree(root);
}

}  // namespace

int main() {
    test_fnv_known_vector();
    test_real_magic_and_le_bytes();
    test_valid_roundtrip_and_chunk();
    test_corrupt_checksum_and_truncation();
    test_duplicate_tags_rejected_both_ways();
    test_malformed_key_and_chunk_bounds();
    test_oversize_rejected();
    test_rom_identity_differs_with_same_prg_different_chr();
    test_slot_isolation_and_file_io();
    if (failures != 0) {
        std::cerr << "save_state_file_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "save_state_file_test: PASS\n";
    return 0;
}
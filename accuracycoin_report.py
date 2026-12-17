#!/usr/bin/env python3
"""Extract per-test results from AccuracyCoin's RAM dump.

Reads the asm source for symbol definitions and the test table, then reads a
2048-byte CPU RAM dump from --dump-ram (addresses $0000..$07FF). Preserves
table order; per test prints initial quoted title, page/category, raw result
byte and verdict; then checks the ROM aggregate counters against the tally.

Usage:
    python3 accuracycoin_report.py accuracycoin.asm ram_dump.bin
"""

import re
import sys

RESULT_LO = 0x0400
RESULT_HI = 0x0498

# result_Name = $04XX   (whole-line symbol definition)
RESULT_DEF_RE = re.compile(r'^\s*result_([A-Za-z0-9_]+)\s*=\s*\$([0-9A-Fa-f]+)',
                           re.MULTILINE)

# Suite_<label>  page markers inside TestPages
SUITE_RE = re.compile(r'^\s*Suite_([A-Za-z0-9_]+)\s*:?\s*$', re.MULTILINE)

# TableTable:  .word Suite_A, Suite_B, ...  EndTableTable:
TABLE_TABLE_BLOCK = re.compile(
    r'^TableTable\s*:(.*?)^EndTableTable\s*:', re.MULTILINE | re.DOTALL)
WORD_RE = re.compile(r'\.word\s+([^\s;]+)')

# TestPages: block begins at ^TestPages: and ends just before
# ^AutomaticallyRunEveryTestInROM:
TEST_PAGES_BLOCK = re.compile(
    r'^TestPages\s*:(.*?)(?=^AutomaticallyRunEveryTestInROM\s*:)',
    re.MULTILINE | re.DOTALL)

# Row lines start (after indent) with table, tblf1, tblf2
ROW_LINE_RE = re.compile(r'^\s+(?:table|tblf1|tblf2)\s+')

# Row shape: ... , result_<Ident>, <RoutineIdent> [; comment]
ROW_RESULT_RE = re.compile(
    r',\s*result_([A-Za-z0-9_]+)\s*,\s*([A-Za-z_][A-Za-z0-9_]*)\s*(?:;.*)?$')

# Leading quoted title, e.g.  tblf2 "$03   SLO", str_Indirect, ...
ROW_TITLE_RE = re.compile(r'"([^"]*)"')


def parse_source(path):
    with open(path, 'r', encoding='utf-8', errors='replace') as f:
        text = f.read()

    result_addr = {}
    for m in RESULT_DEF_RE.finditer(text):
        result_addr[m.group(1)] = int(m.group(2), 16)

    tt = TABLE_TABLE_BLOCK.search(text)
    if not tt:
        raise RuntimeError('TableTable/EndTableTable block not found')
    pages = []
    for tok in WORD_RE.findall(tt.group(1)):
        tok = tok.rstrip(',')
        if tok.lower().startswith('suite_'):
            pages.append(tok)

    tp = TEST_PAGES_BLOCK.search(text)
    if not tp:
        raise RuntimeError('TestPages/AutomaticallyRunEveryTestInROM block not found')
    tp_text = tp.group(1)

    # Split TestPages into pages by Suite_<name> markers, preserving order.
    markers = list(SUITE_RE.finditer(tp_text))
    rows = []
    for i, m in enumerate(markers):
        suite_name = 'Suite_' + m.group(1)
        start = m.end()
        end = markers[i + 1].start() if i + 1 < len(markers) else len(tp_text)
        body = tp_text[start:end]
        for line in body.splitlines():
            if not ROW_LINE_RE.match(line):
                continue
            rm = ROW_RESULT_RE.search(line)
            if not rm:
                continue
            rname, routine = rm.group(1), rm.group(2)
            tm = ROW_TITLE_RE.search(line)
            title = tm.group(1) if tm else ''
            rows.append((suite_name, title, routine, rname))
    return result_addr, pages, rows


def load_dump(path):
    with open(path, 'rb') as f:
        data = f.read()
    if len(data) != 2048:
        raise RuntimeError('RAM dump is %d bytes, expected 2048' % len(data))
    return data


def classify(raw):
    if raw == 0xFF:
        return 'SKIP'
    if raw & 0x01:
        return 'PASS'
    return 'FAIL'


def main(argv):
    if len(argv) != 3:
        sys.stderr.write('usage: accuracycoin_report.py accuracycoin.asm ram_dump.bin\n')
        return 2
    src_path, dump_path = argv[1], argv[2]

    result_addr, pages, rows = parse_source(src_path)
    dump = load_dump(dump_path)

    print('pages (TableTable order): %s' % ', '.join(pages))
    print('rows parsed: %d' % len(rows))
    print('result symbols defined: %d' % len(result_addr))

    pass_n = 0
    fail_n = 0
    skip_n = 0
    for (suite, title, routine, rname) in rows:
        addr = result_addr.get(rname)
        if addr is None:
            print('%-14s %-24s %-30s MISSING-SYMBOL' % (suite, routine, title))
            sys.stderr.write('FAIL CLOSED: unknown result symbol %s\n' % rname)
            return 1
        # Draw-only entries: high byte of result address is page $03.
        if (addr >> 8) == 3:
            print('%-14s %-24s %-30s DRAW-ONLY $%04X' % (suite, routine, title, addr))
            continue
        if not (RESULT_LO <= addr <= RESULT_HI):
            print('%-14s %-24s %-30s OUT-OF-RANGE $%04X' % (suite, routine, title, addr))
            sys.stderr.write('FAIL CLOSED: result address $%04X outside $0400..$0498\n' % addr)
            return 1
        raw = dump[addr]
        verdict = classify(raw)
        if verdict == 'PASS':
            pass_n += 1
        elif verdict == 'FAIL':
            fail_n += 1
        else:
            skip_n += 1
        print('%-14s %-24s %-30s %-4s raw=$%02X' %
              (suite, routine, title, verdict, raw))

    print('tally: pass=%d fail=%d skip=%d total=%d' %
          (pass_n, fail_n, skip_n, pass_n + fail_n + skip_n))

    # ROM aggregate counters (as documented):
    #   $37 = total counted (pass+fail+skip)
    #   $38 = pass count (bit0 set, excluding FF skips)
    #   $3F = number of FF-skipped entries
    rom_pass = dump[0x038]
    rom_total = dump[0x037]
    rom_skip = dump[0x03F]
    print('ROM aggregate: $38(pass)=%d $37(total)=%d $3F(skip)=%d' %
          (rom_pass, rom_total, rom_skip))

    if rom_pass != pass_n or rom_total != (pass_n + fail_n + skip_n) or rom_skip != skip_n:
        sys.stderr.write(
            'AGGREGATE MISMATCH: script=%d/%d/%d  ROM=%d/%d/%d\n' % (
                pass_n, pass_n + fail_n + skip_n, skip_n,
                rom_pass, rom_total, rom_skip))
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
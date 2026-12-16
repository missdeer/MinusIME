#!/usr/bin/env python3
"""Decode Baidu Wubi (百度五笔) wbdict.dat.tmp into word, code, frequency.

Usage:
    python -I baidu_wubi.py [wbdict.dat.tmp] [-o out.txt]

Output is UTF-8, tab separated: word, wubi code (letters a-y), frequency.

Container format (Baidu 0xBDBA1D56 family, wubi variant 0x564AAEE7)
--------------------------------------------------------------------
wbdict shares the first magic 0xBDBA1D56 and the fixed 1584+3072 byte
tables with the Pinyin rawdict, but has its own second magic, header
offsets and record semantics.  Nothing below is reused from the Pinyin
transform except the container style: section sizes come from the header,
the file ends in a 4-byte byte-sum checksum, and the 13-byte character
records use an XOR reading group.

Header (little endian):
    0x00 u32 magic1 0xBDBA1D56
    0x04 u32 magic2 0x564AAEE7
    0x08 u32 0
    0x0C u32 character record count (24985 here)
    0x10 u32 83459 (unused)
    0x14 u16 13427, 0x16 u16 40870 (used in the size equation)
    0x18 u32 108044 (used in the size equation)
    0x1C..0x20 unused counters
    0x24 u32 section A size (183689 here)
    0x28 u32 two-character pool size (626390 here)
    0x2C u32 section C size (82359 here)
    0x30 u32 term stream size (181346 here)
    0x34 u32 directory size (462790 here)

Exact size equation (verified against the loader and EOF):
    expected = 0x38 + 0x630 + 0xC00 + 13*n_chars
               + A + pool + C + terms
               + 3*(u16@0x16 - u16@0x14) + 3*u32@0x18
               + 104 + 2704 + directory + 4
Checksum: sum(data[:-4]) & 0xFFFFFFFF == u32 at len-4.

Sections, in order:
    0x38        1584-byte fixed table
    +1584       3072-byte per-file table
    then        13-byte character records
    then        section A (index/trie, not needed to extract words)
    then        two-character pool (u32 self-size, then sublists)
    then        section C (not decoded; likely auxiliary scores)
    then        term stream (u32 self-size, then variable records)
    then        u24 array of 3*(u16@0x16-u16@0x14) bytes
    then        u24 array of 3*u32@0x18 bytes
    then        u32[26] single-key character IDs (1..25 = a..y, 0 unused)
    then        u32[26][26] two-key character IDs (0 = no entry)
    then        lookup directory (u32 self-size, then blocks)
    then        u32 checksum

13-byte character record:
    +0  u16 simplified character, XORed with the reading group
    +2  u16 traditional character, XORed with the reading group
    +4  u16 low 9 bits = reading group; high 7 bits = kind
    +6  up to 4 code letters, 1..26 = 'a'..'z', 0 ends the code
    +10 u16 frequency
    +12 u8  flag (ignored)
    simplified = (+0) ^ ((+4) & 0x1FF)
    traditional = (+2) ^ ((+4) & 0x1FF)

Two-character pool:
    u32 self-size, then repeated sublists:
        u8 count, 3 skipped bytes, count * 6-byte {u16 id0, u16 id1, u16 freq}
    The pool walk is contiguous to the end of the section (all ids valid,
    all characters CJK, all frequencies nonzero).

Term stream:
    u32 self-size, then repeated records:
        u16 id0, u16 id1, u16 freq, u16 chars...
        The last character id has bit 15 set; ids are bits 0..14.
    Minimum record is 3 characters.  Records are referenced individually
    from the directory (type 3), but the sequential walk is complete.

Wubi codes (validated against sogou_wubi86):
    single character: the code stored at +6..+9
    two characters:   first two code letters of each character
    3 characters:     first letter of each of the three, then the second
                      letter of the third
    4+ characters:    first letter of the first three, then the first
                      letter of the last character

The lookup directory (last section) is a block list:
    u32 self-size, then repeated blocks of u8 count + count unaligned u32
    entries at block_start+1+4*k.  entry type = (entry >> 25) & 0x7F:
        0 -> 13-byte character record index (entry >> 1)
        2 -> byte offset from the two-character pool start
        3 -> byte offset from the term stream start
    It is documented here but not required for extraction; the directory's
    type-2 offsets are only a partial index into the pool.
"""

import argparse
import os
import struct
import sys

MAGIC = (0xBDBA1D56, 0x564AAEE7)

FIXED_TABLE = 0x630
PER_FILE_TABLE = 0xC00
TAIL_TABLES = 104 + 2704
RECORD_SIZE = 13


def _u16(d, o):
    return struct.unpack_from("<H", d, o)[0]


def _u32(d, o):
    return struct.unpack_from("<I", d, o)[0]


def is_cjk(c):
    return (0x3400 <= c <= 0x4DBF or 0x4E00 <= c <= 0x9FFF
            or 0xF900 <= c <= 0xFAFF)


class WubiDict:
    def __init__(self, data):
        self.data = data
        d = data
        if len(d) < 0x38 or (_u32(d, 0), _u32(d, 4)) != MAGIC:
            raise ValueError("not a Baidu Wubi wbdict (0xBDBA1D56/"
                             "0x564AAEE7)")

        self.n_chars = _u32(d, 0x0C)
        h14, h16, h18 = _u16(d, 0x14), _u16(d, 0x16), _u32(d, 0x18)
        self.size_a = _u32(d, 0x24)
        self.size_pool = _u32(d, 0x28)
        self.size_c = _u32(d, 0x2C)
        self.size_terms = _u32(d, 0x30)
        self.size_dir = _u32(d, 0x34)

        expected = (0x38 + FIXED_TABLE + PER_FILE_TABLE
                    + RECORD_SIZE * self.n_chars
                    + self.size_a + self.size_pool + self.size_c
                    + self.size_terms
                    + 3 * (h16 - h14) + 3 * h18
                    + TAIL_TABLES + self.size_dir + 4)
        if expected != len(d):
            raise ValueError("unsupported layout: expected %d bytes, got %d"
                             % (expected, len(d)))
        if sum(d[:-4]) & 0xFFFFFFFF != _u32(d, len(d) - 4):
            raise ValueError("checksum mismatch")

        self.records = 0x38 + FIXED_TABLE + PER_FILE_TABLE
        self.sec_a = self.records + RECORD_SIZE * self.n_chars
        self.pool = self.sec_a + self.size_a
        self.sec_c = self.pool + self.size_pool
        self.terms = self.sec_c + self.size_c
        u24a = self.terms + self.size_terms
        u24b = u24a + 3 * (h16 - h14)
        self.shortcuts = u24b + 3 * h18
        self.directory = self.shortcuts + TAIL_TABLES
        if self.directory + self.size_dir + 4 != len(d):
            raise ValueError("section walk ended at %d, expected %d"
                             % (self.directory + self.size_dir + 4, len(d)))
        if _u32(d, self.pool) != self.size_pool:
            raise ValueError("two-character pool self-size mismatch")
        if _u32(d, self.terms) != self.size_terms:
            raise ValueError("term stream self-size mismatch")
        if _u32(d, self.directory) != self.size_dir:
            raise ValueError("directory self-size mismatch")

        self._parse_chars()
        self.two = self._parse_two_char_pool()
        self.long = self._parse_terms()

    def _parse_chars(self):
        d = self.data
        self.simp = []
        self.trad = []
        self.codes = []
        self.freqs = []
        for i in range(self.n_chars):
            o = self.records + RECORD_SIZE * i
            group = _u16(d, o + 4) & 0x1FF
            self.simp.append(_u16(d, o) ^ group)
            self.trad.append(_u16(d, o + 2) ^ group)
            code = []
            for b in d[o + 6:o + 10]:
                if not b:
                    break
                if b > 26:
                    raise ValueError("bad code letter %d in record %d"
                                     % (b, i))
                code.append(chr(b + 96))
            self.codes.append("".join(code))
            self.freqs.append(_u16(d, o + 10))

    def _parse_two_char_pool(self):
        d = self.data
        p = self.pool + 4
        end = self.pool + self.size_pool
        out = {}
        while p < end:
            count = d[p]
            if p + 4 + 6 * count > end:
                raise ValueError("two-character sublist overruns pool at %d"
                                 % p)
            for k in range(count):
                q = p + 4 + 6 * k
                i0, i1 = _u16(d, q), _u16(d, q + 2)
                freq = _u16(d, q + 4)
                if i0 >= self.n_chars or i1 >= self.n_chars:
                    raise ValueError("bad character id in two-char pool")
                c0, c1 = self.simp[i0], self.simp[i1]
                if not (is_cjk(c0) and is_cjk(c1)):
                    continue
                word = chr(c0) + chr(c1)
                code = self.codes[i0][:2] + self.codes[i1][:2]
                if word not in out or out[word][1] < freq:
                    out[word] = (code, freq)
            p += 4 + 6 * count
        if p != end:
            raise ValueError("two-character pool ended at %d, expected %d"
                             % (p, end))
        return out

    def _parse_terms(self):
        d = self.data
        p = self.terms + 4
        end = self.terms + self.size_terms
        out = {}
        while p < end:
            c0, c1, freq = _u16(d, p), _u16(d, p + 2), _u16(d, p + 4)
            p += 6
            chars = []
            while True:
                if p + 2 > end:
                    raise ValueError("unterminated term at %d" % p)
                v = _u16(d, p)
                p += 2
                chars.append(v & 0x7FFF)
                if v & 0x8000:
                    break
            ids = [c0, c1] + chars
            if any(i >= self.n_chars for i in ids):
                raise ValueError("bad character id in term stream")
            if not all(is_cjk(self.simp[i]) for i in ids):
                continue
            word = "".join(chr(self.simp[i]) for i in ids)
            first = [c0, c1, chars[0]]
            code = "".join(self.codes[i][0] for i in first)
            if len(chars) == 1:
                code += self.codes[chars[0]][1]
            else:
                code += self.codes[chars[-1]][0]
            if word not in out or out[word][1] < freq:
                out[word] = (code, freq)
        if p != end:
            raise ValueError("term stream ended at %d, expected %d"
                             % (p, end))
        return out

    def rows(self):
        out = {}
        for i in range(self.n_chars):
            c = self.simp[i]
            if not c or not self.codes[i]:
                continue
            if not is_cjk(c):
                continue
            word = chr(c)
            code = self.codes[i]
            if word not in out or out[word][1] < self.freqs[i]:
                out[word] = (code, self.freqs[i])
        out.update(self.two)
        out.update(self.long)
        rows = [(w, c, f) for w, (c, f) in out.items()]
        for first in range(1, 26):
            for second in range(26):
                slot = 26 + first * 26 + second if second else first
                i = _u32(self.data, self.shortcuts + slot * 4)
                if not i:
                    continue
                if i >= self.n_chars or not is_cjk(self.simp[i]):
                    raise ValueError("bad shortcut character ID %d" % i)
                word = chr(self.simp[i])
                code = chr(96 + first) + (chr(96 + second) if second else "")
                # Some shortcuts reference a zero-frequency duplicate of the character.
                rows.append((word, code, out[word][1]))
        return rows


def extract(path):
    with open(path, "rb") as f:
        data = f.read()
    wd = WubiDict(data)
    return wd.rows()


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("file", nargs="?",
                    default="input-method-skins/BaiduWubiSetup_1.2.0.67/dict/wbdict.dat.tmp")
    ap.add_argument("-o", "--out",
                    default=os.path.join("analysis", "extracted",
                                         "baidu_wubi.txt"))
    args = ap.parse_args()

    rows = extract(args.file)
    rows.sort(key=lambda r: (r[1], r[0]))
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# Baidu Wubi wbdict decoded: word<TAB>wubi-code"
                "<TAB>frequency\n")
        f.write("# source: %s\n" % args.file)
        f.write("# %d entries\n" % len(rows))
        for word, code, freq in rows:
            f.write("%s\t%s\t%d\n" % (word, code, freq))
    print("wrote %d rows to %s" % (len(rows), args.out), file=sys.stderr)


if __name__ == "__main__":
    main()

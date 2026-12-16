#!/usr/bin/env python3
"""Decode Baidu Pinyin rawdict.dat / rawdict.dat.tmp into a word list.

Usage:
    python -I baidu_pinyin.py [rawdict.dat.tmp] [-o out.txt]

Output is UTF-8, tab separated: word, toneless pinyin syllables, frequency.

Container format (Baidu 0xBDBA1D56 / 0x5CB458FD family)
--------------------------------------------------------
Baidu Wubi (wbdict.dat.tmp) shares the first magic 0xBDBA1D56 but uses a
different second magic (0x564AAEE7) and a different header/record layout, so
this file is not one universal transform.  Within the Pinyin file there is no
global XOR key schedule either: section offsets/sizes come from the header
counters, and the character obfuscation is a per-record XOR mask.  This
decoder validates both magics, the exact file-size equation and the trailing
byte-sum checksum, so it rejects other family members instead of mis-parsing.

64-byte header (little endian u32):
    0x00 magic1 0xBDBA1D56
    0x04 magic2 0x5CB458FD
    0x08 version/flags (0)
    0x0C character-record count             (13-byte records)
    0x10 word count                         (packed u16 char-id stream)
    0x14 unused count (89993 here)
    0x18 extra node count (23714 here)
    0x1C total character slots across words (2391878 here)
    0x20 byte size of the ASCII string pool (189709 here)
    0x24 u16 count of the tone-marked pinyin string pool (1738 here)
    0x28..0x3F 16-byte signature/seed, not used by decoding

Sections, in order, all sized from the counters above:
    0x40        0x630-byte pinyin hash/index table
    then        13-byte character records
    then        tone-marked pinyin string pool (UTF-16LE, NUL separated)
    then        packed word character ids (u16 per character slot)
    then        ASCII string pool
    then        three u16 arrays of word_count+extra_node_count entries
                (only the second one is used here: word frequency)
    then        one byte of flags per word
    then        u32 byte-sum checksum of everything before it

13-byte character record:
    +0  u16  simplified character, XOR masked
    +2  u16  traditional character, XOR masked
    +4  u16  low 9 bits = reading group id; high 7 bits = record kind
    +6  u16  character frequency score (higher = more frequent; rare/default
             entries use 0x5DBD; the builder subtracts it from 0xFFFF when it
             needs an inverted cost)
    +8  u16  XOR mask (also the high half of the 3-byte reading frequency)
    +10 u16  low 16 bits of the 3-byte reading frequency
    +12 u8   high 8 bits of the 3-byte reading frequency

    simplified  = (+0) ^ (+8) ^ ((+4) & 0x1FF)
    traditional = (+2) ^ (+8) ^ ((+4) & 0x1FF)

Word stream:
    Each u16 is a character-record id in bits 0..14.  Bit 15 marks the last
    character of the word.  The file ends with one sentinel word; the header
    word count is authoritative.

Reading groups:
    1..414 are the toneless pinyin syllables in the dictionary's fixed
    lexicographic order (verified against the sorted word stream).  Groups
    279 and 415 are unused.  416..510 are ASCII U+0020..U+007E in order.
    Tones are not stored per word in rawdict; the 428 tone-marked strings in
    the pinyin pool are a separate display pool with no per-entry link.
"""

import argparse
import os
import struct
import sys

MAGIC = (0xBDBA1D56, 0x5CB458FD)

# Group id -> toneless pinyin syllable.  414 entries; ids 279/415 are unused.
# Derived from the dictionary's own sorted word stream, then spot-checked
# against the character table (e.g. 42=chua 75=du 117=hang 153=kei 175=lia
# 183=lo 208=mo 299=shei 326=tei 386=zeng 392=zhe 393=zhei).
SYLLABLES = """
a ai an ang ao ba bai ban bang bao bei ben beng bi bian biao bie bin bing
bo bu ca cai can cang cao ce cen ceng cha chai chan chang chao che chen
cheng chi chong chou chu chua chuai chuan chuang chui chun chuo ci cong cou
cu cuan cui cun cuo da dai dan dang dao de dei den deng di dia dian diao die
ding diu dong dou du duan dui dun duo e ei en eng er fa fan fang fei fen feng
fiao fo fou fu ga gai gan gang gao ge gei gen geng gong gou gu gua guai guan
guang gui gun guo ha hai han hang hao he hei hen heng hong hou hu hua huai
huan huang hui hun huo ji jia jian jiang jiao jie jin jing jiong jiu ju juan
jue jun ka kai kan kang kao ke kei ken keng kong kou ku kua kuai kuan kuang kui
kun kuo la lai lan lang lao le lei leng li lia lian liang liao lie lin ling liu
lo long lou lu luan lüe lun luo lü ma mai man mang mao me mei men meng mi mian
miao mie min ming miu mo mou mu na nai nan nang nao ne nei nen neng ni nian
niang niao nie nin ning niu nong nou nu nuan nüe nun nuo nü o ou pa pai pan
pang pao pei pen peng pi pian piao pie pin ping po pou pu qi qia qian qiang
qiao qie qin qing qiong qiu qu quan que qun ran rang rao re ren reng ri rong
rou ru ? rua ruan rui run ruo sa sai san sang sao se sen seng sha shai shan
shang shao she shei shen sheng shi shou shu shua shuai shuan shuang shui shun
shuo si song sou su suan sui sun suo ta tai tan tang tao te tei teng ti tian
tiao tie ting tong tou tu tuan tui tun tuo wa wai wan wang wei wen weng wo wu
xi xia xian xiang xiao xie xin xing xiong xiu xu xuan xue xun ya yan yang yao
ye yi yin ying yo yong you yu yuan yue yun za zai zan zang zao ze zei zen
zeng zha zhai zhan zhang zhao zhe zhei zhen zheng zhi zhong zhou zhu zhua
zhuai zhuan zhuang zhui zhun zhuo zi zong zou zu zuan zui zun zuo
""".split()

assert len(SYLLABLES) == 414, len(SYLLABLES)


def _u16(d, o):
    return struct.unpack_from("<H", d, o)[0]


def _u32(d, o):
    return struct.unpack_from("<I", d, o)[0]


def syllable(group):
    if 1 <= group <= 414:
        return SYLLABLES[group - 1]
    if 416 <= group <= 510:
        return chr(0x20 + group - 416)
    return "?%d" % group


class RawDict:
    def __init__(self, data):
        self.data = data
        if len(data) < 64 or (_u32(data, 0), _u32(data, 4)) != MAGIC:
            raise ValueError("not a Baidu 0xBDBA1D56 dictionary")

        self.n_chars = _u32(data, 0x0C)
        self.n_words = _u32(data, 0x10)
        self.n_extra = _u32(data, 0x18)
        self.n_slots = _u32(data, 0x1C)
        self.n_ascii = _u32(data, 0x20)
        self.n_pystr = _u32(data, 0x24)

        arrays = 3 * 2 * (self.n_words + self.n_extra)
        expected = (64 + 0x630 + 13 * self.n_chars + 2 * self.n_pystr
                    + 2 * self.n_slots + self.n_ascii + arrays
                    + self.n_words + 4)
        if expected != len(data):
            raise ValueError("unsupported layout: expected %d bytes, got %d"
                             % (expected, len(data)))
        if sum(data[:-4]) & 0xFFFFFFFF != _u32(data, len(data) - 4):
            raise ValueError("checksum mismatch")

        p = 64
        self.table = p
        p += 0x630
        self.chars = p
        p += 13 * self.n_chars
        self.pinyin_pool = p
        p += 2 * self.n_pystr
        self.sequence = p
        p += 2 * self.n_slots
        self.ascii_pool = p
        p += self.n_ascii
        self.array_f = p
        p += 2 * (self.n_words + self.n_extra)
        self.array_g = p
        p += 2 * (self.n_words + self.n_extra)
        self.array_h = p
        p += 2 * (self.n_words + self.n_extra)
        self.word_flags = p
        p += self.n_words
        if p != len(data) - 4:
            raise ValueError("section walk ended at %d, expected %d"
                             % (p, len(data) - 4))

        self.codes = []
        self.groups = []
        self.trads = []
        self.char_freqs = []
        self.char_flags = []
        for i in range(self.n_chars):
            o = self.chars + 13 * i
            t = _u16(data, o + 4)
            g = t & 0x1FF
            mask = _u16(data, o + 8)
            self.groups.append(g)
            self.codes.append(g ^ mask ^ _u16(data, o))
            self.trads.append(g ^ mask ^ _u16(data, o + 2))
            self.char_freqs.append(_u16(data, o + 6))
            self.char_flags.append(t >> 9)

        seq = struct.unpack_from("<%dH" % self.n_slots, data, self.sequence)
        words = []
        cur = []
        for v in seq:
            cur.append(v & 0x7FFF)
            if v & 0x8000:
                words.append(cur)
                cur = []
        if cur:
            words.append(cur)
        if len(words) == self.n_words + 1:  # trailing sentinel
            words.pop()
        if len(words) != self.n_words:
            raise ValueError("word stream has %d entries, header says %d"
                             % (len(words), self.n_words))
        self.words = words
        self.freqs = struct.unpack_from("<%dH" % self.n_words, data, self.array_g)

    def word_text(self, w):
        return "".join(chr(self.codes[c]) for c in w)

    def word_pinyin(self, w):
        return " ".join(syllable(self.groups[c]) for c in w)


def extract(path):
    d = open(path, "rb").read()
    rd = RawDict(d)
    # The dictionary is sorted by toneless pinyin; a decrease means the
    # section walk or group mapping is wrong.
    prev = None
    for w in rd.words:
        key = tuple(rd.groups[c] for c in w)
        if prev is not None and key < prev:
            raise ValueError("word stream is not pinyin-sorted")
        prev = key
    rows = [(rd.word_text(w), rd.word_pinyin(w), f)
            for w, f in zip(rd.words, rd.freqs)]
    # Multiple records can share a character and reading but differ in traditional form.
    singles = {}
    for code, group, freq in zip(rd.codes, rd.groups, rd.char_freqs):
        if 1 <= group <= len(SYLLABLES) and group != 279 and chr(code).isprintable():
            key = (chr(code), syllable(group))
            singles[key] = max(singles.get(key, 0), freq)
    rows.extend((char, py, freq) for (char, py), freq in singles.items())
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("file", nargs="?",
                    default=os.path.join("input-method-skins",
                                         "BaiduPinyinSetup_6.1.13.13", "dict",
                                         "rawdict.dat.tmp"))
    ap.add_argument("-o", "--out", default=os.path.join("analysis", "extracted",
                                                       "baidu_pinyin.txt"))
    args = ap.parse_args()

    rows = extract(args.file)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# Baidu Pinyin rawdict decoded: word<TAB>toneless-pinyin"
                "<TAB>frequency\n")
        f.write("# source: %s\n" % args.file)
        f.write("# %d entries including single-character readings\n" % len(rows))
        for word, py, freq in rows:
            f.write("%s\t%s\t%d\n" % (word, py, freq))
    print("wrote %d rows to %s" % (len(rows), args.out), file=sys.stderr)


if __name__ == "__main__":
    main()

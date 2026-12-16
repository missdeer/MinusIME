"""Parse Sogou Wubi 86 base dictionary (wb86.bin).

Record stream offset at 0x40 (0x5a038 in wb86.bin):
    u16 priority (lower comes first)
    u24 code   (4 x 5-bit wubi letters, bits 19..15,14..10,9..5,4..0, 1='a'..26='z')
    u16 nbytes (UTF-16LE byte length)
    UTF-16LE word

Verified against SogouWB7.ime sub_104118D0 (packed-code decoder) and against
known wubi86 codes (aaaa / aaad / aaae ...).
"""
import struct
import sys


def decode_code(packed):
    out = []
    for shift in (15, 10, 5, 0):
        v = (packed >> shift) & 31
        if v:
            out.append(chr(96 + v))
        elif out:
            break
    return "".join(out)


def records(path):
    d = open(path, "rb").read()
    if len(d) < 0x48 or d[:4] != b"WB86":
        raise ValueError("not a WB86 file")
    pos, size = struct.unpack_from("<II", d, 0x40)
    if pos < 0x48 or pos + size != len(d):
        raise ValueError("bad WB86 record section")
    while pos < len(d):
        priority, packed = struct.unpack_from("<HI", d, pos)
        n = struct.unpack_from("<H", d, pos + 5)[0]
        if n == 0 or n & 1 or pos + 7 + n > len(d):
            raise ValueError("bad WB86 record at %d" % pos)
        word = d[pos + 7:pos + 7 + n].decode("utf-16le")
        code = decode_code(packed)
        if priority >= 4096:
            raise ValueError("bad WB86 priority at %d" % pos)
        yield priority, code, word
        pos += 7 + n


if __name__ == "__main__":
    src = sys.argv[1] if len(sys.argv) > 1 else \
        "input-method-skins/sogou_wubi_5.5f/5.5.0.2594/wb86.bin"
    dst = sys.argv[2] if len(sys.argv) > 2 else "analysis/extracted/sogou_wubi86.txt"
    n = 0
    with open(dst, "w", encoding="utf-8", newline="\n") as f:
        f.write("# word\tcode\tpriority\tsource=Sogou Wubi 5.5 wb86.bin\n")
        for priority, code, word in records(src):
            f.write("%s\t%s\t%d\n" % (word, code, priority))
            n += 1
    print("wrote", dst, n, "entries")

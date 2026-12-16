"""Parse Tencent QQ Wubi base dictionary (wubi.dict, SBWQ container).

Layout (verified against QQWBDictMerge.exe sub_45A460 / sub_45C2F0):
    header 16 bytes: 'SBWQ', u32 version(0x10000), u32 file_size, u32 count
    index  0xFE4C bytes, u32 slots (0xFFFFFFFF = empty) -> record file offset
    records until EOF:
        u32 code index    one-based preorder of all 1..4 letter codes over a..y
        u32 frequency     higher comes first
        u8  flag          single chars: 1-4 = 简码 level, 4 = full code; 0 otherwise
        u8  const = 1
        u16 pad
        UTF-16LE word, NUL terminated

Each prefix precedes all its extensions, so a, aa, aaa, aaaa have IDs 1..4.
"""
import struct
import sys

HEADER = 16
INDEX_SIZE = 0xFE4C


def decode_code(index):
    if not 1 <= index <= 406900:
        raise ValueError("invalid QQ Wubi code index %d" % index)
    code = ""
    # Each subtree contains its root and up to three more levels of 25 letters.
    for size in (16276, 651, 26, 1):
        letter, index = divmod(index - 1, size)
        code += chr(97 + letter)
        if not index:
            break
    return code


def records(path):
    d = open(path, "rb").read()
    if len(d) < HEADER + INDEX_SIZE or d[:4] != b"SBWQ":
        raise ValueError("not an SBWQ file")
    size, count = struct.unpack_from("<II", d, 8)
    if size != len(d):
        raise ValueError("bad size field")
    pos = HEADER + INDEX_SIZE
    n = 0
    while pos + 12 <= len(d):
        index, freq = struct.unpack_from("<II", d, pos)
        q = pos + 12
        chars = []
        while q + 1 < len(d):
            w = struct.unpack_from("<H", d, q)[0]
            if w == 0:
                break
            chars.append(chr(w))
            q += 2
        if not chars or q + 2 > len(d):
            raise ValueError("invalid QQ Wubi word at %d" % pos)
        yield "".join(chars), decode_code(index), freq
        pos = q + 2
        n += 1
    if n != count or pos != len(d):
        raise ValueError("QQ Wubi record count or length mismatch")


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else \
        "input-method-skins/QQWubi_Setup_2.4.629.400/$_21_/wubi.dict"
    dst = sys.argv[2] if len(sys.argv) > 2 else "analysis/extracted/qq_wubi86.txt"
    entries = {}
    for word, code, freq in records(src):
        key = (word, code)
        entries[key] = max(entries.get(key, 0), freq)
    with open(dst, "w", encoding="utf-8", newline="\n") as f:
        f.write("# word\tcode\tfreq\tsource=QQ Wubi 2.4.629 wubi.dict\n")
        for (word, code), freq in entries.items():
            f.write("%s\t%s\t%d\n" % (word, code, freq))
    print("wrote", dst, len(entries), "entries")


if __name__ == "__main__":
    main()

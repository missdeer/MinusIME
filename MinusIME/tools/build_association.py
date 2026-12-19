"""Build MinusIME's mapped word n-gram index from pinned zhwiki shards."""

import argparse
from array import array
import bz2
import hashlib
from pathlib import Path
import re
import struct
import xml.etree.ElementTree as ET

import numpy as np
from opencc import OpenCC


DATA = Path(__file__).resolve().parents[1] / "data"
SHA256 = (
    "71f216ffbd5d6ba64d1a7c5570519c2e412e6f7163304287399d1f5e9c1af0df",
    "f10d84cf60737f889cdd89491365c6dd3d2ed4e01e7a8cf3246e08735d57548f",
)
HAN = re.compile(r"[\u3400-\u9fff\uf900-\ufaff]+")
NOISE = re.compile(r"<!--.*?-->|<ref\b[^>]*?/>|<ref\b.*?</ref>|<[^>]*>|\{\|.*?\|\}"
                   r"|\[\[[^][\n]*?:[^][\n]*\]\]|^=+.*?$", re.S | re.M | re.I)
TEMPLATE = re.compile(r"\{\{[^{}]*\}\}")
LINK = re.compile(r"\[\[(?:[^][|\n]+\|)?([^][|\n]+)\]\]")


def articles(stream):
    convert = OpenCC("t2s")
    events = ET.iterparse(stream, events=("start", "end"))
    _, root = next(events)
    for event, page in events:
        if event != "end" or not page.tag.endswith("}page"):
            continue
        if page.findtext("{*}ns") == "0" and page.find("{*}redirect") is None:
            text = page.findtext("{*}revision/{*}text") or ""
            text = NOISE.sub(" ", text)
            while "{{" in text:
                text, removed = TEMPLATE.subn(" ", text)
                if not removed:
                    break
            yield convert.convert(LINK.sub(r"\1", text))
        root.clear()


def tokenize(words, pages, limit):
    # ID zero breaks a run at punctuation, unknown characters and article boundaries.
    trie = {}
    for index, word in enumerate(words, 1):
        node = trie
        for ch in word:
            node = node.setdefault(ch, {})
        node[""] = index
    tokens = array("I")
    for page in pages:
        for match in HAN.finditer(page):
            run = match[0][:limit]
            i = 0
            while i < len(run):
                node = trie
                token, end = 0, i + 1
                for j in range(i, min(i + 8, len(run))):
                    node = node.get(run[j])
                    if node is None:
                        break
                    if "" in node:
                        token, end = node[""], j + 1
                tokens.append(token)
                i = end
            tokens.append(0)
            limit -= len(run)
            if not limit:
                return np.asarray(tokens, dtype=np.uint32)
    raise ValueError(f"short corpus, missing {limit} Han characters")


def count(tokens, order, capacity):
    # Pack up to three 21-bit word IDs into one sortable unsigned integer.
    keys = tokens[:len(tokens) - order + 1].astype(np.uint64)
    valid = keys != 0
    for i in range(1, order):
        following = tokens[i:i + keys.size]
        valid &= following != 0
        keys <<= 21
        keys |= following
    keys, counts = np.unique(keys[valid], return_counts=True)
    prefixes = keys >> 21
    first = np.flatnonzero(np.diff(prefixes, prepend=np.uint64(0)))
    # Preserve the full denominator before either frequency or top-K pruning.
    totals = np.add.reduceat(counts, first)
    # Visit edges in descending frequency, breaking ties by word ID.
    eligible = np.flatnonzero(counts >= 4)
    sizes = {}
    keep = []
    for index in eligible[np.argsort(-counts[eligible], kind="stable")]:
        prefix = prefixes[index]
        size = sizes.get(prefix, 0)
        if size < 32:
            keep.append(index)
            sizes[prefix] = size + 1
            if len(keep) == capacity:
                break
    keep.sort()
    row, offsets = np.unique(prefixes[keep], return_index=True)
    mask = (1 << 21) - 1
    rows = np.column_stack((row >> 21, row & mask, offsets, totals[np.searchsorted(prefixes[first], row)]))
    edges = np.column_stack((keys[keep] & mask, counts[keep]))
    return rows.astype("<u4"), edges.astype("<u4")


def pages(dumps):
    for dump in dumps:
        with bz2.open(dump) as stream:
            yield from articles(stream)


def build(dumps):
    for dump, expected in zip(dumps, SHA256, strict=True):
        with dump.open("rb") as source:
            if hashlib.file_digest(source, "sha256").hexdigest() != expected:
                raise ValueError(f"wrong zhwiki shard or incomplete download: {dump}")
    with (DATA / "pinyin_simp.dict.yaml").open(encoding="utf-8") as source:
        words = sorted({word for line in source if "\t" in line
                        if HAN.fullmatch(word := line.split("\t", 1)[0]) and len(word) <= 8})
    if not 0 < len(words) < 1 << 21:
        raise ValueError("invalid vocabulary size")
    tokens = tokenize(words, pages(dumps), 120_000_000)
    frequencies = np.bincount(tokens, minlength=len(words) + 1)[1:]
    print(f"{len(words)} words, {frequencies.sum()} tokens", flush=True)
    pairs, bigrams = count(tokens, 2, 1_000_000)
    triples, trigrams = count(tokens, 3, 500_000)
    triples[:, 2] += len(bigrams)
    print(f"{len(bigrams)} bigrams, {len(trigrams)} trigrams")
    output = DATA / "association.bin"
    temp = output.with_suffix(".bin.tmp")
    with temp.open("wb") as file:
        file.write(struct.pack("<8s4I", b"MIMENG01", len(words), len(pairs) + len(triples),
                               len(bigrams) + len(trigrams), frequencies.sum()))
        for word, frequency in zip(words, frequencies):
            file.write(struct.pack("<16sI", word.encode("utf-16-le"), frequency))
        for section in (pairs, triples, bigrams, trigrams):
            section.tofile(file)
    temp.replace(output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dumps", type=Path, nargs=2)
    build(parser.parse_args().dumps)

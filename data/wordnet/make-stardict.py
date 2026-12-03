#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Converts a WordNet 3.0 "dict" directory into a StarDict dictionary.

    make-stardict.py <WordNet dict directory> <output directory>

Writes wordnet.ifo, wordnet.idx, wordnet.dict.dz (dictzip) and wordnet.syn. Entries are plain text
(sametypesequence=m): one block per part of speech, one numbered line per sense with its synonyms and
gloss. The WordNet exception lists (noun.exc, verb.exc, adj.exc, adv.exc) become .syn entries, so
"mice" finds "mouse". WordNet is (c) 2006 Princeton University; see LICENSE in this directory.
"""
import os
import struct
import sys
import zlib

POS = [("noun", "n"), ("verb", "v"), ("adj", "a"), ("adv", "r")]
CHUNK = 58315  # the dictzip default: 64 KiB less deflate overhead


def read_data(path):
    """offset -> (words, gloss) for one data.* file."""
    synsets = {}
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.startswith("  "):  # licence header
                continue
            head, _, gloss = line.partition(" | ")
            parts = head.split()
            offset = parts[0]
            count = int(parts[3], 16)
            words = []
            for i in range(count):
                w = parts[4 + 2 * i]
                for suffix in ("(a)", "(p)", "(ip)"):  # adjective position markers
                    if w.endswith(suffix):
                        w = w[: -len(suffix)]
                words.append(w.replace("_", " "))
            synsets[offset] = (words, gloss.strip())
    return synsets


def read_index(path):
    """lemma -> [synset offsets in sense order] for one index.* file."""
    out = {}
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.startswith("  "):
                continue
            parts = line.split()
            lemma = parts[0]
            n_ptr = int(parts[3])
            n_sense = int(parts[2 + 2 + n_ptr])
            offsets = parts[-n_sense:]
            out[lemma] = offsets
    return out


def read_exc(path):
    out = {}
    if os.path.exists(path):
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                p = line.split()
                if len(p) >= 2:
                    out[p[0].replace("_", " ")] = p[1].replace("_", " ")
    return out


def sort_key(word):
    # StarDict order: case-insensitive ASCII first, then byte order.
    b = word.encode("utf-8")
    return (b.lower(), b)


def dictzip(data, path):
    """Writes data as a dictzip file: gzip with a chunk table in the extra field, so readers can seek."""
    chunks = []
    comp = zlib.compressobj(9, zlib.DEFLATED, -15)
    for i in range(0, len(data), CHUNK):
        c = comp.compress(data[i : i + CHUNK]) + comp.flush(zlib.Z_FULL_FLUSH)
        chunks.append(c)
    tail = comp.flush(zlib.Z_FINISH)  # final empty block
    if chunks:
        chunks[-1] += tail
    else:
        chunks = [tail]
    ra = struct.pack("<HHH", 1, CHUNK, len(chunks)) + b"".join(struct.pack("<H", len(c)) for c in chunks)
    extra = b"RA" + struct.pack("<H", len(ra)) + ra
    name = os.path.basename(path)[:-3].encode() + b"\0"
    header = b"\x1f\x8b\x08\x0c" + struct.pack("<IBB", 0, 2, 3) + struct.pack("<H", len(extra)) + extra + name
    with open(path, "wb") as f:
        f.write(header)
        for c in chunks:
            f.write(c)
        f.write(struct.pack("<II", zlib.crc32(data) & 0xFFFFFFFF, len(data) & 0xFFFFFFFF))


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    synsets, index = {}, {}
    for name, _ in POS:
        synsets[name] = read_data(os.path.join(src, "data." + name))
        index[name] = read_index(os.path.join(src, "index." + name))

    lemmas = sorted({l.replace("_", " ") for name, _ in POS for l in index[name]}, key=sort_key)
    entries = []  # (lemma, text bytes)
    for lemma in lemmas:
        raw = lemma.replace(" ", "_")
        blocks = []  # the reader shows the headword itself, so entries start at the part of speech
        for name, _ in POS:
            offs = index[name].get(raw)
            if not offs:
                continue
            blocks.append(name)
            for n, off in enumerate(offs, 1):
                words, gloss = synsets[name][off]
                others = [w for w in words if w.lower() != lemma.lower()]
                syn = " (" + ", ".join(others) + ")" if others else ""
                blocks.append("  %d.%s %s" % (n, syn, gloss))
        entries.append((lemma, ("\n".join(blocks) + "\n").encode("utf-8")))

    dict_data = bytearray()
    idx = bytearray()
    position = {}
    for i, (lemma, text) in enumerate(entries):
        idx += lemma.encode("utf-8") + b"\0" + struct.pack(">II", len(dict_data), len(text))
        dict_data += text
        position[lemma] = i

    exc = {}
    for name, _ in POS:
        exc.update(read_exc(os.path.join(src, name + ".exc")))
    syn_words = sorted((w for w, base in exc.items() if base in position and w not in position), key=sort_key)
    syn = bytearray()
    for w in syn_words:
        syn += w.encode("utf-8") + b"\0" + struct.pack(">I", position[exc[w]])

    base = os.path.join(out, "wordnet")
    dictzip(bytes(dict_data), base + ".dict.dz")
    with open(base + ".idx", "wb") as f:
        f.write(idx)
    with open(base + ".syn", "wb") as f:
        f.write(syn)
    with open(base + ".ifo", "w", encoding="utf-8") as f:
        f.write("StarDict's dict ifo file\nversion=2.4.2\nbookname=WordNet 3.0\nwordcount=%d\nsynwordcount=%d\n"
                "idxfilesize=%d\nsametypesequence=m\nauthor=Princeton University\n"
                "website=https://wordnet.princeton.edu\n"
                "description=WordNet 3.0, an English lexical database. Copyright 2006 Princeton University.\n"
                % (len(entries), len(syn_words), len(idx)))
    print("wordnet: %d entries, %d irregular forms, %d bytes of text" % (len(entries), len(syn_words), len(dict_data)))


if __name__ == "__main__":
    main()

def validate_payload(data: dict) -> bool:
    """Validates incoming webhook payload schema."""
    raise NotImplementedError("validate_payload not implemented")

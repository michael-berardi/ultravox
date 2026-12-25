#!/usr/bin/env python3
"""Generate compact C tables (c/idna_table.h) from pinned Unicode 16.0.0 UCD / UTS #46 data.

License of Unicode data: Unicode-3.0 (permissive).
"""
import argparse
import hashlib
import pathlib
import sys

EXPECTED = {
    "IdnaMappingTable.txt": "6db2ef4ed35f3b3de74ebc2e00404a9607f76d499f576b8d4043cf14f1ed175c",
    "DerivedBidiClass.txt": "71ed943a49c58568d8d92e80ecc2ba2f06e62aee9c8ebb0e6e8bd2c3ed8b180e",
    "DerivedJoiningType.txt": "6bd08b97da66b70ccfdab105a352de2984e02625239ec5695422c99b33d854f0",
    "UnicodeData.txt": "ff58e5823bd095166564a006e47d111130813dcf8bf234ef79fa51a870edb48f",
    "CompositionExclusions.txt": "89e83cf9cc8bef6c1f8bf77e42cf6f0341dfa42e66261f4dbe9b492e7a23c8ee",
}

# Mapping kinds
K_VALID = 0
K_IGNORED = 1
K_DISALLOWED = 2
K_MAPPED = 3
K_DEVIATION = 4

# Bidi classes (RFC 5893)
BIDI_MAP = {
    "L": 0, "R": 1, "AL": 2, "EN": 3, "ES": 4, "ET": 5,
    "AN": 6, "CS": 7, "NSM": 8, "BN": 9, "ON": 10,
}
BIDI_OTHER = 11

# Joining types (ContextJ)
JOIN_MAP = {"L": 1, "D": 2, "R": 3, "T": 4}


def sha256(p: pathlib.Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()


def parse_range(tok: str):
    if ".." in tok:
        a, b = tok.split("..")
        return int(a, 16), int(b, 16)
    v = int(tok, 16)
    return v, v


def coalesce_ranges(items):
    """items: sorted list of (lo, hi, val). Merge adjacent ranges with identical val."""
    out = []
    for lo, hi, val in items:
        if out and out[-1][2] == val and out[-1][1] + 1 == lo:
            out[-1] = (out[-1][0], hi, val)
        else:
            out.append((lo, hi, val))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ucd-dir", type=pathlib.Path, required=True)
    ap.add_argument("--out", type=pathlib.Path, default=pathlib.Path("clack/compat/reqwest/c/idna_table.h"))
    args = ap.parse_args()

    for name, want in EXPECTED.items():
        p = args.ucd_dir / name
        got = sha256(p)
        if got != want:
            sys.exit(f"SHA-256 mismatch for {p}: got {got}, expected {want}")

    # 1. IdnaMappingTable.txt
    map_pool = []
    map_index = {}
    idna_ranges = []
    for line in (args.ucd_dir / "IdnaMappingTable.txt").read_text().splitlines():
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        parts = [x.strip() for x in line.split(";")]
        lo, hi = parse_range(parts[0])
        status = parts[1]
        if status == "valid":
            idna_ranges.append((lo, hi, (K_VALID, 0, 0)))
        elif status == "ignored":
            idna_ranges.append((lo, hi, (K_IGNORED, 0, 0)))
        elif status == "disallowed":
            idna_ranges.append((lo, hi, (K_DISALLOWED, 0, 0)))
        elif status == "deviation":
            idna_ranges.append((lo, hi, (K_DEVIATION, 0, 0)))
        elif status == "mapped":
            seq = tuple(int(x, 16) for x in parts[2].split()) if len(parts) > 2 and parts[2] else ()
            if not seq:
                idna_ranges.append((lo, hi, (K_IGNORED, 0, 0)))
            else:
                if seq not in map_index:
                    map_index[seq] = len(map_pool)
                    map_pool.extend(seq)
                idna_ranges.append((lo, hi, (K_MAPPED, map_index[seq], len(seq))))
        else:
            sys.exit(f"unexpected status: {status}")
    idna_ranges.sort()
    idna_ranges = coalesce_ranges(idna_ranges)

    # 2. DerivedBidiClass.txt (only store non-L ranges; default is L=0? Careful: unassigned defaults vary,
    # so store all explicit ranges from DerivedBidiClass.txt!)
    bidi_ranges = []
    for line in (args.ucd_dir / "DerivedBidiClass.txt").read_text().splitlines():
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        parts = [x.strip() for x in line.split(";")]
        lo, hi = parse_range(parts[0])
        cls = BIDI_MAP.get(parts[1], BIDI_OTHER)
        if cls != 0:  # store non-L; L is default 0
            bidi_ranges.append((lo, hi, cls))
    bidi_ranges.sort()
    bidi_ranges = coalesce_ranges(bidi_ranges)

    # 3. DerivedJoiningType.txt (only L, D, R, T)
    join_ranges = []
    for line in (args.ucd_dir / "DerivedJoiningType.txt").read_text().splitlines():
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        parts = [x.strip() for x in line.split(";")]
        jt = JOIN_MAP.get(parts[1], 0)
        if jt:
            lo, hi = parse_range(parts[0])
            join_ranges.append((lo, hi, jt))
    join_ranges.sort()
    join_ranges = coalesce_ranges(join_ranges)

    # 4. UnicodeData.txt + CompositionExclusions.txt for NFC & combining marks
    exclusions = set()
    for line in (args.ucd_dir / "CompositionExclusions.txt").read_text().splitlines():
        line = line.split("#", 1)[0].strip()
        if line:
            exclusions.add(int(line, 16))

    ccc_entries = []
    mark_ranges = []
    decomp_raw = {}
    comp_pairs = []
    for line in (args.ucd_dir / "UnicodeData.txt").read_text().splitlines():
        if not line:
            continue
        f = line.split(";")
        cp = int(f[0], 16)
        gc = f[2]
        ccc = int(f[3])
        decomp = f[5].strip()
        if gc in ("Mn", "Mc", "Me"):
            mark_ranges.append((cp, cp, 1))
        if ccc != 0:
            ccc_entries.append((cp, ccc))
        if decomp and not decomp.startswith("<"):
            seq = tuple(int(x, 16) for x in decomp.split())
            decomp_raw[cp] = seq
            if len(seq) == 2 and cp not in exclusions:
                # Exclude non-starter decompositions (where first char has ccc != 0)
                comp_pairs.append((seq[0], seq[1], cp))

    ccc_dict = dict(ccc_entries)
    comp_pairs = [(a, b, c) for (a, b, c) in comp_pairs if ccc_dict.get(a, 0) == 0]
    comp_pairs.sort()

    # Expand canonical decompositions recursively to NFD
    def full_nfd(cp):
        if cp not in decomp_raw:
            return (cp,)
        res = []
        for x in decomp_raw[cp]:
            res.extend(full_nfd(x))
        return tuple(res)

    decomp_pool = []
    decomp_idx = {}
    decomp_entries = []
    for cp in sorted(decomp_raw):
        seq = full_nfd(cp)
        if seq not in decomp_idx:
            decomp_idx[seq] = len(decomp_pool)
            decomp_pool.extend(seq)
        decomp_entries.append((cp, decomp_idx[seq], len(seq)))

    mark_ranges.sort()
    mark_ranges = coalesce_ranges(mark_ranges)
    ccc_ranges = coalesce_ranges([(cp, cp, c) for cp, c in sorted(ccc_entries)])

    lines = [
        "/* Generated by scripts/gen_idna_table.py from Unicode 16.0.0 UCD (Unicode-3.0 license). */",
        "#ifndef CLK_IDNA_TABLE_H",
        "#define CLK_IDNA_TABLE_H",
        "#include <stdint.h>",
        "",
        "enum { IDNA_VALID = 0, IDNA_IGNORED = 1, IDNA_DISALLOWED = 2, IDNA_MAPPED = 3, IDNA_DEVIATION = 4 };",
        "enum { BIDI_L = 0, BIDI_R = 1, BIDI_AL = 2, BIDI_EN = 3, BIDI_ES = 4, BIDI_ET = 5, BIDI_AN = 6, BIDI_CS = 7, BIDI_NSM = 8, BIDI_BN = 9, BIDI_ON = 10, BIDI_OTHER = 11 };",
        "enum { JOIN_NONE = 0, JOIN_L = 1, JOIN_D = 2, JOIN_R = 3, JOIN_T = 4 };",
        "",
        "typedef struct { uint32_t lo, hi; uint8_t kind, len; uint16_t off; } IdnaRange;",
        "typedef struct { uint32_t lo, hi; uint8_t val; } U8Range;",
        "typedef struct { uint32_t lo, hi; } CpRange;",
        "typedef struct { uint32_t cp; uint16_t off; uint8_t len; } DecompEntry;",
        "typedef struct { uint32_t a, b, c; } CompEntry;",
        "",
        f"static const uint32_t IDNA_MAP_POOL[{len(map_pool)}] = {{",
    ]
    for i in range(0, len(map_pool), 12):
        lines.append("    " + ", ".join(f"0x{x:X}" for x in map_pool[i:i+12]) + ",")
    lines.append("};")
    lines.append(f"static const IdnaRange IDNA_RANGES[{len(idna_ranges)}] = {{")
    for lo, hi, (k, off, n) in idna_ranges:
        lines.append(f"    {{0x{lo:X}, 0x{hi:X}, {k}, {n}, {off}}},")
    lines.append("};")

    lines.append(f"static const U8Range BIDI_RANGES[{len(bidi_ranges)}] = {{")
    for lo, hi, v in bidi_ranges:
        lines.append(f"    {{0x{lo:X}, 0x{hi:X}, {v}}},")
    lines.append("};")

    lines.append(f"static const U8Range JOIN_RANGES[{len(join_ranges)}] = {{")
    for lo, hi, v in join_ranges:
        lines.append(f"    {{0x{lo:X}, 0x{hi:X}, {v}}},")
    lines.append("};")

    lines.append(f"static const CpRange MARK_RANGES[{len(mark_ranges)}] = {{")
    for lo, hi, _ in mark_ranges:
        lines.append(f"    {{0x{lo:X}, 0x{hi:X}}},")
    lines.append("};")

    lines.append(f"static const U8Range CCC_RANGES[{len(ccc_ranges)}] = {{")
    for lo, hi, v in ccc_ranges:
        lines.append(f"    {{0x{lo:X}, 0x{hi:X}, {v}}},")
    lines.append("};")

    lines.append(f"static const uint32_t DECOMP_POOL[{len(decomp_pool)}] = {{")
    for i in range(0, len(decomp_pool), 12):
        lines.append("    " + ", ".join(f"0x{x:X}" for x in decomp_pool[i:i+12]) + ",")
    lines.append("};")
    lines.append(f"static const DecompEntry DECOMP_TABLE[{len(decomp_entries)}] = {{")
    for cp, off, n in decomp_entries:
        lines.append(f"    {{0x{cp:X}, {off}, {n}}},")
    lines.append("};")
    lines.append(f"static const CompEntry COMP_TABLE[{len(comp_pairs)}] = {{")
    for a, b, c in comp_pairs:
        lines.append(f"    {{0x{a:X}, 0x{b:X}, 0x{c:X}}},")
    lines.append("};")
    lines.append("#endif")

    args.out.write_text("\n".join(lines) + "\n")
    print(f"Wrote {args.out} ({args.out.stat().st_size} bytes): "
          f"idna={len(idna_ranges)} bidi={len(bidi_ranges)} join={len(join_ranges)} "
          f"marks={len(mark_ranges)} ccc={len(ccc_ranges)} decomp={len(decomp_entries)} comp={len(comp_pairs)}")


if __name__ == "__main__":
    main()

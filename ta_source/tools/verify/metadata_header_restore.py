#!/usr/bin/env python3
"""
metadata_header_restore.py — rebuild a loadable global-metadata.dat header.

Metadata v107 uses the v38+ "Next" header format (see
tools/verify/Il2CppInspectorRedux/Il2CppInspector.Common/Next/Metadata/):

    sanity:int32  version:int32  [32 x Il2CppSectionMetadata{Offset,SectSize,Count}]
    8 bytes       +              32 * 12 bytes  = 392 bytes

This module implements the *writer* (rebuild the 392-byte header from a decoded
section table) and verifies it round-trips against the community-provided
oracle `TarkovAddons/GameDump/135148982/global-metadata.dat`.

IMPORTANT LIMITATION (see FINDINGS.md §3 and the board task): the be_stage dump
`global-metadata_decrypted_raw.dat` has a *fully zeroed* header — 147,128 bytes
of zeros, not "encrypted + swapped" header values — and its body is RELOCATED
(int32 offsets rewritten to absolute heap pointers).  Therefore the
"diff raw vs oracle header -> recover decrypt key + field-swap permutation"
recipe CANNOT work on this dump: there is no encrypted header to diff against.

The per-field decrypt key and the field-swap permutation are left as parameters
(decrypt_fn / permutation) below.  They can only be obtained by (a) reversing
`get_meta_header_decrypted_value` / the header-swap routine in
GameAssembly_decrypted.dll, or (b) capturing the in-memory header BEFORE the
game zeroes it (the UC dumper's approach).  Once known, pass them to restore().
"""

import struct
import json

SANITY = 0xFAB11BAF
VERSION = 107

# Canonical field order, v107 (32 sections).  Matches Il2CppGlobalMetadataHeader.cs
# [VersionCondition(GreaterThanOrEqual = "38.0")] blocks in declaration order.
SECTION_NAMES = [
    "StringLiterals", "StringLiteralData", "Strings", "Events", "Properties",
    "Methods", "ParameterDefaultValues", "FieldDefaultValues",
    "FieldAndParameterDefaultValueData", "FieldMarshaledSizes", "Parameters",
    "Fields", "GenericParameters", "GenericParameterConstraints",
    "GenericContainers", "NestedTypes", "Interfaces", "VtableMethods",
    "InterfaceOffsets", "TypeDefinitions", "TypeInlineArrays", "Images",
    "Assemblies", "FieldRefs", "ReferencedAssemblies", "AttributeData",
    "AttributeDataRanges", "UnresolvedIndirectCallParameterTypes",
    "UnresolvedIndirectCallParameterRanges", "WindowsRuntimeTypeNames",
    "WindowsRuntimeStrings", "ExportedTypeDefinitions",
]

HEADER_SIZE = 8 + 32 * 12  # 392


def parse_header(data: bytes) -> dict:
    """Parse a 392-byte header into (sanity, version, list of section triples)."""
    assert len(data) >= HEADER_SIZE, "header must be at least 392 bytes"
    sanity, version = struct.unpack_from("<2i", data, 0)
    sections = []
    for i, name in enumerate(SECTION_NAMES):
        off = 8 + i * 12
        offset, size, count = struct.unpack_from("<3i", data, off)
        sections.append({"name": name, "offset": offset, "size": size, "count": count})
    return {"sanity": sanity, "version": version, "sections": sections}


def build_header(sections, sanity: int = SANITY, version: int = VERSION) -> bytes:
    """Rebuild the 392-byte header from a decoded section table (name,offset,size,count)."""
    assert len(sections) == 32, "need exactly 32 sections"
    buf = bytearray(HEADER_SIZE)
    struct.pack_into("<2I", buf, 0, sanity & 0xFFFFFFFF, version & 0xFFFFFFFF)
    for i, sec in enumerate(sections):
        off = 8 + i * 12
        struct.pack_into("<3i", buf, off, sec["offset"], sec["size"], sec["count"])
    return bytes(buf)


def decrypt_value(encrypted: int, key: int) -> int:
    """Per-field header decrypt.  Placeholder: the real transform (XOR/add/rotate)
    is keyed by the hardcoded `metadata_key` constant inside the game's inlined
    `get_meta_header_decrypted_value`.  Override once recovered."""
    # Most likely candidate per the UC references: a 32-bit XOR.  UNVERIFIED.
    return (encrypted ^ key) & 0xFFFFFFFF


def unswap(encrypted_slots: list, permutation: list) -> list:
    """Undo the header field swap.  `permutation[i]` = index of the encrypted slot
    that holds the decrypted value of canonical field i.  Identity by default."""
    if permutation is None:
        permutation = list(range(len(encrypted_slots)))
    assert len(permutation) == len(encrypted_slots)
    return [encrypted_slots[p] for p in permutation]


def derive_transform(raw_header: bytes, clean_header: bytes):
    """Recover the header decrypt key + field-swap permutation empirically.

    Takes the ENCRYPTED+swapped 96-slot header (bytes 8..392 of a pre-zeroing
    capture) and the CLEAN 96-slot header (bytes 8..392 of a loadable oracle).
    The encrypt/decrypt is assumed to be a constant-key word transform (XOR,
    add, or sub); the swap is a fixed permutation of the 32 section slots.

    Returns (op, key, permutation) where op is 'xor'|'add'|'sub', key is the
    32-bit key, and permutation[i] is the index of the encrypted slot that
    holds the decrypted value of canonical slot i.
    """
    enc = list(struct.unpack_from("<96I", raw_header, 8))
    clean = list(struct.unpack_from("<96I", clean_header, 8))

    def decrypt_of(op, k):
        fns = {
            "xor": lambda e: (e ^ k) & 0xFFFFFFFF,
            "add": lambda e: (e + k) & 0xFFFFFFFF,
            "sub": lambda e: (e - k) & 0xFFFFFFFF,
        }
        return fns[op]

    for op in ("xor", "add", "sub"):
        # Candidate keys: force canonical slot 0 (StringLiterals.offset) onto
        # each encrypted slot in turn. The true key is the one that makes the
        # multiset of decrypted values equal the clean values.
        cand = set()
        for j, e in enumerate(enc):
            c0 = clean[0]
            if op == "xor":
                cand.add((e ^ c0) & 0xFFFFFFFF)
            elif op == "add":
                cand.add((c0 - e) & 0xFFFFFFFF)
            else:
                cand.add((e - c0) & 0xFFFFFFFF)
        for k in cand:
            dec = decrypt_of(op, k)
            perm = [None] * 96
            used = [False] * 96
            ok = True
            for i, c in enumerate(clean):
                found = False
                for j, e in enumerate(enc):
                    if not used[j] and dec(e) == (c & 0xFFFFFFFF):
                        perm[i] = j
                        used[j] = True
                        found = True
                        break
                if not found:
                    ok = False
                    break
            if ok:
                return op, k, perm

    raise ValueError(
        "no constant-key transform (xor/add/sub) maps the encrypted header onto "
        "the clean header -- the header values are not a simple word-keyed "
        "shuffle, or the capture was taken after the game zeroed the header."
    )


def restore(raw: bytes, key: int = 0, permutation: list = None) -> bytes:
    """Rebuild a loadable metadata file from a raw in-memory dump.

    NOTE: this is NOT usable on the current be_stage dump — its header is zeroed
    and its body is relocated.  Raises ValueError with that exact diagnosis.
    """
    if len(raw) < HEADER_SIZE:
        raise ValueError("raw dump smaller than a metadata header")
    if raw[:HEADER_SIZE] == b"\x00" * HEADER_SIZE:
        raise ValueError(
            "raw header is fully zeroed (be_stage dumps after the game blanks the "
            "header + first data sections). There is no encrypted header to decrypt; "
            "recover the key/permutation from GameAssembly instead, or capture the "
            "header before the game zeroes it."
        )
    # Recover the 96 encrypted int32 slots (sanity/version are already zeroed/blank).
    slots = list(struct.unpack_from("<96i", raw, 8))
    decrypted = [decrypt_value(s, key) for s in slots]
    decrypted = unswap(decrypted, permutation)
    sections = []
    for i, name in enumerate(SECTION_NAMES):
        o, sz, c = decrypted[3 * i:3 * i + 3]
        sections.append({"name": name, "offset": o, "size": sz, "count": c})
    header = build_header(sections)
    return header + raw[HEADER_SIZE:]


if __name__ == "__main__":
    import sys

    oracle = r"D:\TarkovAddonsReloaded\TarkovAddons\GameDump\135148982\global-metadata.dat"
    raw = r"D:\TarkovAddonsReloaded\TarkovAddons\GameDump\135148982\global-metadata_decrypted_raw.dat"

    with open(oracle, "rb") as f:
        od = f.read()
    hdr = parse_header(od[:HEADER_SIZE])
    print("oracle sanity=0x%08X version=%d" % (hdr["sanity"] & 0xFFFFFFFF, hdr["version"]))

    # Round-trip: rebuild the header from the decoded table, compare to oracle.
    rebuilt = build_header(hdr["sections"])
    print("header writer round-trips oracle bytes:",
          rebuilt == od[:HEADER_SIZE])

    # Decode the oracle header to JSON (useful artifact).
    out_json = r"D:\TarkovAddonsReloaded\tools\_meta_rev\new_header_decoded.json"
    with open(out_json, "w") as f:
        json.dump({
            "source": oracle,
            "note": "Loadable global-metadata.dat for build 1.3.5.1.48982 (community oracle). Header = v38+ (sanity+version+32x{offset,size,count}), 392 bytes.",
            "header_bytes": HEADER_SIZE,
            "sanity": "0xFAB11BAF",
            "version": VERSION,
            "sections_in_header_order": hdr["sections"],
        }, f, indent=2)
    print("wrote", out_json)

    # Demonstrate the blocker on the raw dump.
    with open(raw, "rb") as f:
        rd = f.read()
    try:
        restore(rd)
    except ValueError as e:
        print("restore() on raw dump -> ValueError:", e)

    if len(sys.argv) > 1 and sys.argv[1] == "--header-only":
        with open(r"D:\TarkovAddonsReloaded\tools\_meta_rev\_rebuilt_header.bin", "wb") as f:
            f.write(rebuilt)
        print("wrote rebuilt header (392 bytes)")

    # Close the self-update loop without static RE: once be_stage's early capture
    # lands a PRE-zeroing header (see module/be_stage.cpp dump_metadata), the
    # encrypted+swapped 96-slot header is right there next to the loadable oracle,
    # so the key + permutation are recoverable by direct comparison.
    if len(sys.argv) > 1 and sys.argv[1] == "--derive":
        raw_path = sys.argv[2] if len(sys.argv) > 2 else raw
        oracle_path = sys.argv[3] if len(sys.argv) > 3 else oracle
        with open(raw_path, "rb") as f:
            rawh = f.read(HEADER_SIZE)
        with open(oracle_path, "rb") as f:
            cleanh = f.read(HEADER_SIZE)
        if rawh[:HEADER_SIZE] == b"\x00" * HEADER_SIZE:
            print("ERROR: raw capture header is fully zeroed -- capture earlier.")
            sys.exit(2)
        op, key, perm = derive_transform(rawh, cleanh)
        out = {"op": op, "key": f"0x{key:08X}", "key_dec": key, "permutation": perm}
        out_path = r"D:\TarkovAddonsReloaded\tools\_meta_rev\header_transform.json"
        with open(out_path, "w") as f:
            json.dump(out, f, indent=2)
        print("derived header transform: op=%s key=0x%08X" % (op, key))
        print("permutation:", perm)
        print("wrote", out_path)
        sys.exit(0)

    if len(sys.argv) > 1 and sys.argv[1] == "--restore":
        raw_path = sys.argv[2]
        t_path = sys.argv[3] if len(sys.argv) > 3 else \
            r"D:\TarkovAddonsReloaded\tools\_meta_rev\header_transform.json"
        with open(t_path) as f:
            t = json.load(f)
        op, key, perm = t["op"], int(t["key"], 0), t["permutation"]
        if op == "xor":
            dv = lambda e: (e ^ key) & 0xFFFFFFFF
        elif op == "add":
            dv = lambda e: (e + key) & 0xFFFFFFFF
        else:
            dv = lambda e: (e - key) & 0xFFFFFFFF
        with open(raw_path, "rb") as f:
            rawd = f.read()
        if len(rawd) < HEADER_SIZE:
            print("ERROR: capture smaller than a metadata header")
            sys.exit(2)
        slots = list(struct.unpack_from("<96i", rawd, 8))
        decrypted = [dv(s) for s in slots]
        decrypted = [decrypted[p] for p in perm]
        sections = []
        for i, name in enumerate(SECTION_NAMES):
            o, sz, c = decrypted[3 * i:3 * i + 3]
            sections.append({"name": name, "offset": o, "size": sz, "count": c})
        header = build_header(sections)
        out = header + rawd[HEADER_SIZE:]
        out_path = raw_path + ".loadable"
        with open(out_path, "wb") as f:
            f.write(out)
        print("wrote loadable metadata ->", out_path, "(%d bytes)" % len(out))
        sys.exit(0)

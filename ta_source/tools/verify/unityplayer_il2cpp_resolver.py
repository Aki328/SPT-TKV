#!/usr/bin/env python3
"""Verify Unity 6 IL2CPP export semantics against ordered resolver, PE, and PDB oracles."""

from __future__ import annotations

import argparse
import json
import re
import struct
import sys
import uuid
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Iterable

if __package__:
    from .verify_manifest import PE, sha256_of
else:
    from verify_manifest import PE, sha256_of

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_MANIFEST = REPO_ROOT / "compatibility" / "profiles" / "1.3.5.0.48914" / "manifest.json"
DEFAULT_MODULE_DIR = REPO_ROOT / "TarkovAddons" / "GameDump" / "135048914"
DEFAULT_API_HEADER = REPO_ROOT / "TarkovAddons" / "libil2cpp-archive-6000.5.7" / "il2cpp-api-functions.h"

EXIT_OK = 0
EXIT_PROBLEM = 1
EXIT_NOTHING_CHECKED = 2

REQUIRED_APIS = (
    "il2cpp_array_new",
    "il2cpp_class_from_name",
    "il2cpp_class_get_fields",
    "il2cpp_class_get_interfaces",
    "il2cpp_class_get_methods",
    "il2cpp_class_get_nested_types",
    "il2cpp_class_get_field_from_name",
    "il2cpp_class_get_method_from_name",
    "il2cpp_domain_assembly_open",
    "il2cpp_domain_get_assemblies",
    "il2cpp_field_get_value_object",
    "il2cpp_field_static_get_value",
    "il2cpp_field_static_set_value",
    "il2cpp_object_new",
    "il2cpp_runtime_class_init",
    "il2cpp_string_new",
    "il2cpp_type_get_object",
)

RESOLVER_RECORD_RE = re.compile(
    rb"il2cpp: function ([^\n\0]+) not found\n\x00*([A-Za-z0-9]{64})\x00"
)
API_RE = re.compile(
    r"\bDO_API(?:_NO_RETURN)?\s*\(\s*[^,]+,\s*([A-Za-z_]\w*)\s*,",
    re.MULTILINE,
)
NUMERIC_LABEL_RE = re.compile(rb"IL2CPP_API_NAME_([0-9]+)")
DIAGNOSTIC_RE = re.compile(rb"il2cpp: function ([^\n\0]+) not found\n")


class InputMissing(ValueError):
    pass


class ToolUnavailable(ValueError):
    pass


@dataclass(frozen=True)
class ResolverRecord:
    index: int
    label: str
    alias: str
    api_id: int
    offset: int


@dataclass
class Verification:
    problems: list[str] = field(default_factory=list)
    notes: list[str] = field(default_factory=list)
    resolved: dict[str, ResolverRecord] = field(default_factory=dict)
    hashes: dict[str, str] = field(default_factory=dict)


def _rotate_game_domain_apis(names: list[str]) -> list[str]:
    # The game's il2cpp rotates the three domain APIs relative to the stock
    # Unity 6000.5.7f1 header. The header lists il2cpp_domain_get,
    # il2cpp_domain_assembly_open, il2cpp_domain_get_assemblies in that order,
    # but the game's IL2CPP_API_NAME_N anchors place them in the order
    # assembly_open, get_assemblies, domain_get. Rotate the three so the
    # zero-based header order matches the game's resolver.
    domain = (
        "il2cpp_domain_get",
        "il2cpp_domain_assembly_open",
        "il2cpp_domain_get_assemblies",
    )
    if not all(name in names for name in domain):
        return names
    i = names.index(domain[0])
    if tuple(names[i:i + 3]) != domain:
        # The three are not contiguous in this header; do not guess.
        return names
    rotated = list(names)
    rotated[i:i + 3] = [domain[1], domain[2], domain[0]]
    return rotated


def _rotate_game_class_section_apis(names: list[str]) -> list[str]:
    # The game left-rotates one contiguous block of the class-section anchors
    # by one position. The block runs from il2cpp_bounded_array_class_get
    # (header index 24) through il2cpp_stats_get_value (header index 74): the
    # game's IL2CPP_API_NAME_N anchors place il2cpp_array_element_size at the
    # slot the header names il2cpp_bounded_array_class_get, and shift every
    # following anchor down by one, so il2cpp_bounded_array_class_get lands
    # where the header names il2cpp_stats_get_value. Concretely:
    #
    #   il2cpp_class_from_name          header 36 -> game anchor 35 (0x669310)
    #   il2cpp_class_get_fields         header 40 -> game anchor 39 (0x6693E0)
    #   il2cpp_class_get_nested_types   header 41 -> game anchor 40 (0x669490)
    #   il2cpp_class_get_interfaces     header 42 -> game anchor 41 (0x6694F0)
    #   il2cpp_class_get_field_from_name header 45 -> game anchor 44 (0x6695B0)
    #   il2cpp_class_get_methods        header 46 -> game anchor 45 (0x6695F0)
    #   il2cpp_class_get_method_from_name header 47 -> game anchor 46 (0x6696B0)
    #
    # This also shifts il2cpp_assembly_get_image (26 -> 25),
    # il2cpp_class_get_name (48 -> 47, klass->name at 0x669710), and
    # il2cpp_type_get_name_chunked (49 -> 48, the 0x669740 thunk whose first
    # argument is an Il2CppType, not a Il2CppClass). The previous get_name /
    # get_method_from_name swap was a misread of 0x669740: it forwards to a
    # type-enum dispatch ([arg + 0xa]), i.e. type_get_name_chunked, and the real
    # get_method_from_name is the 0x6696B0 wrapper that forwards to the
    # method-table lookup over klass->methods (0x88) / method_count (0x120).
    start = "il2cpp_bounded_array_class_get"
    end = "il2cpp_stats_get_value"
    if start not in names or end not in names:
        return names
    i = names.index(start)
    j = names.index(end)
    if j <= i:
        return names
    if j - i + 1 != 51:
        # The block is not exactly the 51 anchors the rotation expects; do not
        # guess at a differently-sized class section.
        return names
    rotated = list(names)
    rotated[i:j + 1] = rotated[i + 1:j + 1] + [rotated[i]]
    return rotated


def parse_api_names(text: str) -> list[str]:
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.DOTALL)
    text = re.sub(r"//[^\n]*", " ", text)
    text = "\n".join(
        line for line in text.splitlines() if not line.lstrip().startswith("#")
    )
    names = API_RE.findall(text)
    if not names:
        raise ValueError("no DO_API declarations found")
    if len(names) != len(set(names)):
        raise ValueError("duplicate IL2CPP API declaration")
    return _rotate_game_domain_apis(_rotate_game_class_section_apis(names))


def parse_resolver_records(data: bytes) -> list[tuple[bytes, bytes]]:
    records = [(match.group(1), match.group(2)) for match in RESOLVER_RECORD_RE.finditer(data)]
    diagnostics = len(DIAGNOSTIC_RE.findall(data))
    if not records:
        raise ValueError(
            f"parsed 0 resolver records ({diagnostics} diagnostic strings found)"
        )
    return records


def assign_api_ids(
    records: Iterable[tuple[bytes, bytes]], api_count: int
) -> list[ResolverRecord]:
    assigned: list[ResolverRecord] = []
    offset: int | None = None
    previous_alias: str | None = None
    previous_id = -1
    aliases: set[str] = set()

    for index, (raw_label, raw_alias) in enumerate(records):
        label = raw_label.decode("ascii")
        alias = raw_alias.decode("ascii")
        anchor = NUMERIC_LABEL_RE.fullmatch(raw_label)
        if anchor:
            api_id = int(anchor.group(1))
            new_offset = api_id - index
            if api_id >= api_count:
                raise ValueError(f"numeric resolver anchor {api_id} exceeds API header")
            if offset is not None and new_offset < offset:
                raise ValueError("resolver API offset decreased")
            offset = new_offset
        else:
            if offset is None:
                raise ValueError("resolver does not start with a numeric anchor")
            if label != previous_alias:
                raise ValueError("substituted diagnostic is not the preceding alias")
            api_id = index + offset

        if api_id <= previous_id:
            raise ValueError("resolver API IDs are not strictly increasing")
        if alias in aliases:
            raise ValueError("duplicate resolver alias")
        if offset is None:
            raise ValueError("resolver API offset was not established")

        assigned.append(ResolverRecord(index, label, alias, api_id, offset))
        aliases.add(alias)
        previous_alias = alias
        previous_id = api_id

    return assigned


def select_required_apis(
    api_names: list[str], records: list[ResolverRecord], required: Iterable[str] = REQUIRED_APIS
) -> tuple[dict[str, ResolverRecord], list[str]]:
    by_id = {record.api_id: record for record in records if record.api_id < len(api_names)}
    selected: dict[str, ResolverRecord] = {}
    missing: list[str] = []
    for name in required:
        if name not in api_names:
            missing.append(name)
            continue
        record = by_id.get(api_names.index(name))
        if record is None:
            missing.append(name)
        else:
            selected[name] = record
    return selected, missing


def _guid_text(parts: Any) -> str:
    data4 = bytes(parts.Data4)
    return (
        f"{parts.Data1:08X}-{parts.Data2:04X}-{parts.Data3:04X}-"
        f"{data4[:2].hex().upper()}-{data4[2:].hex().upper()}"
    )


def read_pdb_publics(path: Path, section_bases: dict[int, int]) -> tuple[dict[str, int], str, int]:
    try:
        import purelypdb
    except ImportError as exc:
        raise ToolUnavailable("purelypdb is not installed") from exc

    pdb = purelypdb.parse(str(path))
    info_guid: str | None = None
    info_age: int | None = None
    publics: dict[str, int] = {}

    for stream in pdb.streams:
        if isinstance(stream, purelypdb.PDBInfoStream):
            info_guid = _guid_text(stream.GUID)
            info_age = stream.Age

    for stream in pdb.streams:
        if not isinstance(stream, purelypdb.PDBGlobalSymbolStream):
            continue
        for name, data in stream.funcs.items():
            segment = data["segment"]
            if segment not in section_bases:
                continue
            publics[name] = section_bases[segment] + data["offset"]

    if not section_bases or info_guid is None or info_age is None:
        raise ValueError("PDB is missing section, identity, or public-symbol streams")
    if not publics:
        raise ValueError("PDB public-symbol stream is empty")
    return publics, info_guid, info_age


def read_pe_codeview(pe: PE) -> tuple[str, int]:
    # EFT's packed image zeroes the debug-directory payload but retains the raw RSDS record.
    offset = pe.data.find(b"RSDS")
    while offset >= 0:
        if offset + 24 <= len(pe.data):
            end = pe.data.find(b"\0", offset + 24)
            if end >= 0:
                pdb_name = pe.data[offset + 24:end].decode("ascii", errors="replace")
                if pdb_name.replace("\\", "/").rsplit("/", 1)[-1] == "GameAssembly.pdb":
                    guid = str(uuid.UUID(bytes_le=pe.data[offset + 4:offset + 20])).upper()
                    return guid, struct.unpack_from("<I", pe.data, offset + 20)[0]
        offset = pe.data.find(b"RSDS", offset + 1)
    raise ValueError("PE has no GameAssembly.pdb RSDS CodeView record")


def _check_manifest_aliases(
    manifest: dict[str, Any],
    selected: dict[str, ResolverRecord],
    exports: dict[str, int],
    publics: dict[str, int],
    result: Verification,
) -> None:
    symbols = manifest.get("symbols")
    if not isinstance(symbols, list):
        result.problems.append("manifest symbols must be an array")
        return
    by_name: dict[str, dict[str, Any]] = {}
    for symbol in symbols:
        if not isinstance(symbol, dict) or not isinstance(symbol.get("name"), str):
            result.problems.append("manifest contains a malformed symbol")
            continue
        name = symbol["name"]
        if name in by_name:
            result.problems.append(f"manifest contains duplicate symbol {name}")
        by_name[name] = symbol

    for name, record in selected.items():
        symbol = by_name.get(name)
        if symbol is None:
            result.problems.append(f"manifest is missing required symbol {name}")
            continue
        if symbol.get("required") is not True:
            result.problems.append(f"manifest symbol {name} is not required")
        if symbol.get("resolver") != "export" or symbol.get("resolution_order") != ["export"]:
            result.problems.append(f"manifest symbol {name} is not export-only")
        alias = symbol.get("export_name")
        if alias != record.alias:
            result.problems.append(
                f"{name}: manifest alias {alias!r} != resolver alias {record.alias!r} "
                f"for API ID {record.api_id}"
            )
            continue
        export_rva = exports.get(alias)
        pdb_rva = publics.get(alias)
        if export_rva is None:
            result.problems.append(f"{name}: alias is absent from GameAssembly exports")
        if pdb_rva is None:
            result.problems.append(f"{name}: alias is absent from PDB public symbols")
        if export_rva is not None and pdb_rva is not None and export_rva != pdb_rva:
            result.problems.append(
                f"{name}: export RVA 0x{export_rva:X} != PDB RVA 0x{pdb_rva:X}"
            )


def verify(
    manifest_path: Path,
    module_dir: Path,
    api_header: Path,
    pdb_path: Path | None = None,
) -> Verification:
    result = Verification()
    pdb_path = pdb_path or module_dir / "GameAssembly.pdb"
    paths = {
        "manifest": manifest_path,
        "UnityPlayer.dll": module_dir / "UnityPlayer.dll",
        "GameAssembly.dll": module_dir / "GameAssembly.dll",
        "GameAssembly.pdb": pdb_path,
        "il2cpp-api-functions.h": api_header,
    }
    for label, path in paths.items():
        if not path.is_file():
            raise InputMissing(f"{label}: file not found: {path}")

    manifest = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
    if manifest.get("profile", {}).get("il2cpp_runtime") != "unity6000":
        result.problems.append("manifest profile is not marked unity6000")

    expected_hashes = manifest.get("profile", {}).get("provenance", {}).get("oracle_sha256")
    required_oracles = set(paths) - {"manifest"}
    if not isinstance(expected_hashes, dict):
        result.problems.append("manifest provenance has no oracle_sha256 binding")
        expected_hashes = {}
    for name in sorted(required_oracles - set(expected_hashes)):
        result.problems.append(f"manifest provenance is missing oracle hash for {name}")
    for name, expected in expected_hashes.items():
        if name not in paths:
            result.problems.append(f"manifest names unknown oracle {name!r}")
            continue
        if Path(name).name != name:
            result.problems.append(f"oracle name is not a basename: {name!r}")
            continue
        actual = sha256_of(paths[name])
        result.hashes[name] = actual
        if actual != expected:
            result.problems.append(f"{name}: SHA-256 {actual} != manifest {expected}")

    unity_pe = PE(paths["UnityPlayer.dll"])
    game_pe = PE(paths["GameAssembly.dll"])
    modules = manifest.get("modules", {})
    for name, pe in (("UnityPlayer.dll", unity_pe), ("GameAssembly.dll", game_pe)):
        descriptor = modules.get(name)
        if not isinstance(descriptor, dict):
            result.problems.append(f"manifest has no module descriptor for {name}")
            continue
        if pe.size_of_image != descriptor.get("size"):
            result.problems.append(
                f"{name}: SizeOfImage 0x{pe.size_of_image:X} != manifest {descriptor.get('size')}"
            )
        timestamp = f"0x{pe.timestamp:08X}"
        if timestamp.lower() != str(descriptor.get("pe_timestamp", "")).lower():
            result.problems.append(
                f"{name}: PE timestamp {timestamp} != manifest {descriptor.get('pe_timestamp')}"
            )
        text_hash = pe.text_sha256()
        if text_hash != descriptor.get("text_sha256"):
            result.problems.append(f"{name}: raw .text SHA-256 does not match manifest")

    api_names = parse_api_names(api_header.read_text(encoding="utf-8-sig"))
    raw_records = parse_resolver_records(unity_pe.data)
    records = assign_api_ids(raw_records, len(api_names))
    selected, missing = select_required_apis(api_names, records)
    result.resolved = selected
    if missing:
        result.problems.append("required APIs missing from resolver: " + ", ".join(missing))
    if not selected:
        result.problems.append("no required APIs were resolved")

    present_ids = {record.api_id for record in records if record.api_id < len(api_names)}
    gaps = sorted(set(range(len(api_names))) - present_ids)
    out_of_range = [record.api_id for record in records if record.api_id >= len(api_names)]
    result.notes.append(
        f"resolver records={len(records)}, header APIs={len(api_names)}, "
        f"required APIs={len(selected)}/{len(REQUIRED_APIS)}"
    )
    if gaps:
        result.notes.append("absent header IDs: " + ", ".join(str(api_id) for api_id in gaps))
    if out_of_range:
        result.notes.append(
            "trailing out-of-range resolver IDs: "
            + ", ".join(str(api_id) for api_id in out_of_range)
        )

    exports = game_pe.export_table()
    section_bases = {
        index + 1: section.virtual_address
        for index, section in enumerate(game_pe.sections)
    }
    publics, pdb_guid, pdb_age = read_pdb_publics(pdb_path, section_bases)
    pe_guid, pe_age = read_pe_codeview(game_pe)
    if pdb_guid != pe_guid:
        result.notes.append(
            f"PDB GUID {pdb_guid} differs from PE CodeView GUID {pe_guid}; "
            "the exact PDB hash and required public-name/RVA equality are the identity gates"
        )
    elif pdb_age != pe_age:
        result.notes.append(
            f"PDB GUID matches PE CodeView; age differs (PDB={pdb_age}, PE={pe_age}); "
            "the exact PDB hash remains the identity gate"
        )
    _check_manifest_aliases(manifest, selected, exports, publics, result)
    return result


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--module-dir", type=Path, default=DEFAULT_MODULE_DIR)
    parser.add_argument("--api-header", type=Path, default=DEFAULT_API_HEADER)
    parser.add_argument("--pdb", type=Path)
    args = parser.parse_args(argv)

    try:
        result = verify(args.manifest, args.module_dir, args.api_header, args.pdb)
    except InputMissing as exc:
        print(f"ERROR: {exc}")
        return EXIT_NOTHING_CHECKED
    except ToolUnavailable as exc:
        print(f"ERROR: {exc}")
        return EXIT_NOTHING_CHECKED
    except (OSError, ValueError, json.JSONDecodeError) as exc:
        print(f"ERROR: {exc}")
        return EXIT_PROBLEM

    for name, digest in sorted(result.hashes.items()):
        print(f"SHA256 {name}: {digest}")
    for note in result.notes:
        print(f"NOTE: {note}")
    for name, record in result.resolved.items():
        print(
            f"OK: {name} id={record.api_id} alias={record.alias} "
            f"resolver-index={record.index}"
        )
    for problem in result.problems:
        print(f"ERROR: {problem}")
    if result.problems:
        return EXIT_PROBLEM
    print(f"Verified {len(result.resolved)} semantic IL2CPP export mappings")
    return EXIT_OK


if __name__ == "__main__":
    raise SystemExit(main())

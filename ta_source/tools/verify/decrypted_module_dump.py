from __future__ import annotations

import argparse
import collections
import hashlib
import json
import math
import struct
import sys
import time
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path
from typing import Callable


@dataclass(frozen=True)
class Section:
    name: str
    virtual_size: int
    virtual_address: int
    raw_size: int
    raw_pointer: int
    characteristics: int


@dataclass(frozen=True)
class PeLayout:
    header: bytes
    header_size: int
    image_size: int
    file_size: int
    sections: tuple[Section, ...]


def parse_pe_layout(header: bytes) -> PeLayout:
    if len(header) < 0x40 or header[:2] != b"MZ":
        raise ValueError("missing DOS signature")
    pe_offset = struct.unpack_from("<I", header, 0x3C)[0]
    if pe_offset < 0x40 or pe_offset + 24 > len(header):
        raise ValueError("invalid e_lfanew")
    if header[pe_offset:pe_offset + 4] != b"PE\0\0":
        raise ValueError("missing PE signature")
    machine, section_count = struct.unpack_from("<HH", header, pe_offset + 4)
    optional_size = struct.unpack_from("<H", header, pe_offset + 20)[0]
    optional = pe_offset + 24
    if machine != 0x8664:
        raise ValueError("module is not AMD64")
    if not 1 <= section_count <= 96:
        raise ValueError("invalid section count")
    if optional_size < 120 or optional + optional_size > len(header):
        raise ValueError("invalid optional header")
    if struct.unpack_from("<H", header, optional)[0] != 0x20B:
        raise ValueError("module is not PE32+")
    image_size, header_size = struct.unpack_from("<II", header, optional + 56)
    if not header_size or not image_size or header_size > image_size:
        raise ValueError("invalid image/header size")
    section_table = optional + optional_size
    section_end = section_table + section_count * 40
    if section_end > header_size or section_end > len(header):
        raise ValueError("section table extends beyond headers")

    sections = []
    file_size = header_size
    for index in range(section_count):
        entry = section_table + index * 40
        raw_name, virtual_size, virtual_address, raw_size, raw_pointer, _, _, _, _, characteristics = \
            struct.unpack_from("<8sIIIIIIHHI", header, entry)
        name = raw_name.split(b"\0", 1)[0].decode("ascii", "replace")
        if raw_size:
            if raw_pointer < header_size:
                raise ValueError(f"section {name} overlaps headers")
            if virtual_address + raw_size > image_size:
                raise ValueError(f"section {name} exceeds image")
            if raw_pointer + raw_size > 0x100000000:
                raise ValueError(f"section {name} raw extent is invalid")
            file_size = max(file_size, raw_pointer + raw_size)
        sections.append(Section(name, virtual_size, virtual_address,
                                raw_size, raw_pointer, characteristics))
    return PeLayout(bytes(header), header_size, image_size, file_size, tuple(sections))


def reconstruct_pe(
    layout: PeLayout,
    image_base: int,
    read_memory: Callable[[int, int], bytes],
) -> bytes:
    output = bytearray(layout.file_size)
    output[:layout.header_size] = layout.header[:layout.header_size]
    for section in layout.sections:
        if not section.raw_size:
            continue
        data = read_memory(image_base + section.virtual_address, section.raw_size)
        if len(data) != section.raw_size:
            raise ValueError(
                f"short read for {section.name}: wanted {section.raw_size}, got {len(data)}")
        output[section.raw_pointer:section.raw_pointer + section.raw_size] = data
    return bytes(output)


def shannon_entropy(data: bytes) -> float:
    if not data:
        return 0.0
    counts = collections.Counter(data)
    length = len(data)
    return -sum(
        count / length * math.log2(count / length)
        for count in counts.values())


def high_entropy_executable_sections(
    layout: PeLayout,
    image: bytes,
    threshold: float = 7.8,
) -> list[str]:
    result = []
    for section in layout.sections:
        if not section.raw_size or not section.characteristics & 0x20000000:
            continue
        data = image[section.raw_pointer:section.raw_pointer + section.raw_size]
        if shannon_entropy(data) > threshold:
            result.append(section.name)
    return result


def encrypted_executable_samples(
    layout: PeLayout,
    image_base: int,
    read_memory: Callable[[int, int], bytes],
    threshold: float = 7.8,
    sample_size: int = 0x10000,
) -> list[str]:
    """Names of executable sections whose leading bytes still look encrypted.

    Reads only a small prefix of each executable section straight from the live
    process, so the caller can poll for decryption without reconstructing the
    whole 100+ MB image on every attempt.
    """
    result = []
    for section in layout.sections:
        if not section.raw_size or not section.characteristics & 0x20000000:
            continue
        amount = min(sample_size, section.raw_size)
        data = read_memory(image_base + section.virtual_address, amount)
        if shannon_entropy(data) > threshold:
            result.append(section.name)
    return result


def wait_until_decrypted(
    layout: PeLayout,
    image_base: int,
    read_memory: Callable[[int, int], bytes],
    deadline: float,
    poll_interval: float = 0.5,
    threshold: float = 7.8,
    sample_size: int = 0x10000,
    sleep: Callable[[float], None] = time.sleep,
    monotonic: Callable[[], float] = time.monotonic,
) -> None:
    """Poll the live module until its executable sections decrypt, or time out.

    IL2CPP decrypts GameAssembly shortly after the module loads; BattlEye locks
    the process later still. This waits for the decrypted window in between so a
    capture-first dump does not read still-encrypted bytes and fail.
    """
    while True:
        encrypted = encrypted_executable_samples(
            layout, image_base, read_memory, threshold, sample_size)
        if not encrypted:
            return
        if monotonic() >= deadline:
            raise TimeoutError(
                "executable sections still encrypted at deadline: "
                + ", ".join(encrypted))
        sleep(poll_interval)


def _find_process(process_name: str) -> int | None:
    import ctypes
    from ctypes import wintypes

    class ProcessEntry(ctypes.Structure):
        _fields_ = [
            ("dwSize", wintypes.DWORD),
            ("cntUsage", wintypes.DWORD),
            ("th32ProcessID", wintypes.DWORD),
            ("th32DefaultHeapID", ctypes.POINTER(ctypes.c_ulong)),
            ("th32ModuleID", wintypes.DWORD),
            ("cntThreads", wintypes.DWORD),
            ("th32ParentProcessID", wintypes.DWORD),
            ("pcPriClassBase", wintypes.LONG),
            ("dwFlags", wintypes.DWORD),
            ("szExeFile", wintypes.WCHAR * 260),
        ]

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
    kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    snapshot = kernel32.CreateToolhelp32Snapshot(0x00000002, 0)
    if snapshot == wintypes.HANDLE(-1).value:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        entry = ProcessEntry()
        entry.dwSize = ctypes.sizeof(entry)
        kernel32.Process32FirstW.argtypes = [wintypes.HANDLE, ctypes.POINTER(ProcessEntry)]
        kernel32.Process32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(ProcessEntry)]
        if not kernel32.Process32FirstW(snapshot, ctypes.byref(entry)):
            return None
        while True:
            if entry.szExeFile.casefold() == process_name.casefold():
                return entry.th32ProcessID
            if not kernel32.Process32NextW(snapshot, ctypes.byref(entry)):
                return None
    finally:
        kernel32.CloseHandle(snapshot)


def _find_module(pid: int, module_name: str):
    import ctypes
    from ctypes import wintypes

    class ModuleEntry(ctypes.Structure):
        _fields_ = [
            ("dwSize", wintypes.DWORD),
            ("th32ModuleID", wintypes.DWORD),
            ("th32ProcessID", wintypes.DWORD),
            ("GlblcntUsage", wintypes.DWORD),
            ("ProccntUsage", wintypes.DWORD),
            ("modBaseAddr", ctypes.POINTER(ctypes.c_byte)),
            ("modBaseSize", wintypes.DWORD),
            ("hModule", wintypes.HMODULE),
            ("szModulePath", wintypes.WCHAR * 261),
            ("szModule", wintypes.WCHAR * 256),
        ]

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
    kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    snapshot = kernel32.CreateToolhelp32Snapshot(0x00000008 | 0x00000010, pid)
    if snapshot == wintypes.HANDLE(-1).value:
        error = ctypes.get_last_error()
        if error == 18:
            return None
        raise ctypes.WinError(error)
    try:
        entry = ModuleEntry()
        entry.dwSize = ctypes.sizeof(entry)
        kernel32.Module32FirstW.argtypes = [wintypes.HANDLE, ctypes.POINTER(ModuleEntry)]
        kernel32.Module32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(ModuleEntry)]
        if not kernel32.Module32FirstW(snapshot, ctypes.byref(entry)):
            return None
        while True:
            if entry.szModule.casefold() == module_name.casefold():
                return ctypes.cast(entry.modBaseAddr, ctypes.c_void_p).value, \
                    entry.modBaseSize, entry.szModulePath
            if not kernel32.Module32NextW(snapshot, ctypes.byref(entry)):
                return None
    finally:
        kernel32.CloseHandle(snapshot)


def _open_process(pid: int) -> int:
    import ctypes
    from ctypes import wintypes

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel32.OpenProcess.restype = wintypes.HANDLE
    handle = kernel32.OpenProcess(0x00000410, False, pid)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    return handle


def _read_remote(handle: int, address: int, size: int) -> bytes:
    import ctypes
    from ctypes import wintypes

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.ReadProcessMemory.argtypes = [
        wintypes.HANDLE, wintypes.LPCVOID, wintypes.LPVOID,
        ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
    kernel32.ReadProcessMemory.restype = wintypes.BOOL
    output = bytearray()
    chunk_size = 4 * 1024 * 1024
    while len(output) < size:
        amount = min(chunk_size, size - len(output))
        buffer = ctypes.create_string_buffer(amount)
        read = ctypes.c_size_t()
        if not kernel32.ReadProcessMemory(
                handle, address + len(output), buffer, amount, ctypes.byref(read)):
            raise ctypes.WinError(ctypes.get_last_error())
        if read.value != amount:
            raise ValueError(
                f"short remote read at {address + len(output):#x}: "
                f"wanted {amount}, got {read.value}")
        output.extend(buffer.raw[:read.value])
    return bytes(output)


def capture_module(
    process_name: str,
    module_name: str,
    wait_seconds: float,
) -> tuple[bytes, dict]:
    import ctypes
    from ctypes import wintypes

    deadline = time.monotonic() + wait_seconds
    pid = None
    while time.monotonic() < deadline:
        pid = _find_process(process_name)
        if pid is not None:
            break
        print(f"waiting for {process_name}", flush=True)
        time.sleep(0.5)
    if pid is None:
        raise TimeoutError(f"{process_name} did not appear within {wait_seconds:g}s")

    handle = _open_process(pid)
    try:
        kernel32 = ctypes.WinDLL("kernel32")
        kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
        while True:
            found = _find_module(pid, module_name)
            if found:
                break
            if time.monotonic() >= deadline:
                raise TimeoutError(
                    f"{module_name} did not load in pid {pid} within {wait_seconds:g}s")
            print(f"waiting for {module_name} in pid {pid}", flush=True)
            time.sleep(0.5)
        base, module_size, module_path = found
        initial_header = _read_remote(handle, base, 0x1000)
        initial_layout = parse_pe_layout(initial_header)
        header = _read_remote(handle, base, initial_layout.header_size)
        layout = parse_pe_layout(header)
        if layout.image_size > module_size:
            raise ValueError(
                f"PE image size {layout.image_size:#x} exceeds module size {module_size:#x}")
        read_memory = lambda address, size: _read_remote(handle, address, size)
        wait_until_decrypted(layout, base, read_memory, deadline)
        image = reconstruct_pe(layout, base, read_memory)
        encrypted = high_entropy_executable_sections(layout, image)
        if encrypted:
            raise RuntimeError(
                "captured executable sections still look encrypted: " + ", ".join(encrypted))
        disk_hash = None
        if module_path and Path(module_path).is_file():
            disk_hash = hashlib.sha256(Path(module_path).read_bytes()).hexdigest()
        metadata = {
            "captured_at": datetime.now(timezone.utc).isoformat(),
            "process": process_name,
            "pid": pid,
            "module": module_name,
            "module_path": module_path,
            "module_base": hex(base),
            "module_size": module_size,
            "disk_sha256": disk_hash,
            "dump_sha256": hashlib.sha256(image).hexdigest(),
            "size_of_image": layout.image_size,
            "sections": [
                {
                    "name": section.name,
                    "rva": hex(section.virtual_address),
                    "raw_size": section.raw_size,
                    "raw_sha256": hashlib.sha256(
                        image[section.raw_pointer:section.raw_pointer + section.raw_size]).hexdigest(),
                }
                for section in layout.sections if section.raw_size
            ],
        }
        return image, metadata
    finally:
        kernel32.CloseHandle(handle)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Reconstruct a PE from decrypted in-memory sections without writing to the process.")
    parser.add_argument("output", type=Path)
    parser.add_argument("--process", default="EscapeFromTarkov.exe")
    parser.add_argument("--module", default="GameAssembly.dll")
    parser.add_argument("--wait-seconds", type=float, default=600)
    parser.add_argument("--overwrite", action="store_true")
    args = parser.parse_args(argv)
    if args.wait_seconds <= 0:
        parser.error("--wait-seconds must be positive")
    metadata_path = args.output.with_suffix(args.output.suffix + ".json")
    for path in (args.output, metadata_path):
        if path.exists() and not args.overwrite:
            parser.error(f"refusing to overwrite {path}")

    image, metadata = capture_module(args.process, args.module, args.wait_seconds)
    mode = "wb" if args.overwrite else "xb"
    args.output.write_bytes(image)
    with metadata_path.open(mode, encoding="utf-8") as stream:
        json.dump(metadata, stream, indent=2)
        stream.write("\n")
    print(f"wrote {args.output} ({len(image)} bytes)")
    print(f"wrote {metadata_path}")
    print(f"dump sha256 {metadata['dump_sha256']}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, RuntimeError, TimeoutError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        raise SystemExit(2)

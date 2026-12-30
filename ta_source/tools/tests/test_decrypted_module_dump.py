from __future__ import annotations

import importlib.util
import struct
import sys
from pathlib import Path

import pytest


TOOL = Path(__file__).resolve().parents[1] / "verify" / "decrypted_module_dump.py"


@pytest.fixture
def dump_module():
    spec = importlib.util.spec_from_file_location("decrypted_module_dump", TOOL)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


def make_pe() -> tuple[bytes, list[tuple[int, int, int, bytes]]]:
    header_size = 0x200
    pe_offset = 0x80
    optional = pe_offset + 24
    section_table = optional + 240
    header = bytearray(0x400)
    struct.pack_into("<H", header, 0, 0x5A4D)
    struct.pack_into("<I", header, 0x3C, pe_offset)
    header[pe_offset:pe_offset + 4] = b"PE\0\0"
    struct.pack_into("<HHIIIHH", header, pe_offset + 4,
                     0x8664, 2, 0, 0, 0, 240, 0x22)
    struct.pack_into("<H", header, optional, 0x20B)
    struct.pack_into("<I", header, optional + 56, 0x3000)
    struct.pack_into("<I", header, optional + 60, header_size)
    text = bytes.fromhex("48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 E8 00 00 00 00 48 83 C4 20 5F C3 CC CC CC")
    text += b"\xCC" * (0x100 - len(text))
    sections = [
        (b".text\0\0\0", 0x1000, 0x100, 0x200, 0x100, text),
        (b".data\0\0\0", 0x2000, 0x10, 0x400, 0x10,
         bytes(range(0x10, 0x20))),
    ]
    for index, (name, va, virtual_size, raw, raw_size, _) in enumerate(sections):
        entry = section_table + index * 40
        struct.pack_into("<8sIIIIIIHHI", header, entry, name,
                         virtual_size, va, raw_size, raw, 0, 0, 0, 0, 0x60000020)
    return bytes(header), [
        (va, raw_size, raw, data)
        for _, va, _, raw, raw_size, data in sections
    ]


def test_reconstructs_decrypted_sections_at_original_raw_offsets(dump_module):
    header, sections = make_pe()
    layout = dump_module.parse_pe_layout(header)
    image_base = 0x180000000
    memory = {}

    for virtual_address, raw_size, raw_offset, disk_data in sections:
        decrypted = bytes(value ^ 0xFF for value in disk_data)
        memory[image_base + virtual_address] = decrypted
        assert raw_offset != virtual_address

    def read_memory(address: int, size: int) -> bytes:
        data = memory[address]
        assert len(data) == size
        return data

    reconstructed = dump_module.reconstruct_pe(layout, image_base, read_memory)

    assert reconstructed[:layout.header_size] == header[:layout.header_size]
    for _, _, raw_offset, disk_data in sections:
        assert reconstructed[raw_offset:raw_offset + len(disk_data)] == bytes(
            value ^ 0xFF for value in disk_data)


def test_round_trip_of_an_unencrypted_pe_is_byte_exact(dump_module):
    header, sections = make_pe()
    layout = dump_module.parse_pe_layout(header)
    image_base = 0x180000000
    memory = {
        image_base + virtual_address: disk_data
        for virtual_address, _, _, disk_data in sections
    }
    reconstructed = dump_module.reconstruct_pe(
        layout, image_base, lambda address, size: memory[address])
    expected = bytearray(len(reconstructed))
    expected[:len(header)] = header
    for _, _, raw_offset, disk_data in sections:
        expected[raw_offset:raw_offset + len(disk_data)] = disk_data
    assert reconstructed == bytes(expected)


def test_short_remote_read_is_an_error_not_a_zero_filled_section(dump_module):
    header, sections = make_pe()
    layout = dump_module.parse_pe_layout(header)
    with pytest.raises(ValueError, match="short read"):
        dump_module.reconstruct_pe(
            layout, 0x180000000, lambda address, size: b"\0" * (size - 1))


def test_rejects_non_pe32_plus_headers(dump_module):
    header, _ = make_pe()
    header = bytearray(header)
    pe_offset = struct.unpack_from("<I", header, 0x3C)[0]
    optional = pe_offset + 24
    struct.pack_into("<H", header, optional, 0x10B)
    with pytest.raises(ValueError, match="PE32\\+"):
        dump_module.parse_pe_layout(header)


def test_high_entropy_executable_sections_are_reported(dump_module):
    header, _ = make_pe()
    layout = dump_module.parse_pe_layout(header)
    image = bytearray(0x420)
    image[:len(header)] = header
    image[0x200:0x300] = bytes(range(256))
    assert dump_module.high_entropy_executable_sections(layout, image) == [".text"]


def test_shannon_entropy_distinguishes_uniform_from_constant(dump_module):
    assert dump_module.shannon_entropy(b"") == 0.0
    assert dump_module.shannon_entropy(b"\x00" * 1024) == 0.0
    assert dump_module.shannon_entropy(bytes(range(256)) * 4) == pytest.approx(8.0)


def test_wait_until_decrypted_returns_once_sections_are_plaintext(dump_module):
    header, sections = make_pe()
    layout = dump_module.parse_pe_layout(header)
    base = 0x180000000
    memory = {base + va: data for va, _, _, data in sections}
    sleeps = []
    dump_module.wait_until_decrypted(
        layout, base, lambda address, size: memory[address][:size],
        deadline=100.0, monotonic=lambda: 0.0, sleep=sleeps.append)
    assert sleeps == []


def test_wait_until_decrypted_times_out_while_still_encrypted(dump_module):
    header, sections = make_pe()
    layout = dump_module.parse_pe_layout(header)
    base = 0x180000000
    encrypted = bytes(range(256)) * 4
    memory = {base + va: encrypted for va, _, _, _ in sections}
    clock = {"t": 0.0}

    def sleep(delay):
        clock["t"] += delay

    with pytest.raises(TimeoutError, match="still encrypted"):
        dump_module.wait_until_decrypted(
            layout, base, lambda address, size: memory[address][:size],
            deadline=2.0, poll_interval=0.5,
            monotonic=lambda: clock["t"], sleep=sleep)


def test_wait_until_decrypted_polls_until_decryption_flips(dump_module):
    header, sections = make_pe()
    layout = dump_module.parse_pe_layout(header)
    base = 0x180000000
    encrypted = bytes(range(256)) * 4
    plain = {base + va: data for va, _, _, data in sections}
    reads = {"n": 0}

    def read(address, size):
        reads["n"] += 1
        if reads["n"] <= len(sections):
            return encrypted[:size]
        return plain[address][:size]

    clock = {"t": 0.0}
    sleeps = []

    def sleep(delay):
        clock["t"] += delay
        sleeps.append(delay)

    dump_module.wait_until_decrypted(
        layout, base, read, deadline=100.0, poll_interval=0.5,
        monotonic=lambda: clock["t"], sleep=sleep)
    assert len(sleeps) == 1


@pytest.mark.skipif(sys.platform != "win32", reason="requires the Windows process snapshot API")
def test_windows_process_snapshot_handles_are_checked(dump_module):
    assert dump_module._find_process(Path(sys.executable).name) is not None

"""Carry synthetic switch bounds from the finder through C emission."""
import struct

from tools.disasm.engine import DisasmEngine
from tools.disasm.functions import Function, FunctionDetector
from tools.disasm.labels import LabelManager
from tools.disasm.loader import BinaryImage, SectionInfo
from tools.disasm.output import OutputWriter
from tools.disasm.xrefs import XRefTracker

from . import config
from .disasm import Disassembler
from .translator import BatchTranslator


def _translate(tmp_path, monkeypatch, base, data, table, count):
    size = len(data)
    text = SectionInfo(".text", base, size, 0, size, False, True, "")
    image = BinaryImage("synthetic", data, base, size, base, 0, [text])
    engine = DisasmEngine(image)
    engine.linear_sweep(text)
    engine.resync_jump_tables()
    assert engine.jump_tables == {table: table + 4 * count}

    # Supply the body extent independently, including any trailing slots.
    labels, xrefs = LabelManager(), XRefTracker()
    detector = FunctionDetector(engine, image, xrefs, labels)
    detector.functions[base] = Function(base, base + size, "example", ".text")
    writer = OutputWriter(tmp_path, engine, detector, xrefs, labels, image, [])
    writer._write_functions_json()
    path = tmp_path / "synthetic.bin"
    path.write_bytes(data)
    monkeypatch.setattr(config, "_SECTIONS", [
        config.Section(".text", base, size, 0, size, True)])
    batch = BatchTranslator(path, tmp_path / "functions.json")
    tr = batch.translator
    instructions, blocks = tr.decode_function(base, base + size)
    code = tr.translate_function(base, tr.func_db[base])
    assert code
    assert all(i.end_address <= table or i.address >= table + 4 * count
               for i in instructions)
    assert all(b.end <= table or b.start >= table + 4 * count for b in blocks)
    return tr, instructions, code


def test_inline_table_keeps_both_arms_and_only_real_unimplemented_site(
        tmp_path, monkeypatch):
    # The first pointer starts with 27 (daa). Only the second arm's actual
    # daa belongs in the tally. The first arm begins just past the last slot.
    base = 0x10013
    table = base + 12
    arms = (table + 8, table + 10)
    data = bytes.fromhex("83f801 770f ff2485") + struct.pack("<I", table)
    data += struct.pack("<II", *arms) + bytes.fromhex("40 c3 27 c3")
    tr, instructions, code = _translate(tmp_path, monkeypatch, base, data, table, 2)
    assert [i.address - base for i in instructions] == [0, 3, 5, 20, 21, 22, 23]
    for arm in arms:
        assert f"goto loc_{arm:08X};" in code
        assert f"loc_{arm:08X}: ;" in code
    assert code.count("RECOMP_UNIMPL(") == 1
    assert tr.lifter.unimplemented == {"daa": [arms[1]]}


def test_trailing_table_does_not_invent_a_call(tmp_path, monkeypatch):
    # Jump past two arms to cmp / ja arm0 / jmp [eax*4 + table].
    # The first slot starts with e8, a relative call if decoded.
    base = 0x100E6
    table = base + 18
    data = bytes.fromhex("eb04 40c3 48c3 83f801 77f7 ff2485")
    data += struct.pack("<III", table, base + 2, base + 4)
    tr, instructions, code = _translate(tmp_path, monkeypatch, base, data, table, 2)
    assert instructions[-1].end_address == table
    assert "switch: 2 entries, 2 targets" in code
    assert not tr.lifter.referenced_calls
    assert not tr.lifter.unimplemented


def test_guarded_table_preserves_pointer_shaped_epilogue(tmp_path, monkeypatch):
    # The last four bytes of add esp,16 / ret 4 read as a nearby arm.
    base = 0x4C200
    table = base + 24
    data = bytes.fromhex("83f802 7707 ff2485") + struct.pack("<I", table)
    data += bytes.fromhex("eb04 eb02 31c0 83c410 c20400")
    data += struct.pack("<III", base + 12, base + 14, base + 16)
    _, instructions, code = _translate(tmp_path, monkeypatch, base, data, table, 3)
    assert [i.mnemonic for i in instructions[-2:]] == ["add", "ret"]
    assert "esp += 8; return; /* ret 4 */" in code


def test_slot_one_table_keeps_the_dispatch_and_alignment(tmp_path, monkeypatch):
    # The displacement names bytes inside the jump. Only slots 1..3 exist.
    base = 0x10000
    table = base + 12
    data = bytes.fromhex("83e003 ff2485") + struct.pack("<I", table - 4)
    data += bytes.fromhex("9090")
    data += struct.pack("<III", base + 24, base + 26, base + 28)
    data += bytes.fromhex("40c3 48c3 90c3")
    _, instructions, code = _translate(tmp_path, monkeypatch, base, data, table, 3)
    assert [i.address - base for i in instructions[:5]] == [0, 3, 10, 11, 24]
    assert "switch: 3 entries, 3 targets" in code


def test_resync_and_cfg_cannot_decode_into_or_through_slots():
    # A truncated mov cannot borrow its immediate from the first table.
    # Overlapping alias ranges and adjacent tables form one data interval.
    data = bytes.fromhex("40 b8") + b"\x90" * 12 + bytes.fromhex("48 c3")
    d = Disassembler([(6, 14), (2, 6), (6, 10)])
    end = len(data)
    points = [1, 3, 6, 11]
    linear = d.disassemble_function(data, 0, end, resync=points)
    assert [i.address for i in linear] == [0, 14, 15]
    cfg = d.disassemble_cfg(data, 0, end, [0, *points])
    assert [i.address for i in cfg] == [0]
    cfg = d.disassemble_cfg(data, 0, end, [0, *points, 14])
    assert cfg == linear
    assert d.disassemble_function(data[3:], 3, end) == linear[1:]
    assert d.disassemble_function(data, 0, 9) == linear[:1]

"""A jump table indexed from slot 1 is measured from slot 1.

MSVC's memcpy aligns its destination through `jmp [eax*4 + TABLE]` with eax
the destination's low two bits, on a path where they are never 0. It never
reads slot 0, so the table's three real slots start one on, and slot 0 is the
last bytes of the jmp in front of the table and a nop. Measured from the
displacement that is a table of none: resync_jump_tables dropped it, and the
sweep decoded the three slots as instructions (JSRF's memcpy, 0x0017CEC0, has
two: displacements 0x0017CF20 and 0x0017D0A8). xboxrecomp #338 found the same
shape.
"""
import struct

from tools.disasm.functions import FunctionDetector
from tools.disasm.labels import LabelManager
from tools.disasm.test_returning_body_switch import BASE, _engine
from tools.disasm.xrefs import XRefTracker

ARMS = b"\x31\xc0\xc3" + b"\xb8\x01\x00\x00\x00\xc3" + b"\xb8\x02\x00\x00\x00\xc3"

DISP = BASE + 16        # the displacement: slot 0, never read
TABLE = BASE + 20       # slots 1 to 3
OTHER = BASE + 12       # the jmp in front, whose last bytes are slot 0
ARM_AT = (BASE + 32, BASE + 35, BASE + 41)
TAIL = BASE + 48        # the table the jmp in front reads


def _slot_one_switch(slots=ARM_AT):
    # +0:  cmp ecx, 4                       83 f9 04
    # +3:  jb  +12                          72 07
    # +5:  jmp dword ptr [eax*4 + DISP]     ff 24 85 <DISP>
    # +12: jmp dword ptr [ecx*4 + TAIL]     ff 24 8d <TAIL>
    # +19: nop                              90
    # +20: TABLE: slots 1 to 3 (slot 0, +16 to +19, is 00 01 00 90)
    # +32: arm1: xor eax, eax ; ret         31 c0 c3
    # +35: arm2: mov eax, 1 ; ret           b8 01 00 00 00 c3
    # +41: arm3: mov eax, 2 ; ret           b8 02 00 00 00 c3
    # +47: nop                              90
    # +48: TAIL: arm1, arm2, arm3
    data = b"\x83\xf9\x04" + b"\x72\x07"
    data += b"\xff\x24\x85" + struct.pack("<I", DISP)
    data += b"\xff\x24\x8d" + struct.pack("<I", TAIL)
    data += b"\x90"
    data += b"".join(struct.pack("<I", s) for s in slots)
    data += ARMS + b"\x90"
    data += struct.pack("<III", *ARM_AT)
    return data + b"\xcc" * 16


def test_slot_zero_is_no_address():
    data = _slot_one_switch()
    slot0 = struct.unpack_from("<I", data, DISP - BASE)[0]
    assert not BASE <= slot0 < BASE + len(data), hex(slot0)


def test_table_indexed_from_slot_one_is_measured_from_slot_one():
    engine, _ = _engine(_slot_one_switch())
    assert engine.jump_tables.get(TABLE) == TABLE + 12
    assert DISP not in engine.jump_tables
    assert engine.jump_table_entries(DISP) == list(ARM_AT)


def test_the_slots_are_data_and_the_code_around_them_is_kept():
    engine, _ = _engine(_slot_one_switch())
    # Nothing decoded over the three slots...
    assert not engine.get_instructions_in_range(TABLE, TABLE + 12)
    # ...and the jmp and nop that slot 0 is made of are still instructions.
    assert OTHER in engine.instructions
    assert OTHER + 7 in engine.instructions
    for arm in ARM_AT:
        assert arm in engine.instructions, hex(arm)


def test_function_keeps_the_arms_after_the_table():
    engine, image = _engine(_slot_one_switch())
    det = FunctionDetector(engine, image, XRefTracker(), LabelManager())
    det.detect_all([image.section])
    fn = det.functions[BASE]
    assert fn.end >= ARM_AT[2] + 6, hex(fn.end)


def test_two_slots_from_slot_one_are_not_a_table():
    # Slot 3 is no address: two slots are too few to tell from code, as for
    # any table, and nothing is taken out of the instructions.
    engine, _ = _engine(_slot_one_switch(slots=ARM_AT[:2] + (0x90909090,)))
    assert TABLE not in engine.jump_tables
    assert DISP not in engine.jump_tables
    assert engine.jump_table_entries(DISP) == []

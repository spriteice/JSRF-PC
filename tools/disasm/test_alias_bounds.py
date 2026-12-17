"""Alias entries share a measured body or stop at the next independent entry.

An alias that lands in a gap has no enclosing body, so its end used to be the
next function start, measured before the other aliases existed. A run of gap
aliases with no function between them (C++ dynamic initialisers) then each
spanned the whole run, and one at the end of a section ran into the next
section's data. An alias inside a function keeps the enclosing end: that
overlap is what lets a tail jump share the body's epilogue.
"""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

from tools.disasm.engine import DisasmEngine  # noqa: E402
from tools.disasm.functions import FunctionDetector, Function  # noqa: E402
from tools.disasm.labels import LabelManager  # noqa: E402
from tools.disasm.loader import BinaryImage, SectionInfo  # noqa: E402
from tools.recomp import config  # noqa: E402
from tools.recomp.translator import FunctionTranslator  # noqa: E402

SEC_LO, SEC_HI = 0x1000, 0x1100


def _detector(code):
    text = SectionInfo(".text", SEC_LO, len(code), 0, len(code), False, True, "")
    image = BinaryImage("synthetic", code, SEC_LO, len(code), SEC_LO, 0, [text])
    engine = DisasmEngine(image)
    engine.linear_sweep(text)
    return FunctionDetector(engine, image, None, LabelManager()), text


def test_later_start_shortens_both_aliases_to_the_earlier_return():
    # The forward branch keeps the call at +8 in the original body. Once
    # +7 is known, the owner ends at +6, before the new start.
    code = bytes.fromhex("40 41 42 7403 c3 90 43 e800000000 c3")
    det, text = _detector(code)
    det._add_candidate(SEC_LO, 1.0, "known")
    det._build_functions([text])
    original = det.functions[SEC_LO].end
    assert original == SEC_LO + len(code)
    det._alias_entries = {SEC_LO + 1: original, SEC_LO + 2: original}
    det._build_alias_entries()

    det._add_candidate(SEC_LO + 7, 1.0, "call_target")
    det._build_functions([text])
    det._close_tail_jump_targets([text])
    det._build_call_graph()
    assert det.functions[SEC_LO].end == SEC_LO + 6
    for offset, count in ((1, 4), (2, 3)):
        alias = det.functions[SEC_LO + offset]
        assert alias.end == SEC_LO + 6
        assert alias.num_instructions == count
        assert alias.calls_to == []
    assert det.functions[SEC_LO + 7].calls_to == [SEC_LO + 13]
    assert det.functions[SEC_LO + 8].calls_to == [SEC_LO + 13]


def test_gap_alias_stops_at_later_function_even_on_fallthrough():
    det, text = _detector(bytes.fromhex("40 41 42 43 c3"))
    det._alias_entries[SEC_LO] = SEC_LO + 5
    det._build_alias_entries()
    det._add_candidate(SEC_LO + 2, 1.0, "known")
    det._build_functions([text])
    det._build_alias_entries()
    assert det.functions[SEC_LO].end == SEC_LO + 2
    assert det.functions[SEC_LO + 2].end == SEC_LO + 5


def test_short_interior_entry_does_not_shorten_other_shared_entries():
    det, _ = _detector(bytes.fromhex("40 41 42 c3 43 c3"))
    det._alias_entries = {SEC_LO: SEC_LO + 6, SEC_LO + 1: SEC_LO + 2,
                          SEC_LO + 2: SEC_LO + 6, SEC_LO + 4: SEC_LO + 6}
    det._build_alias_entries()
    assert det.functions[SEC_LO].detection_method == "gap_owner"
    assert det.functions[SEC_LO].end == SEC_LO + 4
    assert det.functions[SEC_LO + 1].end == SEC_LO + 2
    assert det.functions[SEC_LO + 2].end == SEC_LO + 4
    assert det.functions[SEC_LO + 4].end == SEC_LO + 6


def test_ordinary_start_supersedes_a_previous_alias_at_the_same_address():
    det, text = _detector(bytes.fromhex("40 c3 41 c3"))
    det._alias_entries[SEC_LO] = SEC_LO + 4
    det._build_alias_entries()
    det._add_candidate(SEC_LO, 1.0, "known")
    det._build_functions([text])
    det._build_alias_entries()
    assert det.functions[SEC_LO].detection_method == "known"
    assert det.functions[SEC_LO].end == SEC_LO + 2


def test_gap_branch_across_another_alias_keeps_its_local_target():
    # je +4 / inc eax / ret / inc ecx / ret. The fallthrough and taken
    # paths must both survive when a second entry appears at +2.
    det, text = _detector(bytes.fromhex("7402 40 c3 41 c3"))
    det._alias_entries[SEC_LO] = SEC_LO + 6
    det._build_alias_entries()
    det._alias_entries[SEC_LO + 2] = SEC_LO + 6
    det._close_tail_jump_targets([text])
    assert det.functions[SEC_LO].detection_method == "gap_owner"
    assert det.functions[SEC_LO].end == SEC_LO + 6
    assert det.functions[SEC_LO + 2].detection_method == "tail_jump_alias"
    assert det.functions[SEC_LO + 2].end == SEC_LO + 6
    assert SEC_LO + 4 not in det.functions
    assert not det._pass_tail_jump_targets([text])

    # A later ordinary start must also invalidate a previously measured owner.
    det._add_candidate(SEC_LO + 2, 1.0, "known")
    det._build_functions([text])
    det._build_alias_entries()
    assert det.functions[SEC_LO].end == SEC_LO + 2
    assert det.functions[SEC_LO + 2].detection_method == "known"


def _translate_gap(code, alternate, monkeypatch):
    det, text = _detector(code)
    det.engine.resync_jump_tables()
    det._alias_entries = {SEC_LO: SEC_LO + len(code),
                          SEC_LO + alternate: SEC_LO + len(code)}
    det._close_tail_jump_targets([text])
    db = {a: dict(f.to_dict(), _addr=a, end=f.end) for a, f in det.functions.items()}
    monkeypatch.setattr(config, "_SECTIONS", [
        config.Section(".text", SEC_LO, len(code), 0, len(code), True)])
    translator = FunctionTranslator(code, db)
    return translator.translate_function(SEC_LO, db[SEC_LO])


def test_alternate_entry_at_jbe_preserves_comparison(monkeypatch):
    # cmp ecx,0 / jbe zero / inc eax / ret / xor eax,eax / ret
    code = bytes.fromhex("83f900 7602 40 c3 31c0 c3")
    body = _translate_gap(code, 3, monkeypatch)
    assert "if (CMP_BE(_fa, _fb)) goto loc_00001007;" in body
    assert "_flags /* jbe" not in body


def test_alternate_entry_in_outer_arm_keeps_inner_switch_local(monkeypatch):
    # First outer arm at +12 also has its own entry. The second arm at
    # +15 dispatches through a different table to two more local returns.
    code = bytes.fromhex("83f801 7707 ff2485") + struct.pack("<I", SEC_LO + 64)
    code += bytes.fromhex("31c0 c3 83f901 7707 ff248d") + struct.pack("<I", SEC_LO + 76)
    code += bytes.fromhex("40 c3 48 c3")
    code = code.ljust(64, b"\xcc")
    code += struct.pack("<5I", SEC_LO + 12, SEC_LO + 15, 0, SEC_LO + 27, SEC_LO + 29)
    body = _translate_gap(code, 12, monkeypatch)
    for offset in (12, 15, 27, 29):
        target = SEC_LO + offset
        assert f"if (_jt == 0x{target:08X}u) goto loc_{target:08X};" in body
        assert f"loc_{target:08X}:" in body


class _Insn:
    def __init__(self, addr, ret=False, jcc=None):
        self.address = addr
        self.end_address = addr + 4
        self.is_ret = ret
        self.is_call = False
        self.is_jump = False
        self.is_cond_jump = jcc is not None
        self.is_branch = jcc is not None
        self.jump_target = jcc
        self.jump_table = None


class _Section:
    name = "TEXT"
    virtual_addr = SEC_LO
    virtual_size = SEC_HI - SEC_LO
    raw_size = SEC_HI - SEC_LO
    executable = True


class _ShortSection(_Section):
    raw_size = 0xC0                     # the rest is an unbacked virtual tail


class _Image:
    section = _Section

    def get_section_at_va(self, addr):
        return self.section() if SEC_LO <= addr < SEC_HI else None

    def get_section_data(self, sec):
        # As BinaryImage: the file bytes, then up to 14 bytes of the
        # loader's zero fill to finish an instruction cut by raw_size.
        fill = max(min(sec.virtual_size - sec.raw_size, 14), 0)
        return bytes(sec.raw_size + fill)


class _Engine:
    jump_tables = {}

    def __init__(self, insns):
        self.instructions = {i.address: i for i in insns}

    def get_instruction(self, addr):
        return self.instructions.get(addr)

    def get_instructions_in_range(self, lo, hi):
        return [i for a, i in sorted(self.instructions.items()) if lo <= a < hi]


class _Labels:
    def get(self, addr):
        return None

    def auto_name_function(self, *args):
        pass


def _built(insns, functions, aliases, section=_Section):
    det = FunctionDetector.__new__(FunctionDetector)
    det.engine = _Engine(insns)
    det.image = _Image()
    det.image.section = section
    det.labels = _Labels()
    det.functions = {s: Function(start=s, end=e, name=f"sub_{s:08X}")
                     for s, e in functions}
    det._alias_entries = dict(aliases)
    det._build_alias_entries()
    return {a: det.functions[a].end for a in aliases}


def _code(lo, hi, rets=(), jccs=None):
    jccs = jccs or {}
    return [_Insn(a, ret=a in rets, jcc=jccs.get(a)) for a in range(lo, hi, 4)]


class AliasBoundsTest(unittest.TestCase):
    def test_a_run_of_gap_aliases_does_not_span_the_run(self):
        # Three "insn; ret" initialisers between two functions.
        insns = _code(0x1020, 0x1050, rets={0x1024, 0x1034, 0x1044})
        ends = _built(insns, [(0x1000, 0x1010), (0x1080, 0x1090)],
                      {0x1020: 0x1080, 0x1030: 0x1080, 0x1040: 0x1080})
        self.assertEqual(ends, {0x1020: 0x1030, 0x1030: 0x1040,
                                0x1040: 0x1080})

    def test_shorter_limits_survive_inside_a_function_and_in_a_gap(self):
        ends = _built(_code(0x1000, 0x1080), [(0x1000, 0x1040)],
                      {0x1010: 0x1020, 0x1050: 0x1060, 0x1070: 0x1080})
        self.assertEqual(ends, {0x1010: 0x1020, 0x1050: 0x1060,
                                0x1070: 0x1080})

    def test_gap_alias_stops_at_its_section_end(self):
        insns = _code(0x10F0, 0x1120)       # decodes on into the next section
        ends = _built(insns, [(0x1000, 0x1010)], {0x10F0: 0x1200})
        self.assertEqual(ends, {0x10F0: SEC_HI})

    def test_gap_alias_stops_at_its_sections_backed_bytes(self):
        # The fill past raw_size only finishes a cut instruction; with none
        # cut, the bound is the backed bytes, never the virtual tail.
        insns = _code(0x10A0, 0x1120)
        ends = _built(insns, [(0x1000, 0x1010)], {0x10A0: 0x1200},
                      section=_ShortSection)
        self.assertEqual(ends, {0x10A0: SEC_LO + 0xC0})

    def test_gap_alias_keeps_a_ret_cut_by_raw_size(self):
        # Spartan's D3DX: `leave; ret 0x10` with the ret's last byte in the
        # zero fill. Clamping at raw_size dropped the ret from the alias.
        insns = _code(0x10A0, 0x10BC)
        leave = _Insn(0x10BC)
        leave.end_address = 0x10BD
        ret = _Insn(0x10BD, ret=True)
        ret.end_address = 0x10C0 + 1
        ends = _built(insns + [leave, ret], [(0x1000, 0x1010)],
                      {0x10A0: 0x1200}, section=_ShortSection)
        self.assertEqual(ends, {0x10A0: 0x10C1})

    def test_alias_inside_a_function_shares_its_end(self):
        insns = _code(0x1000, 0x1080, rets={0x1024, 0x1044})
        ends = _built(insns, [(0x1000, 0x1080)],
                      {0x1020: 0x1080, 0x1040: 0x1080})
        self.assertEqual(ends, {0x1020: 0x1080, 0x1040: 0x1080})


if __name__ == "__main__":
    unittest.main()

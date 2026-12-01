"""Calls that move the frame by design are emitted without the ABI check.

__SEH_prolog, __SEH_epilog and the CRT's stack probe give back ebx, esi, edi
or esp changed, because that is their job. The lifter finds them in the
binary and emits their calls as plain calls, so the ABI check
(RECOMP_ABI_CALL, -DRECOMP_ABI_CHECK) neither reports nor repairs them. They
were once listed by address in templates/runtime/recomp_types.h, three of one
title's addresses in the runtime every title compiles against; JSRF has a
second __SEH_prolog (0x00186B80) that list never had.
"""
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

from tools.recomp import config  # noqa: E402
from tools.recomp.lifter import detect_stack_probes  # noqa: E402
from tools.recomp.translator import FunctionTranslator  # noqa: E402

BASE = 0x00010000
PROLOG = BASE + 0x20      # mov eax, fs:[0]; lea ebp, [esp+10h]; ret
PROBE = BASE + 0x40       # the XDK's _alloca_probe
PLAIN = BASE + 0x60       # ret
CHKSTK = BASE + 0x80      # MSVC's _chkstk's markers
INDIRECT = BASE + 0xA0    # call [ecx+4]; ret
BIG = BASE + 0xC0         # the probe's bytes inside a body too big to be it
BIG_SIZE = 0x50

ROOT = os.path.join(os.path.dirname(__file__), "..", "..")


def _call(at, target):
    return b"\xe8" + (target - (at + 5)).to_bytes(4, "little", signed=True)


def _image():
    img = bytearray(b"\xcc" * (0xC0 + BIG_SIZE + 0x10))

    def put(va, data):
        img[va - BASE:va - BASE + len(data)] = data

    put(BASE, _call(BASE, PROLOG) + _call(BASE + 5, PROBE)
        + _call(BASE + 10, PLAIN) + b"\xc3")
    put(PROLOG, bytes.fromhex("64a1000000008d6c2410c3"))
    put(PROBE, bytes.fromhex("85c0740bf7d803c483c004948b0050c3"))
    put(PLAIN, b"\xc3")
    put(CHKSTK, bytes.fromhex("513d00100000" "8be1" "c3"))
    put(INDIRECT, b"\xff\x51\x04\xc3")
    put(BIG, b"\x90" * 0x40 + bytes.fromhex("f7d803c483c00494") + b"\xc3")
    config._install(
        [config.Section(".text", BASE, len(img), 0x0000, len(img), True)],
        entry_point=BASE, kernel_thunk_addr=BASE, origin="frame-helper-test")
    return bytes(img)


def _db():
    def fn(va, size):
        return {"start": f"0x{va:08X}", "end": va + size, "_addr": va,
                "size": size, "name": f"sub_{va:08X}"}
    return {BASE: fn(BASE, 16), PROLOG: fn(PROLOG, 11), PROBE: fn(PROBE, 16),
            PLAIN: fn(PLAIN, 1), CHKSTK: fn(CHKSTK, 9),
            INDIRECT: fn(INDIRECT, 4), BIG: fn(BIG, BIG_SIZE)}


def test_both_forms_of_the_stack_probe_are_found_and_nothing_else():
    img, db = _image(), _db()
    assert detect_stack_probes(db, img) == (PROBE, CHKSTK)
    assert detect_stack_probes(db, None) == ()


def test_a_frame_helpers_call_is_a_plain_call_and_others_keep_the_check():
    img, db = _image(), _db()
    tr = FunctionTranslator(img, db)
    assert tr.lifter.SEH_PROLOGS == {PROLOG}
    assert tr.lifter.STACK_PROBES == {PROBE, CHKSTK}
    c = tr.translate_function(BASE, db[BASE])
    for helper in (PROLOG, PROBE):
        assert f"sub_{helper:08X}(); /* call 0x{helper:08X}, frame helper */" in c, c
        assert f"RECOMP_ABI_CALL(0x{helper:08X}u" not in c, c
    assert f"RECOMP_ABI_CALL(0x{PLAIN:08X}u, sub_{PLAIN:08X})" in c, c
    # The SEH helper still exchanges the frame pointer around its call.
    assert "g_seh_ebp = ebp; /* publish frame to SEH helper */" in c, c


def test_a_guarded_indirect_calls_frame_helper_arm_is_a_plain_call():
    img, db = _image(), _db()
    tr = FunctionTranslator(img, db, icall_sites={INDIRECT: [PROBE, PLAIN]})
    c = tr.translate_function(INDIRECT, db[INDIRECT])
    assert (f"if (_icall_target == 0x{PROBE:08X}u) {{ RECOMP_ICALL_GUARD_HIT(); "
            f"sub_{PROBE:08X}(); }}") in c, c
    assert f"RECOMP_ABI_CALL(0x{PLAIN:08X}u, sub_{PLAIN:08X})" in c, c


def test_the_runtime_header_names_no_titles_frame_helpers():
    with open(os.path.join(ROOT, "templates", "runtime", "recomp_types.h"),
              encoding="utf-8") as fh:
        header = fh.read()
    assert "RECOMP_ABI_FRAME_HELPER" not in header
    start = header.index("#define RECOMP_ABI_CALL(va, fn)")
    macro = header[start:header.index("} while (0)", start)]
    assert not re.search(r"0x[0-9A-Fa-f]{5,8}u?", macro), macro

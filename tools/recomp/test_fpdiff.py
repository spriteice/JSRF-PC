"""The default CPU conformance run must include the original fpdiff forms."""

import hashlib
import math
import struct

from tools.conformance import __main__ as runner
from tools.conformance import harness
from tools.conformance.estimates import expected_lanes, intel_estimate


def test_estimate_reference_matches_intel_capture():
    # Reconstruct the complete mantissa sweep in measurement order, including
    # both exponent parities for RSQRT. Hash from the original Xeon capture.
    words = []
    for rsqrt, exponent, shift in ((True, 127, 13), (True, 128, 13), (False, 127, 12)):
        for fraction in range(0, 1 << 23, 1 << shift):
            result = intel_estimate((exponent << 23) | fraction, rsqrt)
            assert result >> 23 == 126 and result & 0x7ff == 0
            words.append(f"0x{(result >> 11) & 0xfff:03X}")
    assert hashlib.sha256(" ".join(words).encode()).hexdigest() == (
        "3614302e48f6afaea2cf78b6c8d2d388a8e46f22d01c06599e6c2482dc39ad8f")


def test_estimates_replace_only_the_written_lanes():
    # Independent Intel vectors from tests/sse_approx, including negative
    # subnormal, overflow of the input range for RCP, and signalling NaN.
    row = struct.pack("<16x4I32x", 0x3fc00000, 0x80000001, 0x7f000000, 0x7f800001)
    cases = [c for c in runner.CASES if c.get("estimate")]
    assert len(cases) == 8
    for c in cases:
        op = c["asm"][-1].split()[0]
        assert c["estimate"] == op
        want = ([0x3f510000, 0xff800000, 0x1fb4f800, 0x7fc00001] if op.startswith("rsqrt")
                else [0x3f2aa000, 0xff800000, 0, 0x7fc00001])
        assert expected_lanes(op, row) == (want[:1] if op.endswith("ss") else want)


def _forms():
    # Independent inventory, including the forms outside the old MSVC test's
    # prefix filter. Keep exact names so losing one variant cannot pass.
    yield from """
        fld_m32 fld_m64 fld_m80 fild_m16 fild_m32 fild_m64
        fldz fld1 fldpi fldl2e fldl2t fldlg2 fldln2 fchs fabs fsqrt
        fpatan fyl2x fyl2xp1 fscale fxam_c1_sw fnstsw_m16 fcomi_then_ftst
        seq_fstp_between seq_fld_between seq_fst_between seq_mov_after_test
        seq_and_cmp_e seq_and_cmp_ne seq_two_tests seq_sahf_mov_jae
        seq_wait_sahf_jne seq_fptan_sahf_jp
        movlhps movhlps xorps_self shufps_mem shufps_self cmpneqps_mem
        movaps_load movaps_store movaps_reg movups_store movntps_store
        movss_load movss_reg movss_store movlps_load movhps_load movlps_store movhps_store
        cvtsi2ss cvtsi2ss_reg cvtss2si cvttss2si cvtss2si_mem cvtps2dq cvttps2dq
        cvtdq2ps cvtsi2sd cvtsd2si cvttsd2si cvtsd2ss cvtss2sd cvtpi2ps_mem
        cvtpi2ps_reg cvtps2pi cvttps2pi addsd subsd mulsd divsd minsd maxsd sqrtsd
        comiss_mem_jb ucomiss_mem_jb punpcklbw_m32 punpcklwd_m32
        movd_store movd_load movd_gpr movq_reg movntq_store
    """.split()
    for op in "add sub subr mul div divr".split():
        yield from (f"f{op}_m32", f"f{op}_m64", f"fi{op}_m16", f"fi{op}_m32")
        for i in range(6):
            yield f"f{op}_st0_st{i}"
            yield f"f{op}_to_st{i}"
            if i:
                yield f"f{op}p_st{i}"
    for op in ("fst", "fstp"):
        yield from (op + "_m32", op + "_m64")
    for op in ("fld", "fst", "fstp", "fxch"):
        for i in range(1 if op == "fxch" else 0, 6):
            yield f"{op}_st{i}"
    for rc in range(4):
        yield f"frndint_rc{rc}"
        for op in ("fist", "fistp", "fisttp"):
            for width in ("word", "dword", "qword"):
                if (op, width) != ("fist", "qword"):
                    yield f"{op}_{width}_rc{rc}"
    for mode in "pc0_rc0 pc0_rc1 pc2_rc2 pc3_rc3".split():
        for op in "faddp fsubp fmulp fdivp fsqrt fadd".split():
            yield f"cw_{mode}_{op}"
    for op in "fsin fcos fsincos fptan f2xm1 fprem fprem1".split():
        yield from (op, op + "_sw")
    for op in ("fprem", "fprem1"):
        yield from (op + "_loop", op + "_loop_wait")

    for op in ("fcom_m32 fcomp_m32 fcom_m64 fcomp_m64 fcom_st1 fcomp_st1 fcomp_st2 "
               "fcompp fucom_st1 fucomp_st1 fucompp ficom_m32 ficomp_m16 ftst fxam").split():
        yield op + "_sw"
        for mask in "01 04 05 40 41 44 45".split():
            for cc in ("e", "ne", "p", "np"):
                yield f"{op}_t{mask}_j{cc}"
                if op in ("fcomp_m32", "fcompp"):
                    yield f"{op}_t{mask}_set{cc}"
    for cc in "a ae b be e ne p np s ns o no l ge le g".split():
        for op in ("fcomp_m32_sahf fcom_st1_sahf fcompp_sahf fucompp_sahf ftst_sahf "
                   "comiss ucomiss fcomi fcomip fucomi fucomip").split():
            yield from (f"{op}_j{cc}", f"{op}_set{cc}")
        for op in ("fcomi", "fcomip", "fucomi", "fucomip"):
            yield f"{op}_cmov{cc}"
    for cc in "a b e ne p np le g".split():
        yield from (f"comisd_set{cc}", f"ucomisd_set{cc}")

    for op in """
        addss subss mulss divss minss maxss sqrtss rcpss rsqrtss
        addps subps mulps divps minps maxps sqrtps rcpps rsqrtps
        andps andnps orps xorps unpcklps unpckhps
        paddb paddw paddd paddsw paddusb paddusw psubb psubw psubd psubsw psubusb psubusw
        pmulhw pmullw pmaddwd pmulhuw packuswb packsswb packssdw
        punpcklbw punpcklwd punpckldq punpckhbw punpckhwd punpckhdq
        pavgb pavgw pcmpgtb pcmpgtw pcmpgtd pcmpeqb pcmpeqw pcmpeqd
        pand pandn por pxor pmaxsw pminsw pmaxub pminub psadbw
    """.split():
        yield from (op + "_reg", op + "_mem")
    for op in "psraw psrad psllw pslld psllq psrlw psrld psrlq".split():
        for count in "0 1 7 15 16 31 32 63 64 255 mm".split():
            yield f"{op}_{count}"
    for op, values in (("shufps", range(256)), ("cmpss", range(8)), ("cmpps", range(8)),
                       ("pextrw", range(4)), ("pshufw", (27, 78, 228, 0))):
        for value in values:
            yield f"{op}_{value}"


def test_default_snippets_cover_every_form():
    cases = {c["name"]: c for c in runner.CASES}
    assert len(cases) == len(runner.CASES)
    expected = {"fpdiff_" + name for name in _forms()}
    assert not expected.difference(cases)
    for name in expected:
        case = cases[name]
        assert case["whole_function"] and case["asm"] and case["inputs"], name
        assert case["exact"] == case["asm"][0].startswith("movq mm0"), name
        if case["kind"] == "sse":
            assert len(case["inputs"]) == 868, name


def test_domains_filter_only_undefined_inputs():
    rows = {c["name"]: c["inputs"] for c in runner.CASES}
    full = rows["fpdiff_fadd_m32"]
    assert len(full) == 1249
    for name, domain in (
        ("f2xm1 f2xm1_sw", lambda a, b: abs(a) <= 1),
        ("fyl2xp1", lambda a, b: abs(a) < 0.29),
        ("fprem fprem_sw fprem1 fprem1_sw",
         lambda a, b: not (math.isfinite(a) and math.isfinite(b) and b != 0
                           and abs(a) / abs(b) >= 2**62)),
    ):
        expected = [v for v in full if domain(*struct.unpack_from("<d8xd", v))]
        assert 0 < len(expected) < len(full)
        for form in name.split():
            assert rows["fpdiff_" + form] == expected
    for op in ("fprem", "fprem1"):
        assert rows[f"fpdiff_{op}_loop"] == rows[f"fpdiff_{op}_loop_wait"] == full


def test_native_labels_are_local_to_each_gcc_asm_block():
    cases = [c for c in runner.CASES if c["name"] in
             ("fpdiff_fcomi_ja", "fpdiff_fcomi_jb", "fpdiff_fprem_loop")]
    gas = harness.native_source(cases, dialect="gas")
    assert gas.count(".Ldone_%=") == 4
    assert gas.count(".Lagain_%=") == 2
    masm = harness.native_source(cases)
    assert masm.count("done:") == 2 and "jp again" in masm


def test_both_listings_keep_wrapped_bytes():
    cod = ("_nat_example PROC\n  00000\t90 90 90\tnop\n"
           "  00003\t81 c0 01 02 03\n\t04\tadd eax, 4030201h\n"
           "  00009\t90 90 90\tnop\n_nat_example ENDP\n")
    dump = ("00000000 <nat_example>:\n  0:\t90 90 90\n"
            "  3:\t81 c0 01 02 03\n  8:\t04\n  9:\t90 90 90\n")
    expected = {"example": bytes.fromhex("81 c0 01 02 03 04")}
    assert runner._snippet_bytes(cod, msvc=True) == expected
    assert runner._snippet_bytes(dump, msvc=False) == expected

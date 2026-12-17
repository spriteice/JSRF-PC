"""Intel RCP and RSQRT reference, independent of the runtime's arithmetic.

Intel Xeon measurements from 16 November 2026, checked over all input bits.
For RSQRT, sweep exponents 127 and 128 in steps of 1 << 13 mantissa units.
For RCP, sweep exponent 127 in steps of 1 << 12. Each entry records bits
22..11 of the result (exponent 126, low 11 bits zero). The exponent and
sign below extend those observations to the remaining normal inputs.
"""

from pathlib import Path
import struct


_TABLE = tuple(int(v, 16) for v in Path(__file__).with_name(
    "intel_estimates.txt").read_text(encoding="ascii").split())


def intel_estimate(bits, rsqrt):
    sign = bits & 0x80000000
    exponent = (bits >> 23) & 255
    fraction = bits & 0x7fffff
    if exponent == 0:
        return sign | 0x7f800000  # signed zero or subnormal
    if exponent == 255 and fraction:
        return bits | 0x400000  # quiet NaN
    if rsqrt:
        if sign:
            return 0xffc00000
        if exponent == 255:
            return 0
        index = (0 if exponent % 2 else 1024) + (fraction >> 13)
        result_exp = 126 - ((exponent - 127) // 2)
    else:
        if exponent >= 253:
            return sign  # infinity or an estimate below the normal range
        index = 2048 + (fraction >> 12)
        result_exp = 253 - exponent
    return sign | (result_exp << 23) | (_TABLE[index] << 11)


def expected_lanes(op, row):
    """The estimate cases read operand B and replace one or four XMM0 lanes."""
    source = struct.unpack_from("<4I", row, 16)
    count = 1 if op.endswith("ss") else 4
    return [intel_estimate(x, op.startswith("rsqrt")) for x in source[:count]]

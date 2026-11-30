"""The x87's FSIN, FCOS, FSINCOS and FPTAN values, as a Pentium III gives
them, in exact arithmetic: the vectors tests/x87_trig checks the runtime's
recomp_x87_* helpers (templates/runtime/recomp_types.h) against, and the
error budget they are held to.

The x87 reduces its operand modulo pi/4 with a 66-bit pi,
PI66 = 0xC90FDAA22168C234C * 2^-66, not the true pi: above pi/4 it returns
f(x * pi / PI66), where libm returns f(x). Here that value is worked out with
Python's decimal module at PRECISION digits, from a pi of the model's own
(Machin's formula), and rounded once to a double. At and below pi/4 the x87
reduces nothing, and f(x) is the answer.

The budget is a third of the tolerance the conformance cases hold the lifted
fsin, fcos, fsincos and fptan to against the CPU (tools/conformance/cases.py,
tol=1e-15, compared as the harness's same_double does: absolutely up to 1,
relatively above), so a helper inside it leaves the rest for the hardware's
own error. tan is held to it only where |cos| >= TAN_COS_MIN: near cos's
zeros the hardware's own tan loses its relative accuracy too.

Nothing beyond Python's standard library: run by tests/x87_trig/run.py on
any host, Intel or AMD, Linux or Windows.
"""
import math
import random
from decimal import Decimal, localcontext, ROUND_HALF_EVEN

PRECISION = 120                     # digits: x up to 2^63, and r near a zero
with localcontext() as _c:
    _c.prec = 200                   # 2^-66's 66 places and the 21 digits before
    PI66 = Decimal(0xC90FDAA22168C234C) / Decimal(2 ** 66)    # exact
PI_4 = 0.78539816339744830962       # the helpers' recomp_x87_reduces
TOP = 2.0 ** 63                     # at and above: out of range, not the helpers'
TOLERANCE = 1e-15                   # the conformance cases' tol for the x87 trig
BUDGET = TOLERANCE / 3
TAN_COS_MIN = 1e-2
PER_BINADE = 24                     # vectors at random in each binade
SEED = 20261130


def _atan_inverse(n):
    """atan(1/n) for an integer n > 1, at the context's precision."""
    x = Decimal(1) / n
    x2 = x * x
    total, term, k = x, x, 1
    while True:
        term *= -x2
        add = term / (2 * k + 1)
        if add == 0 or abs(add) < Decimal(10) ** -(PRECISION + 5):
            return total
        total += add
        k += 1


def _pi():
    with localcontext() as c:
        c.prec = PRECISION + 10
        return +(4 * (4 * _atan_inverse(5) - _atan_inverse(239)))


PI = _pi()


def _sin_cos(r):
    """sin r and cos r for |r| <= pi/4, by their series."""
    r2 = r * r
    s, c = r, Decimal(1)
    term_s, term_c, k = r, Decimal(1), 1
    small = Decimal(10) ** -(PRECISION + 5)
    while abs(term_s) > small or abs(term_c) > small:
        term_s *= -r2 / ((2 * k) * (2 * k + 1))
        term_c *= -r2 / ((2 * k - 1) * (2 * k))
        s += term_s
        c += term_c
        k += 1
    return s, c


def x87(x):
    """(sin, cos, tan) the x87 gives for x, |x| < 2^63 and finite, each
    rounded once to a double; tan is None where |cos| < TAN_COS_MIN."""
    with localcontext() as c:
        c.prec = PRECISION
        y = Decimal(x)
        if abs(x) > PI_4:
            y = y * PI / PI66
        half_pi = PI / 2
        q = (y / half_pi).to_integral_value(rounding=ROUND_HALF_EVEN)
        s, co = _sin_cos(y - q * half_pi)
        s, co = ((s, co), (co, -s), (-s, -co), (-co, s))[int(q) % 4]
        tan = float(s / co) if abs(co) >= Decimal(TAN_COS_MIN) else None
        return float(s), float(co), tan


def near_zero(k):
    """The double nearest to k * PI66 / 2: a zero of the x87's sin (k even)
    or cos (k odd), where the shift from libm is many ulps."""
    with localcontext() as c:
        c.prec = PRECISION
        return float(Decimal(k) * PI66 / 2)


def vectors():
    """The operands: the conformance cases' own above pi/4, every binade from
    pi/4 to 2^63 at random and either sign, the zeros of the x87's sin and
    cos and the doubles beside them, and a few at and below pi/4."""
    rng = random.Random(SEED)
    xs = [1e10, -1e10, 1e15, 1e18, 2.0 ** 62, -(2.0 ** 62), 355.0, -355.0,
          3.141592653589793, 100.0]
    for e in range(-1, 63):
        for _ in range(PER_BINADE):
            x = math.ldexp(1.0 + rng.random(), e)
            if PI_4 < x < TOP:
                xs.append(x if rng.random() < 0.5 else -x)
    ks = list(range(1, 17)) + [113, 226, 355, 710, 10 ** 6, 10 ** 12, 10 ** 17]
    ks += [rng.randrange(10 ** 3, 5 * 10 ** 18) for _ in range(64)]
    for k in ks:
        x = near_zero(k)
        if not PI_4 < x < TOP:
            continue
        xs += [x, -x, math.nextafter(x, 0.0), math.nextafter(x, math.inf)]
    xs += [0.5, -0.5, 0.25, 1e-10, 1e-300, 0.0, -0.0, PI_4, -PI_4]
    return xs


def within(got, want):
    """Is got inside the budget of want, as same_double compares?"""
    if math.isnan(want):
        return math.isnan(got)
    if math.isnan(got) or math.isinf(got):
        return False
    scale = max(abs(got), abs(want), 1.0)
    return abs(got - want) <= BUDGET * scale

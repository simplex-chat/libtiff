#!/usr/bin/env python3
"""Generate rational_golden.h, the reference values for test_rational.cpp.

The values are computed with exact rational arithmetic (fractions.Fraction)
and integer rounding, independently of the C implementation in
libtiff/tif_rational.c.  The output is deterministic: the random cases come
from SplitMix64 below, not from the random module, and every value that needs
rounding is rounded with integer arithmetic by exact_float(), never by the
host's floating-point evaluation.  It requires Python 3.9 or later (for
math.nextafter) with IEEE 754 binary64 floats.  Run this script by hand after
changing it, and commit the regenerated header:

    python3 test/unit/gen_rational_golden.py
"""

import math
import os
import struct
import sys
from fractions import Fraction

if sys.version_info < (3, 9):
    sys.exit("gen_rational_golden.py requires Python 3.9 or later")

UINT32_MAX = 2**32 - 1
INT32_MAX = 2**31 - 1
INT32_MIN = -(2**31)

HERE = os.path.dirname(os.path.abspath(__file__))
OUTPUT = os.path.join(HERE, "rational_golden.h")

# A quiet NaN with fixed bits: math.nan's bit pattern depends on the platform.
NAN = struct.unpack("<d", struct.pack("<Q", 0x7FF8000000000000))[0]


class SplitMix64:
    """Seeded pseudo-random numbers, fully defined by this code.

    The random module guarantees the same sequence across Python versions
    only for random(), so its integer and choice methods are not used.
    """

    MASK = 2**64 - 1

    def __init__(self, seed):
        self.state = seed & self.MASK

    def next64(self):
        self.state = (self.state + 0x9E3779B97F4A7C15) & self.MASK
        z = self.state
        z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & self.MASK
        z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & self.MASK
        return z ^ (z >> 31)

    def random(self):
        """Uniform in [0, 1), with 53 random bits."""
        return (self.next64() >> 11) * 2.0**-53

    def randint(self, a, b):
        """Uniform integer in [a, b], by rejection sampling."""
        span = b - a + 1
        bits = span.bit_length()
        assert 0 < span and bits <= 64
        while True:
            r = self.next64() >> (64 - bits)
            if r < span:
                return a + r

    def choice(self, seq):
        return seq[self.randint(0, len(seq) - 1)]

    def uniform(self, a, b):
        """a + (b - a) * random(), computed exactly and rounded once."""
        r = Fraction(self.random())
        return exact_float(Fraction(a) + (Fraction(b) - Fraction(a)) * r)


def double_bits(x):
    return struct.unpack("<Q", struct.pack("<d", x))[0]


def float_bits(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


def round_to_bits(q, bits):
    """Round the positive exact value q to bits significant bits.

    Uses integer arithmetic only: q is scaled so that its integer part has
    exactly bits bits, and the remainder decides the rounding (to nearest,
    ties to even).  Returns the rounded value as a Fraction.
    """
    _, e = frexp_fraction(q)  # 2**(e-1) <= q < 2**e
    scale = Fraction(2) ** (bits - e)
    m, rem = divmod(q * scale, 1)
    if rem > Fraction(1, 2) or (rem == Fraction(1, 2) and m % 2 == 1):
        m += 1
    return m / scale


def exact_float(q):
    """Round the exact value q to the nearest double (ties to even).

    The rounding is done by round_to_bits(); the conversion of its result to
    float divides by a power of two and is exact.  Assumes q is zero or in
    the normal range.
    """
    if q == 0:
        return 0.0
    v = float(round_to_bits(abs(q), 53))
    assert Fraction(v) == round_to_bits(abs(q), 53)
    return -v if q < 0 else v


def float_neighbours(value):
    """Return the float values adjacent to the positive float value."""
    bits = float_bits(value)
    down = struct.unpack("<f", struct.pack("<I", bits - 1))[0]
    up = struct.unpack("<f", struct.pack("<I", bits + 1))[0]
    return down, up


def check_nearest(q, value, value_bits, neighbours):
    """Check that value (bit pattern value_bits) is q correctly rounded.

    q must be no farther from value than from either adjacent representable
    value, and an exact tie must go to the even significand.  This is
    independent of how value was computed.
    """
    v = Fraction(value)
    for nb in neighbours:
        dist_v, dist_nb = abs(v - q), abs(Fraction(nb) - q)
        assert dist_v <= dist_nb, (q, value, nb)
        if dist_v == dist_nb:
            assert v != Fraction(nb)
            assert value_bits % 2 == 0, (q, value)


def frexp_fraction(v):
    """Return (m, e) with v = m * 2**e and 1/2 <= m < 1, for v > 0."""
    e = 0
    while v >= 1:
        v /= 2
        e += 1
    while v < Fraction(1, 2):
        v *= 2
        e -= 1
    return v, e


def to_real_row(n, d):
    """Reference ToDouble/ToFloat results for the magnitude n/d (d != 0)."""
    q = Fraction(n, d)
    if q == 0:
        return 0.0, True, 0.0, True
    sign = -1 if q < 0 else 1
    mag = abs(q)
    dq = round_to_bits(mag, 53)
    fq = round_to_bits(mag, 24)
    dv = float(dq)  # exact: dq has 53 significant bits
    fv = struct.unpack("<f", struct.pack("<f", float(fq)))[0]  # exact
    assert Fraction(dv) == dq and Fraction(fv) == fq
    check_nearest(mag, dv, double_bits(dv),
                  (math.nextafter(dv, 0.0), math.nextafter(dv, math.inf)))
    check_nearest(mag, fv, float_bits(fv), float_neighbours(fv))
    return (sign * dv, dq == mag, sign * fv, fq == mag)


def best_rational(m, pmax, qmax):
    """Closest p/q to the non-negative Fraction m with p <= pmax, q <= qmax.

    Ties go to the smaller denominator, then the smaller numerator.  This
    walks the Stern-Brocot tree with binary-searched batch steps and compares
    candidates by exact distance; it is written independently of the
    continued-fraction code in tif_rational.c.  Requires m <= pmax.
    """
    lo = (0, 1)  # largest admissible fraction known to be <= m
    hi = (1, 0)  # smallest admissible fraction known to be >= m (1/0 = inf)

    def admissible(f):
        return f[0] <= pmax and f[1] <= qmax

    def batch(base, step, keep):
        # Largest k >= 1 with base + k*step admissible and keep() true, or 0.
        def ok(k):
            f = (base[0] + k * step[0], base[1] + k * step[1])
            return admissible(f) and keep(Fraction(f[0], f[1]))

        if not ok(1):
            return 0
        lo_k, hi_k = 1, 2
        while ok(hi_k):
            lo_k, hi_k = hi_k, hi_k * 2
        while hi_k - lo_k > 1:
            mid = (lo_k + hi_k) // 2
            if ok(mid):
                lo_k = mid
            else:
                hi_k = mid
        return lo_k

    while True:
        if Fraction(lo[0], lo[1]) == m:
            return lo
        if hi[1] != 0 and Fraction(hi[0], hi[1]) == m:
            return hi
        k = batch(lo, hi, lambda f: f <= m)
        if k:
            lo = (lo[0] + k * hi[0], lo[1] + k * hi[1])
            continue
        k = batch(hi, lo, lambda f: f >= m)
        if k:
            hi = (hi[0] + k * lo[0], hi[1] + k * lo[1])
            continue
        break
    cands = [lo] + ([hi] if hi[1] != 0 else [])
    cands.sort(key=lambda f: (abs(Fraction(f[0], f[1]) - m), f[1], f[0]))
    return cands[0]


def from_double_ref(x, signed):
    """Reference FromDouble: (status, numerator, denominator)."""
    if math.isnan(x):
        return "TIFF_RATIONAL_UNDEFINED", 0, 0
    if math.isinf(x):
        return "TIFF_RATIONAL_RANGE", 0, 0
    if x == 0:
        return "TIFF_RATIONAL_EXACT", 0, 1
    m = Fraction(x)
    neg = m < 0
    if signed:
        pmax = 2**31 if neg else INT32_MAX
        qmax = INT32_MAX
    else:
        if neg:
            return "TIFF_RATIONAL_RANGE", 0, 0
        pmax = qmax = UINT32_MAX
    if abs(m) > pmax:
        return "TIFF_RATIONAL_RANGE", 0, 0
    p, q = best_rational(abs(m), pmax, qmax)
    exact = Fraction(p, q) == abs(m)
    if p == 0:
        q = 1
    return status_name(exact), -p if neg else p, q


def from_double_cases(rng, signed):
    cases = [0.5, -0.0, 3.0, 0.1, exact_float(Fraction(1, 3)), math.pi,
             -math.pi, 4294967295.0,
             4294967294.5, 4294967295.25, 2147483647.0, 2147483646.5,
             -2147483647.5, -2147483648.0, 2147483648.0, 2.0**-31,
             2.0**-32, 2.0**-33, 1e-300, 5e-324, -1e-300, 0.999999999999,
             1.7976931348623157e308, math.inf, -math.inf, NAN,
             # Ties between different denominators: the smaller wins.
             2147483647.75, -1073741823.25]
    for edge in [0.0, 2.0**31, -(2.0**31), 4294967295.0, 2.0**-31, 2.0**-32,
                 2.0**-33, 1.0]:
        cases.append(math.nextafter(edge, math.inf))
        cases.append(math.nextafter(edge, -math.inf))
    for _ in range(700):
        cases.append(rng.random())
    for _ in range(700):
        cases.append(math.ldexp(rng.random(), rng.randint(-80, 33)))
    for _ in range(600):
        lo = -3e9 if signed else 0.0
        cases.append(rng.uniform(lo, 4.3e9))
    return cases


def emit_from_double(out, name, cases, signed):
    out.append(f"static const FromDoubleRow {name}[] = {{")
    for x in cases:
        st, p, q = from_double_ref(x, signed)
        out.append(f"    {{0x{double_bits(x):016x}u, {st}, {p}, {q}}},")
    out.append("};")
    out.append("")


def bounded_ref(value, signed_target):
    """Reference for a rational value converted to a 32-bit target type.

    Returns (status, numerator, denominator) for the canonical form if it
    fits, otherwise the closest representable value.
    """
    if signed_target:
        lo, hi, qmax = INT32_MIN, INT32_MAX, INT32_MAX
    else:
        lo, hi, qmax = 0, UINT32_MAX, UINT32_MAX
    if value < lo or value > hi:
        return "TIFF_RATIONAL_RANGE", 0, 0
    if value == 0:
        return "TIFF_RATIONAL_EXACT", 0, 1
    n, d = value.numerator, value.denominator
    if lo <= n <= hi and d <= qmax:
        return "TIFF_RATIONAL_EXACT", n, d
    neg = value < 0
    pmax = -lo if neg else hi
    p, q = best_rational(abs(value), pmax, qmax)
    assert Fraction(p, q) != abs(value)
    if p == 0:
        q = 1
    return "TIFF_RATIONAL_ROUNDED", -p if neg else p, q


def to_signed_cases(rng):
    cases = [(6, 4), (2**31, 1), (2**32 - 2, 2), (1, 3000000000),
             (3000000001, 2), (UINT32_MAX, UINT32_MAX), (UINT32_MAX, 2),
             (UINT32_MAX - 1, UINT32_MAX), (1, UINT32_MAX), (0, UINT32_MAX),
             # Tie between 0/1 and 1/2147483647: the smaller denominator.
             (1, UINT32_MAX - 1)]
    for _ in range(300):
        cases.append((rng.randint(0, UINT32_MAX), rng.randint(1, UINT32_MAX)))
    for _ in range(300):
        # Values in range whose components may not fit.
        d = rng.randint(1, UINT32_MAX)
        cases.append((rng.randint(0, min(UINT32_MAX, d * INT32_MAX)), d))
    return cases


def reduce_signed_cases(rng):
    cases = [(6, -4), (0, -7), (INT32_MIN, INT32_MIN), (INT32_MIN, 2),
             (INT32_MIN, -1), (INT32_MIN, -3), (1, INT32_MIN),
             (-1, INT32_MIN), (3, INT32_MIN), (INT32_MAX, INT32_MIN),
             (INT32_MIN, -INT32_MAX), (INT32_MIN, 1), (INT32_MIN, -2)]
    for _ in range(300):
        odd = rng.randint(-(2**30), 2**30 - 1) * 2 + 1
        cases.append((INT32_MIN, -abs(odd)))
        cases.append((odd, INT32_MIN))
    for _ in range(300):
        d = 0
        while d == 0:
            d = rng.randint(INT32_MIN, INT32_MAX)
        cases.append((rng.randint(INT32_MIN, INT32_MAX), d))
    return cases


def emit_conv(out, name, ctype, cases):
    out.append(f"static const ConvRow<{ctype}> {name}[] = {{")
    for n, d in cases:
        st, p, q = bounded_ref(Fraction(n, d), True)
        out.append(f"    {{{n}, {d}, {st}, {p}, {q}}},")
    out.append("};")
    out.append("")


def compare_cases(rng, signed):
    if signed:
        lo, hi = INT32_MIN, INT32_MAX
        special = [(0, 1), (0, -3), (1, 2), (-1, -2), (1, -2), (-1, 2),
                   (INT32_MIN, 1), (INT32_MIN, -1), (1, INT32_MIN),
                   (INT32_MIN, INT32_MIN), (INT32_MAX, 1), (INT32_MAX, -1),
                   (INT32_MAX, INT32_MIN), (INT32_MIN, INT32_MAX),
                   (INT32_MAX - 1, INT32_MAX), (INT32_MAX, INT32_MAX - 1),
                   (2, 4), (-3, 6), (5, 0), (0, 0)]
    else:
        lo, hi = 0, UINT32_MAX
        special = [(0, 1), (0, 7), (1, 2), (2, 4), (1, 3), (UINT32_MAX, 1),
                   (1, UINT32_MAX), (UINT32_MAX, UINT32_MAX),
                   (UINT32_MAX - 1, UINT32_MAX),
                   (UINT32_MAX - 2, UINT32_MAX - 1), (2**31, 1),
                   (1, 2**31), (5, 0), (0, 0)]
    cases = [(a, b) for a in special for b in special]

    def rand_rational():
        return (rng.randint(lo, hi), rng.randint(lo, hi))

    for _ in range(300):
        cases.append((rand_rational(), rand_rational()))
    for _ in range(300):
        # Nearly equal values: scaled copies and close neighbours.
        n, d = rand_rational()
        k = rng.randint(1, 4)
        if lo <= n * k <= hi and lo <= d * k <= hi:
            cases.append(((n, d), (n * k, d * k)))
        cases.append(((n, d), (min(max(n + rng.choice([-1, 1]), lo), hi), d)))
    return cases


def emit_compare(out, name, ctype, cases):
    out.append(f"static const CompareRow<{ctype}> {name}[] = {{")
    for (an, ad), (bn, bd) in cases:
        if ad == 0 or bd == 0:
            st, res = "TIFF_RATIONAL_UNDEFINED", 0
        else:
            a, b = Fraction(an, ad), Fraction(bn, bd)
            st, res = "TIFF_RATIONAL_EXACT", (a > b) - (a < b)
        out.append(f"    {{{an}, {ad}, {bn}, {bd}, {st}, {res}}},")
    out.append("};")
    out.append("")


def status_name(exact):
    return "TIFF_RATIONAL_EXACT" if exact else "TIFF_RATIONAL_ROUNDED"


def to_real_unsigned_cases(rng):
    cases = [
        (1, 2), (1, 3), (2, 3), (6, 4), (0, 5), (UINT32_MAX, 1),
        (1, UINT32_MAX), (UINT32_MAX, UINT32_MAX), (UINT32_MAX, 2),
        (16777217, 1), (16777219, 1), (33554433, 2), (33554435, 2),
        (2**31, 1), (1, 2**31), (3, 2**31), (2**32 - 3, 7),
        # Double rounding through double gives the wrong float for these.
        (694836526, 1760628318), (570425326, 570425343),
    ]
    for _ in range(200):
        cases.append((rng.randint(0, UINT32_MAX), rng.randint(1, UINT32_MAX)))
    for _ in range(80):
        # Numerators near powers of two hit float ties and carries.
        k = rng.randint(24, 31)
        cases.append(((1 << k) + rng.randint(-3, 3), rng.choice([1, 2, 4])))
    return cases


def to_real_signed_cases(rng):
    cases = [
        (INT32_MIN, 1), (INT32_MIN, -1), (1, INT32_MIN), (-1, INT32_MIN),
        (INT32_MIN, INT32_MIN), (INT32_MAX, INT32_MIN), (-1, -2), (1, -3),
        (0, -5), (INT32_MAX, 1), (-INT32_MAX, 3), (-16777217, 1),
        (16777219, -1),
    ]
    for _ in range(200):
        d = 0
        while d == 0:
            d = rng.randint(INT32_MIN, INT32_MAX)
        cases.append((rng.randint(INT32_MIN, INT32_MAX), d))
    for _ in range(80):
        k = rng.randint(24, 30)
        n = (1 << k) + rng.randint(-3, 3)
        cases.append((rng.choice([n, -n]), rng.choice([1, -1, 2, -4])))
    return cases


def emit_to_real(out, name, ctype, cases):
    out.append(f"static const ToRealRow<{ctype}> {name}[] = {{")
    for n, d in cases:
        dv, dexact, fv, fexact = to_real_row(n, d)
        out.append(
            f"    {{{n}, {d}, 0x{double_bits(dv):016x}u, {status_name(dexact)}, "
            f"0x{float_bits(fv):08x}u, {status_name(fexact)}}},"
        )
    out.append("};")
    out.append("")


def main():
    rng = SplitMix64(1112)
    out = [
        "// Generated by gen_rational_golden.py; do not edit.",
        "// clang-format off",
        "",
        "#ifndef TIFF_TEST_RATIONAL_GOLDEN_H",
        "#define TIFF_TEST_RATIONAL_GOLDEN_H",
        "",
        "#include \"tiffio.h\"",
        "",
        "#include <cstdint>",
        "",
        "// ToDouble/ToFloat: {numerator, denominator, double bits, status,",
        "// float bits, status}.",
        "template <typename T> struct ToRealRow",
        "{",
        "    T numerator;",
        "    T denominator;",
        "    uint64_t double_bits;",
        "    TIFFRationalStatus double_status;",
        "    uint32_t float_bits;",
        "    TIFFRationalStatus float_status;",
        "};",
        "",
    ]
    emit_to_real(out, "kToRealUnsigned", "uint32_t",
                 to_real_unsigned_cases(rng))
    signed_cases = to_real_signed_cases(rng)
    # INT32_MIN cannot be written as a literal of type int32_t.
    out.append("#define GOLDEN_INT32_MIN (-2147483647 - 1)")
    start = len(out)
    emit_to_real(out, "kToRealSigned", "int32_t", signed_cases)
    for i in range(start, len(out)):
        out[i] = out[i].replace(str(INT32_MIN), "GOLDEN_INT32_MIN")
    out.extend([
        "// FromDouble: {double bits, status, numerator, denominator}; the",
        "// numerator and denominator are meaningful only for written results.",
        "struct FromDoubleRow",
        "{",
        "    uint64_t bits;",
        "    TIFFRationalStatus status;",
        "    int64_t numerator;",
        "    int64_t denominator;",
        "};",
        "",
    ])
    emit_from_double(out, "kFromDoubleUnsigned",
                     from_double_cases(rng, False), False)
    emit_from_double(out, "kFromDoubleSigned",
                     from_double_cases(rng, True), True)
    out.extend([
        "// TIFFRationalToSRational and TIFFSRationalReduce: {numerator,",
        "// denominator, status, result numerator, result denominator}.",
        "template <typename T> struct ConvRow",
        "{",
        "    T numerator;",
        "    T denominator;",
        "    TIFFRationalStatus status;",
        "    int64_t result_numerator;",
        "    int64_t result_denominator;",
        "};",
        "",
    ])
    emit_conv(out, "kToSigned", "uint32_t", to_signed_cases(rng))
    start = len(out)
    emit_conv(out, "kReduceSigned", "int32_t", reduce_signed_cases(rng))
    for i in range(start, len(out)):
        # Only the input columns are int32_t; result columns are int64_t.
        out[i] = out[i].replace("{" + str(INT32_MIN) + ",",
                                "{GOLDEN_INT32_MIN,")
        out[i] = out[i].replace(", " + str(INT32_MIN) + ", TIFF",
                                ", GOLDEN_INT32_MIN, TIFF")
    out.extend([
        "// Compare: {a numerator, a denominator, b numerator, b denominator,",
        "// status, result}; the result is meaningful only for EXACT.",
        "template <typename T> struct CompareRow",
        "{",
        "    T a_numerator;",
        "    T a_denominator;",
        "    T b_numerator;",
        "    T b_denominator;",
        "    TIFFRationalStatus status;",
        "    int result;",
        "};",
        "",
    ])
    emit_compare(out, "kCompareUnsigned", "uint32_t", compare_cases(rng, False))
    start = len(out)
    emit_compare(out, "kCompareSigned", "int32_t", compare_cases(rng, True))
    for i in range(start, len(out)):
        # Only the four input columns hold int32_t values.
        out[i] = out[i].replace(str(INT32_MIN), "GOLDEN_INT32_MIN")
    out.append("#endif")
    with open(OUTPUT, "w", newline="\n") as f:
        f.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main()

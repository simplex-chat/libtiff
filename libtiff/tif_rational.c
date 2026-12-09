/*
 * Copyright (c) 2026, Roger Leigh
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included
 * in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

/**
 * @file tif_rational.c
 * @brief Validate, convert, reduce and compare exact rational values.
 * @ingroup libtiff_public_rational
 *
 * Pure functions on TIFFRational and TIFFSRational values. They take no TIFF
 * handle, keep no state, report every outcome through TIFFRationalStatus,
 * and compute in integers so that results do not depend on the host's
 * floating-point evaluation.
 */

#include "tiffiop.h"

#include <math.h>

/** @brief Significand width of an IEEE 754 double, in bits.
 * @ingroup libtiff_private_arithmetic */
#define TIFF_RATIONAL_DOUBLE_BITS 53
/** @brief Significand width of an IEEE 754 float, in bits.
 * @ingroup libtiff_private_arithmetic */
#define TIFF_RATIONAL_FLOAT_BITS 24

int TIFFRationalIsValid(TIFFRational r) { return r.denominator != 0; }

int TIFFSRationalIsValid(TIFFSRational r) { return r.denominator != 0; }

/**
 * @brief Round a positive quotient to a binary significand of a given width.
 * @ingroup libtiff_private_arithmetic
 *
 * Computes n/d by integer long division, rounds it to @p sigbits significant
 * bits (round-to-nearest, ties-to-even), and scales it with ldexp(). No
 * floating-point division is involved, so the result does not depend on the
 * host's evaluation precision. The result is a normal number in both double
 * and float for any 32-bit operands.
 *
 * @param[in] n Numerator magnitude, 1 to 2^32.
 * @param[in] d Denominator magnitude, 1 to 2^32.
 * @param[in] sigbits Significand width: 53 for double or 24 for float.
 * @param[out] out Non-NULL; receives the rounded quotient, exactly
 * representable with @p sigbits significant bits.
 * @return 1 if the quotient was exact, 0 if it was rounded.
 */
static int TIFFRationalQuotientToReal(uint64_t n, uint64_t d, int sigbits,
                                      double *out)
{
    const uint64_t limit = (uint64_t)1 << (sigbits + 1);
    uint64_t w = n / d; /* quotient bits generated so far */
    uint64_t r = n % d; /* remainder; always below d */
    int fracbits = 0;   /* number of fraction bits in w */
    int shift = 0;      /* low bits of w discarded below */
    int sticky;
    uint64_t sig;
    int round;

    /* Generate quotient bits until w has at least sigbits + 2 bits: the
     * significand, one rounding bit, and one more so that a following shift
     * can only discard bits. r < d <= 2^32, so 2r fits in 64 bits. */
    while (w < limit)
    {
        r <<= 1;
        w <<= 1;
        if (r >= d)
        {
            r -= d;
            w |= 1;
        }
        fracbits++;
    }
    sticky = r != 0;

    /* A large integer part (float only) can give w more bits than needed;
     * fold the excess into the sticky bit. */
    while ((w >> shift) >= limit)
    {
        shift++;
    }
    if (shift > 0)
    {
        if ((w & (((uint64_t)1 << shift) - 1)) != 0)
        {
            sticky = 1;
        }
        w >>= shift;
    }

    sig = w >> 1;
    round = (int)(w & 1);
    if (round && (sticky || (sig & 1)))
    {
        sig++; /* may reach 2^sigbits, which is still exact */
    }
    *out = ldexp((double)sig, shift - fracbits + 1);
    return !round && !sticky;
}

/**
 * @brief Convert a rational magnitude and sign to a correctly rounded real.
 * @ingroup libtiff_private_arithmetic
 *
 * Shared by the four ToDouble and ToFloat functions after they have checked
 * the output pointer and denominator.
 *
 * @param[in] negative Nonzero if the value is negative.
 * @param[in] n Numerator magnitude, 0 to 2^32.
 * @param[in] d Denominator magnitude, 1 to 2^32.
 * @param[in] sigbits Significand width: 53 for double or 24 for float.
 * @param[out] out Non-NULL; receives the result.
 * @return TIFF_RATIONAL_EXACT or TIFF_RATIONAL_ROUNDED.
 */
static TIFFRationalStatus TIFFRationalMagnitudeToReal(int negative, uint64_t n,
                                                      uint64_t d, int sigbits,
                                                      double *out)
{
    double v;
    int exact;

    if (n == 0)
    {
        *out = 0.0;
        return TIFF_RATIONAL_EXACT;
    }
    exact = TIFFRationalQuotientToReal(n, d, sigbits, &v);
    *out = negative ? -v : v;
    return exact ? TIFF_RATIONAL_EXACT : TIFF_RATIONAL_ROUNDED;
}

/**
 * @brief Split a signed rational into a sign and magnitudes.
 * @ingroup libtiff_private_arithmetic
 *
 * Works in 64 bits, so INT32_MIN components are safe.
 *
 * @param[in] r Value to split; a zero denominator gives d = 0.
 * @param[out] n Non-NULL; receives the numerator magnitude.
 * @param[out] d Non-NULL; receives the denominator magnitude.
 * @return 1 if the value is negative, otherwise 0.
 */
static int TIFFSRationalMagnitude(TIFFSRational r, uint64_t *n, uint64_t *d)
{
    const int64_t num = r.numerator;
    const int64_t den = r.denominator;

    *n = (uint64_t)(num < 0 ? -num : num);
    *d = (uint64_t)(den < 0 ? -den : den);
    return num != 0 && ((num < 0) != (den < 0));
}

TIFFRationalStatus TIFFRationalToDouble(TIFFRational r, double *value)
{
    if (value == NULL)
    {
        return TIFF_RATIONAL_INVALID_ARGUMENT;
    }
    if (r.denominator == 0)
    {
        return TIFF_RATIONAL_UNDEFINED;
    }
    return TIFFRationalMagnitudeToReal(0, r.numerator, r.denominator,
                                       TIFF_RATIONAL_DOUBLE_BITS, value);
}

TIFFRationalStatus TIFFSRationalToDouble(TIFFSRational r, double *value)
{
    uint64_t n, d;
    int negative;

    if (value == NULL)
    {
        return TIFF_RATIONAL_INVALID_ARGUMENT;
    }
    negative = TIFFSRationalMagnitude(r, &n, &d);
    if (d == 0)
    {
        return TIFF_RATIONAL_UNDEFINED;
    }
    return TIFFRationalMagnitudeToReal(negative, n, d,
                                       TIFF_RATIONAL_DOUBLE_BITS, value);
}

TIFFRationalStatus TIFFRationalToFloat(TIFFRational r, float *value)
{
    TIFFRationalStatus status;
    double v;

    if (value == NULL)
    {
        return TIFF_RATIONAL_INVALID_ARGUMENT;
    }
    if (r.denominator == 0)
    {
        return TIFF_RATIONAL_UNDEFINED;
    }
    status = TIFFRationalMagnitudeToReal(0, r.numerator, r.denominator,
                                         TIFF_RATIONAL_FLOAT_BITS, &v);
    *value = (float)v; /* exact: v has at most 24 significant bits */
    return status;
}

TIFFRationalStatus TIFFSRationalToFloat(TIFFSRational r, float *value)
{
    TIFFRationalStatus status;
    uint64_t n, d;
    int negative;
    double v;

    if (value == NULL)
    {
        return TIFF_RATIONAL_INVALID_ARGUMENT;
    }
    negative = TIFFSRationalMagnitude(r, &n, &d);
    if (d == 0)
    {
        return TIFF_RATIONAL_UNDEFINED;
    }
    status = TIFFRationalMagnitudeToReal(negative, n, d,
                                         TIFF_RATIONAL_FLOAT_BITS, &v);
    *value = (float)v; /* exact: v has at most 24 significant bits */
    return status;
}

/**
 * @brief Hold an unsigned 128-bit integer for exact intermediate results.
 * @ingroup libtiff_private_arithmetic
 *
 * Portable C99 has no 128-bit integer type. Only the operations the
 * best-approximation search needs are provided.
 */
typedef struct
{
    /** @brief High 64 bits. */
    uint64_t hi;
    /** @brief Low 64 bits. */
    uint64_t lo;
} TIFFRationalU128;

/**
 * @brief Widen a 64-bit value to 128 bits.
 * @ingroup libtiff_private_arithmetic
 *
 * @param[in] v Value to widen.
 * @return v as a 128-bit value.
 */
static TIFFRationalU128 TIFFRationalU128From(uint64_t v)
{
    TIFFRationalU128 r;
    r.hi = 0;
    r.lo = v;
    return r;
}

/**
 * @brief Form a power of two as a 128-bit value.
 * @ingroup libtiff_private_arithmetic
 *
 * @param[in] k Exponent, 0 to 127.
 * @return 2^k.
 */
static TIFFRationalU128 TIFFRationalU128Pow2(int k)
{
    TIFFRationalU128 r;
    r.hi = k >= 64 ? (uint64_t)1 << (k - 64) : 0;
    r.lo = k < 64 ? (uint64_t)1 << k : 0;
    return r;
}

/**
 * @brief Multiply two 64-bit values exactly.
 * @ingroup libtiff_private_arithmetic
 *
 * @param[in] a First factor.
 * @param[in] b Second factor.
 * @return The full 128-bit product.
 */
static TIFFRationalU128 TIFFRationalMul64(uint64_t a, uint64_t b)
{
    const uint64_t mask = 0xFFFFFFFFU;
    const uint64_t a0 = a & mask, a1 = a >> 32;
    const uint64_t b0 = b & mask, b1 = b >> 32;
    const uint64_t p00 = a0 * b0;
    const uint64_t p01 = a0 * b1;
    const uint64_t p10 = a1 * b0;
    const uint64_t p11 = a1 * b1;
    /* Sum of the middle partial products and the carry out of p00; at most
     * 3 * (2^32 - 1), so it fits in 64 bits. */
    const uint64_t mid = (p00 >> 32) + (p01 & mask) + (p10 & mask);
    TIFFRationalU128 r;
    /* Mask before shifting: the high half of mid is carried into r.hi below,
     * and shifting it out would trip -fsanitize=unsigned-shift-base. */
    r.lo = ((mid & mask) << 32) | (p00 & mask);
    r.hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
    return r;
}

/**
 * @brief Multiply a 128-bit value by a 64-bit value.
 * @ingroup libtiff_private_arithmetic
 *
 * The caller guarantees that the product is below 2^128.
 *
 * @param[in] a 128-bit factor.
 * @param[in] b 64-bit factor.
 * @return a * b.
 */
static TIFFRationalU128 TIFFRationalU128Mul(TIFFRationalU128 a, uint64_t b)
{
    TIFFRationalU128 r = TIFFRationalMul64(a.lo, b);
    r.hi += a.hi * b;
    return r;
}

/**
 * @brief Compare two 128-bit values.
 * @ingroup libtiff_private_arithmetic
 *
 * @param[in] a First value.
 * @param[in] b Second value.
 * @return Negative, zero or positive as a is less than, equal to or greater
 * than b.
 */
static int TIFFRationalU128Cmp(TIFFRationalU128 a, TIFFRationalU128 b)
{
    if (a.hi != b.hi)
    {
        return a.hi < b.hi ? -1 : 1;
    }
    if (a.lo != b.lo)
    {
        return a.lo < b.lo ? -1 : 1;
    }
    return 0;
}

/**
 * @brief Divide a 128-bit value by a 64-bit divisor.
 * @ingroup libtiff_private_arithmetic
 *
 * Shift-and-subtract long division; the divisor bound keeps every partial
 * remainder within 64 bits.
 *
 * @param[in] u Dividend.
 * @param[in] v Divisor, 1 to 2^63.
 * @param[out] q Non-NULL; receives the quotient.
 * @param[out] r Non-NULL; receives the remainder.
 */
static void TIFFRationalU128DivMod(TIFFRationalU128 u, uint64_t v,
                                   TIFFRationalU128 *q, uint64_t *r)
{
    uint64_t rem = 0;
    int i;

    if (u.hi == 0)
    {
        *q = TIFFRationalU128From(u.lo / v);
        *r = u.lo % v;
        return;
    }
    q->hi = 0;
    q->lo = 0;
    for (i = 127; i >= 0; i--)
    {
        const uint64_t bit = i >= 64 ? (u.hi >> (i - 64)) & 1 : (u.lo >> i) & 1;
        rem = (rem << 1) | bit; /* rem < v <= 2^63, so this cannot overflow */
        if (rem >= v)
        {
            rem -= v;
            if (i >= 64)
            {
                q->hi |= (uint64_t)1 << (i - 64);
            }
            else
            {
                q->lo |= (uint64_t)1 << i;
            }
        }
    }
    *r = rem;
}

/**
 * @brief Find the closest bounded rational to an exact non-negative value.
 * @ingroup libtiff_private_arithmetic
 *
 * Walks the continued fraction of the value with exact integer arithmetic.
 * When the next convergent would exceed a bound, the result is the better of
 * the last convergent and the largest admissible semiconvergent; equal
 * distances keep the convergent, which has the smaller denominator (or, at
 * the first level, the smaller numerator). Results are in lowest terms.
 *
 * @param[in] u Numerator of the value, or its denominator when inverted.
 * @param[in] v Denominator of the value, or its numerator when inverted;
 * 1 to 2^63.
 * @param[in] inverted Nonzero if the value is v/u, with v < u, so that its
 * first partial quotient is zero.
 * @param[in] pmax Largest admissible numerator; at least the value and at
 * least 1.
 * @param[in] qmax Largest admissible denominator; at least 1 and below
 * 2^32.
 * @param[out] p Non-NULL; receives the numerator.
 * @param[out] q Non-NULL; receives the denominator, at least 1.
 * @return 1 if p/q equals the value, 0 if it was rounded.
 */
static int TIFFRationalBestApprox(TIFFRationalU128 u, uint64_t v, int inverted,
                                  uint64_t pmax, uint64_t qmax, uint64_t *p,
                                  uint64_t *q)
{
    /* Convergents h/k: h1/k1 is the latest and h2/k2 the one before. */
    uint64_t h2 = inverted ? 1 : 0, h1 = inverted ? 0 : 1;
    uint64_t k2 = inverted ? 0 : 1, k1 = inverted ? 1 : 0;

    for (;;)
    {
        TIFFRationalU128 a;
        uint64_t r, tmax, tq;

        if (v == 0)
        {
            *p = h1;
            *q = k1;
            return 1;
        }
        TIFFRationalU128DivMod(u, v, &a, &r);

        /* Largest partial quotient t keeping t*h1+h2 <= pmax and
         * t*k1+k2 <= qmax. At least one of h1 and k1 is nonzero. */
        tmax = h1 > 0 ? (pmax - h2) / h1 : UINT64_MAX;
        if (k1 > 0)
        {
            tq = (qmax - k2) / k1;
            if (tq < tmax)
            {
                tmax = tq;
            }
        }

        if (a.hi == 0 && a.lo <= tmax)
        {
            const uint64_t h = a.lo * h1 + h2;
            const uint64_t k = a.lo * k1 + k2;
            h2 = h1;
            h1 = h;
            k2 = k1;
            k1 = k;
            u = TIFFRationalU128From(v);
            v = r;
            continue;
        }

        /* A bound is hit. The semiconvergent s = (t*h1+h2)/(t*k1+k2) is
         * closer than the convergent c = h1/k1 exactly when
         * k1*u < (2*t*k1 + k2)*v, where u/v is the complete quotient. */
        if (tmax >= 1)
        {
            const TIFFRationalU128 lhs = TIFFRationalU128Mul(u, k1);
            const TIFFRationalU128 rhs =
                TIFFRationalMul64(2 * tmax * k1 + k2, v);
            if (TIFFRationalU128Cmp(lhs, rhs) < 0)
            {
                *p = tmax * h1 + h2;
                *q = tmax * k1 + k2;
                return 0;
            }
        }
        *p = h1;
        *q = k1;
        return 0;
    }
}

/**
 * @brief Convert a positive finite double to the closest bounded rational.
 * @ingroup libtiff_private_arithmetic
 *
 * Decomposes the double exactly into an integer significand and a power of
 * two, checks the range exactly, and runs TIFFRationalBestApprox().
 *
 * @param[in] mag Positive finite value.
 * @param[in] pmax Largest admissible numerator.
 * @param[in] qmax Largest admissible denominator, below 2^32.
 * @param[out] p Non-NULL; receives the numerator on success.
 * @param[out] q Non-NULL; receives the denominator on success.
 * @return TIFF_RATIONAL_EXACT, TIFF_RATIONAL_ROUNDED, or TIFF_RATIONAL_RANGE
 * if mag exceeds pmax (p and q are then unchanged).
 */
static TIFFRationalStatus TIFFRationalFromMagnitude(double mag, uint64_t pmax,
                                                    uint64_t qmax, uint64_t *p,
                                                    uint64_t *q)
{
    int e;
    uint64_t m;
    int exact;

    /* mag = m * 2^e exactly, with m < 2^53. */
    m = (uint64_t)ldexp(frexp(mag, &e), TIFF_RATIONAL_DOUBLE_BITS);
    e -= TIFF_RATIONAL_DOUBLE_BITS;
    while ((m & 1) == 0 && e < 0)
    {
        m >>= 1;
        e++;
    }

    if (e >= 0)
    {
        /* An integer: m * 2^e <= pmax < 2^32 or out of range. */
        if (e > 32 || m > (pmax >> e))
        {
            return TIFF_RATIONAL_RANGE;
        }
        *p = m << e;
        *q = 1;
        return TIFF_RATIONAL_EXACT;
    }
    if (-e > 86)
    {
        /* mag < 2^53 * 2^-87 = 2^-34, nearer 0 than 1/qmax >= 2^-32. */
        *p = 0;
        *q = 1;
        return TIFF_RATIONAL_ROUNDED;
    }
    if (-e <= 63)
    {
        const uint64_t den = (uint64_t)1 << -e;
        if (TIFFRationalU128Cmp(TIFFRationalU128From(m),
                                TIFFRationalMul64(pmax, den)) > 0)
        {
            return TIFF_RATIONAL_RANGE;
        }
        exact = TIFFRationalBestApprox(TIFFRationalU128From(m), den, 0, pmax,
                                       qmax, p, q);
    }
    else
    {
        /* 2^-e does not fit in 64 bits: mag < 1 <= pmax, so its first
         * partial quotient is zero; search the reciprocal's expansion. */
        exact = TIFFRationalBestApprox(TIFFRationalU128Pow2(-e), m, 1, pmax,
                                       qmax, p, q);
    }
    if (*p == 0)
    {
        *q = 1;
    }
    return exact ? TIFF_RATIONAL_EXACT : TIFF_RATIONAL_ROUNDED;
}

TIFFRationalStatus TIFFRationalFromDouble(double value, TIFFRational *r)
{
    TIFFRationalStatus status;
    uint64_t p, q;

    if (r == NULL)
    {
        return TIFF_RATIONAL_INVALID_ARGUMENT;
    }
    if (isnan(value))
    {
        return TIFF_RATIONAL_UNDEFINED;
    }
    if (isinf(value) || value < 0.0)
    {
        return TIFF_RATIONAL_RANGE;
    }
    if (fpclassify(value) == FP_ZERO)
    {
        r->numerator = 0;
        r->denominator = 1;
        return TIFF_RATIONAL_EXACT;
    }
    status = TIFFRationalFromMagnitude(value, UINT32_MAX, UINT32_MAX, &p, &q);
    if (status != TIFF_RATIONAL_RANGE)
    {
        r->numerator = (uint32_t)p;
        r->denominator = (uint32_t)q;
    }
    return status;
}

TIFFRationalStatus TIFFSRationalFromDouble(double value, TIFFSRational *r)
{
    TIFFRationalStatus status;
    uint64_t p, q;
    int negative;

    if (r == NULL)
    {
        return TIFF_RATIONAL_INVALID_ARGUMENT;
    }
    if (isnan(value))
    {
        return TIFF_RATIONAL_UNDEFINED;
    }
    if (isinf(value))
    {
        return TIFF_RATIONAL_RANGE;
    }
    if (fpclassify(value) == FP_ZERO)
    {
        r->numerator = 0;
        r->denominator = 1;
        return TIFF_RATIONAL_EXACT;
    }
    negative = value < 0.0;
    /* A negative numerator can reach -2^31; a positive one only 2^31 - 1. */
    status = TIFFRationalFromMagnitude(negative ? -value : value,
                                       negative ? (uint64_t)INT32_MAX + 1
                                                : (uint64_t)INT32_MAX,
                                       (uint64_t)INT32_MAX, &p, &q);
    if (status != TIFF_RATIONAL_RANGE)
    {
        /* p <= 2^31, so the negation is exact in 64 bits and fits int32_t. */
        r->numerator = (int32_t)(negative ? -(int64_t)p : (int64_t)p);
        r->denominator = (int32_t)q;
    }
    return status;
}

/**
 * @brief Compute a greatest common divisor.
 * @ingroup libtiff_private_arithmetic
 *
 * @param[in] a First value.
 * @param[in] b Second value.
 * @return gcd(a, b); gcd(0, b) is b.
 */
static uint64_t TIFFRationalGCD(uint64_t a, uint64_t b)
{
    while (b != 0)
    {
        const uint64_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

/**
 * @brief Store a signed value given by sign and magnitudes, rounding if
 * needed.
 * @ingroup libtiff_private_arithmetic
 *
 * Produces the canonical form when it fits in TIFFSRational, and otherwise
 * the closest representable value from TIFFRationalBestApprox().
 *
 * @param[in] negative Nonzero if the value is negative.
 * @param[in] n Numerator magnitude, at most 2^32.
 * @param[in] d Denominator magnitude, 1 to 2^32.
 * @param[out] out Non-NULL; receives the result unless the status is
 * TIFF_RATIONAL_RANGE.
 * @return TIFF_RATIONAL_EXACT, TIFF_RATIONAL_ROUNDED, or TIFF_RATIONAL_RANGE
 * if the value is outside [-2^31, 2^31 - 1].
 */
static TIFFRationalStatus TIFFRationalStoreSigned(int negative, uint64_t n,
                                                  uint64_t d,
                                                  TIFFSRational *out)
{
    const uint64_t pmax =
        negative ? (uint64_t)INT32_MAX + 1 : (uint64_t)INT32_MAX;
    uint64_t g, p, q;
    TIFFRationalStatus status = TIFF_RATIONAL_EXACT;

    if (n == 0)
    {
        out->numerator = 0;
        out->denominator = 1;
        return TIFF_RATIONAL_EXACT;
    }
    /* pmax * d <= 2^31 * 2^32, which fits in 64 bits. */
    if (n > pmax * d)
    {
        return TIFF_RATIONAL_RANGE;
    }
    g = TIFFRationalGCD(n, d);
    p = n / g;
    q = d / g;
    if (p > pmax || q > (uint64_t)INT32_MAX)
    {
        if (!TIFFRationalBestApprox(TIFFRationalU128From(p), q, 0, pmax,
                                    (uint64_t)INT32_MAX, &p, &q))
        {
            status = TIFF_RATIONAL_ROUNDED;
        }
        if (p == 0)
        {
            q = 1;
        }
    }
    /* p <= 2^31, so the negation is exact in 64 bits and fits int32_t. */
    out->numerator = (int32_t)(negative ? -(int64_t)p : (int64_t)p);
    out->denominator = (int32_t)q;
    return status;
}

TIFFRationalStatus TIFFRationalReduce(TIFFRational r, TIFFRational *out)
{
    uint64_t g;

    if (out == NULL)
    {
        return TIFF_RATIONAL_INVALID_ARGUMENT;
    }
    if (r.denominator == 0)
    {
        return TIFF_RATIONAL_UNDEFINED;
    }
    g = TIFFRationalGCD(r.numerator, r.denominator);
    out->numerator = (uint32_t)(r.numerator / g);
    out->denominator = (uint32_t)(r.denominator / g);
    return TIFF_RATIONAL_EXACT;
}

TIFFRationalStatus TIFFSRationalReduce(TIFFSRational r, TIFFSRational *out)
{
    uint64_t n, d;
    int negative;

    if (out == NULL)
    {
        return TIFF_RATIONAL_INVALID_ARGUMENT;
    }
    negative = TIFFSRationalMagnitude(r, &n, &d);
    if (d == 0)
    {
        return TIFF_RATIONAL_UNDEFINED;
    }
    return TIFFRationalStoreSigned(negative, n, d, out);
}

TIFFRationalStatus TIFFRationalCompare(TIFFRational a, TIFFRational b,
                                       int *result)
{
    uint64_t lhs, rhs;

    if (result == NULL)
    {
        return TIFF_RATIONAL_INVALID_ARGUMENT;
    }
    if (a.denominator == 0 || b.denominator == 0)
    {
        return TIFF_RATIONAL_UNDEFINED;
    }
    /* Each product is below 2^64. */
    lhs = (uint64_t)a.numerator * b.denominator;
    rhs = (uint64_t)b.numerator * a.denominator;
    *result = (lhs > rhs) - (lhs < rhs);
    return TIFF_RATIONAL_EXACT;
}

TIFFRationalStatus TIFFSRationalCompare(TIFFSRational a, TIFFSRational b,
                                        int *result)
{
    int64_t an = a.numerator, ad = a.denominator;
    int64_t bn = b.numerator, bd = b.denominator;
    int64_t lhs, rhs;

    if (result == NULL)
    {
        return TIFF_RATIONAL_INVALID_ARGUMENT;
    }
    if (ad == 0 || bd == 0)
    {
        return TIFF_RATIONAL_UNDEFINED;
    }
    /* Make the denominators positive so that cross-multiplication preserves
     * the order; each product has magnitude at most 2^62. */
    if (ad < 0)
    {
        an = -an;
        ad = -ad;
    }
    if (bd < 0)
    {
        bn = -bn;
        bd = -bd;
    }
    lhs = an * bd;
    rhs = bn * ad;
    *result = (lhs > rhs) - (lhs < rhs);
    return TIFF_RATIONAL_EXACT;
}

TIFFRationalStatus TIFFRationalToSRational(TIFFRational r, TIFFSRational *out)
{
    if (out == NULL)
    {
        return TIFF_RATIONAL_INVALID_ARGUMENT;
    }
    if (r.denominator == 0)
    {
        return TIFF_RATIONAL_UNDEFINED;
    }
    return TIFFRationalStoreSigned(0, r.numerator, r.denominator, out);
}

TIFFRationalStatus TIFFSRationalToRational(TIFFSRational r, TIFFRational *out)
{
    uint64_t n, d, g;
    int negative;

    if (out == NULL)
    {
        return TIFF_RATIONAL_INVALID_ARGUMENT;
    }
    negative = TIFFSRationalMagnitude(r, &n, &d);
    if (d == 0)
    {
        return TIFF_RATIONAL_UNDEFINED;
    }
    if (negative)
    {
        return TIFF_RATIONAL_RANGE;
    }
    /* Both magnitudes are at most 2^31, so they fit in uint32_t. */
    g = TIFFRationalGCD(n, d);
    out->numerator = (uint32_t)(n / g);
    out->denominator = (uint32_t)(d / g);
    return TIFF_RATIONAL_EXACT;
}

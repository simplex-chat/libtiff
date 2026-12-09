TIFFRational
============

.. versionadded:: 4.8.0

Synopsis
--------

.. highlight:: c

::

    #include <tiffio.h>

.. c:struct:: TIFFRational

    .. c:member:: uint32_t numerator
    .. c:member:: uint32_t denominator

.. c:struct:: TIFFSRational

    .. c:member:: int32_t numerator
    .. c:member:: int32_t denominator

.. c:enum:: TIFFRationalStatus

    .. c:enumerator:: TIFF_RATIONAL_EXACT = 0
    .. c:enumerator:: TIFF_RATIONAL_ROUNDED = 1
    .. c:enumerator:: TIFF_RATIONAL_RANGE = 2
    .. c:enumerator:: TIFF_RATIONAL_UNDEFINED = 3
    .. c:enumerator:: TIFF_RATIONAL_INVALID_ARGUMENT = 4

.. c:function:: int TIFFRationalIsValid(TIFFRational r)

.. c:function:: int TIFFSRationalIsValid(TIFFSRational r)

.. c:function:: TIFFRationalStatus TIFFRationalToDouble(TIFFRational r, double *value)

.. c:function:: TIFFRationalStatus TIFFSRationalToDouble(TIFFSRational r, double *value)

.. c:function:: TIFFRationalStatus TIFFRationalToFloat(TIFFRational r, float *value)

.. c:function:: TIFFRationalStatus TIFFSRationalToFloat(TIFFSRational r, float *value)

.. c:function:: TIFFRationalStatus TIFFRationalFromDouble(double value, TIFFRational *r)

.. c:function:: TIFFRationalStatus TIFFSRationalFromDouble(double value, TIFFSRational *r)

.. c:function:: TIFFRationalStatus TIFFRationalReduce(TIFFRational r, TIFFRational *out)

.. c:function:: TIFFRationalStatus TIFFSRationalReduce(TIFFSRational r, TIFFSRational *out)

.. c:function:: TIFFRationalStatus TIFFRationalCompare(TIFFRational a, TIFFRational b, int *result)

.. c:function:: TIFFRationalStatus TIFFSRationalCompare(TIFFSRational a, TIFFSRational b, int *result)

.. c:function:: TIFFRationalStatus TIFFRationalToSRational(TIFFRational r, TIFFSRational *out)

.. c:function:: TIFFRationalStatus TIFFSRationalToRational(TIFFSRational r, TIFFRational *out)

Description
-----------

TIFF stores fractional tag values as ``RATIONAL`` (type 5), an unsigned
32-bit numerator and denominator, and ``SRATIONAL`` (type 10), a signed
32-bit numerator and denominator. :c:struct:`TIFFRational` and
:c:struct:`TIFFSRational` hold these values exactly, as stored in the file.
Every bit pattern is a legal value of the types, including a zero or (for
:c:struct:`TIFFSRational`) negative denominator. No function changes a value
unless its description says so.

The functions on this page give values their meaning. They take no
:c:type:`TIFF` handle, keep no state, report nothing through the error
handlers, and are safe to call from any thread. They compute in integers, so
their results are the same on every platform, whatever the host's
floating-point evaluation precision or contraction settings.

These types and functions are not used by :c:func:`TIFFGetField` or
:c:func:`TIFFSetField`, which continue to convert rational tags to and from
``float`` or ``double`` as before.

Status values
~~~~~~~~~~~~~

Every function except the ``IsValid`` functions returns a
:c:enum:`TIFFRationalStatus`:

:c:enumerator:`TIFF_RATIONAL_EXACT`
    The output was written and equals the input value exactly.

:c:enumerator:`TIFF_RATIONAL_ROUNDED`
    The output was written and is the nearest representable value.

:c:enumerator:`TIFF_RATIONAL_RANGE`
    The value is outside the range of the target type. Nothing was written.

:c:enumerator:`TIFF_RATIONAL_UNDEFINED`
    The value is undefined: a zero denominator, or a NaN input. Nothing was
    written.

:c:enumerator:`TIFF_RATIONAL_INVALID_ARGUMENT`
    The output pointer was ``NULL``. Nothing was written.

The output is written only for :c:enumerator:`TIFF_RATIONAL_EXACT` and
:c:enumerator:`TIFF_RATIONAL_ROUNDED`; otherwise it is left unchanged. When
more than one outcome applies, :c:enumerator:`TIFF_RATIONAL_INVALID_ARGUMENT`
is reported first, then :c:enumerator:`TIFF_RATIONAL_UNDEFINED`, then
:c:enumerator:`TIFF_RATIONAL_RANGE`. The numeric values of the enumerators
are fixed.

Canonical form
~~~~~~~~~~~~~~

Every rational that a function produces is in canonical form: reduced to
lowest terms, with a positive denominator, the sign (for
:c:struct:`TIFFSRational`) on the numerator, and zero written as ``0/1``.

Validity
~~~~~~~~

:c:func:`TIFFRationalIsValid` and :c:func:`TIFFSRationalIsValid` return 1 if
the denominator is nonzero, and 0 otherwise. A negative
:c:struct:`TIFFSRational` denominator is valid.

Conversion to floating point
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

:c:func:`TIFFRationalToDouble`, :c:func:`TIFFSRationalToDouble`,
:c:func:`TIFFRationalToFloat` and :c:func:`TIFFSRationalToFloat` store the
exact quotient, correctly rounded to the target format (round to nearest,
ties to even). The status is :c:enumerator:`TIFF_RATIONAL_EXACT` if the
quotient is representable exactly, and :c:enumerator:`TIFF_RATIONAL_ROUNDED`
otherwise. Overflow and underflow cannot occur. Zero converts to ``+0.0``
whatever the signs of the components.

Conversion from floating point
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

:c:func:`TIFFRationalFromDouble` and :c:func:`TIFFSRationalFromDouble` store
the closest rational whose components fit the target type, found by an exact
continued-fraction search. If two candidates are equally close, the one with
the smaller denominator is chosen, then the one with the smaller numerator
magnitude; :c:func:`TIFFSRationalReduce` and :c:func:`TIFFRationalToSRational`
break ties in the same way. The status is :c:enumerator:`TIFF_RATIONAL_EXACT` if the result
equals the input exactly, which is always so when the input is exactly
representable (for example an integer in range, or 0.5), and
:c:enumerator:`TIFF_RATIONAL_ROUNDED` otherwise.

The target ranges are [0, 4294967295] for :c:struct:`TIFFRational` and
[-2147483648, 2147483647] for :c:struct:`TIFFSRational`. A finite value
outside the range, however slightly, gives
:c:enumerator:`TIFF_RATIONAL_RANGE`; values are not clamped. A value nearer
to zero than to the smallest positive representable value gives ``0/1`` with
:c:enumerator:`TIFF_RATIONAL_ROUNDED`.

A ``float`` converts to ``double`` exactly, so these functions serve both.

Reduction
~~~~~~~~~

:c:func:`TIFFRationalReduce` and :c:func:`TIFFSRationalReduce` store the
canonical form of the value. For :c:struct:`TIFFRational` this always
succeeds exactly.

For :c:struct:`TIFFSRational`, the canonical form needs a component of
2\ :sup:`31` for a few values involving ``INT32_MIN``: ``INT32_MIN/d`` for
odd negative ``d``, and ``x/INT32_MIN`` for odd ``x``. ``INT32_MIN/-1``, whose
value 2\ :sup:`31` is out of range, gives :c:enumerator:`TIFF_RATIONAL_RANGE`.
The others are rounded to the closest representable value, with
:c:enumerator:`TIFF_RATIONAL_ROUNDED`.

Comparison
~~~~~~~~~~

:c:func:`TIFFRationalCompare` and :c:func:`TIFFSRationalCompare` compare two
values exactly, by cross-multiplication, and store -1, 0 or 1 in ``*result``
as the first value is less than, equal to or greater than the second. Values
are compared, not representations: ``1/2`` equals ``2/4``, and ``-1/2``
equals ``1/-2``.

Signed and unsigned conversion
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

:c:func:`TIFFRationalToSRational` stores the canonical form if it fits.
A value above 2147483647 gives :c:enumerator:`TIFF_RATIONAL_RANGE`. A value
in range whose reduced numerator or denominator is above 2147483647, such as
``1/3000000000`` or ``3000000001/2``, is rounded to the closest representable
value. Ties go to the smaller denominator, then the smaller numerator:
``1/4294967294`` is as close to ``0/1`` as to ``1/2147483647`` and gives
``0/1``, and ``3000000001/2`` gives ``1500000000/1``.

:c:func:`TIFFSRationalToRational` stores the canonical form of a
non-negative value, which always fits, and gives
:c:enumerator:`TIFF_RATIONAL_RANGE` for a negative value.

Edge cases
~~~~~~~~~~

.. list-table::
    :header-rows: 1
    :widths: auto

    * - Function
      - Input
      - Result
    * - Any returning a status
      - zero denominator
      - :c:enumerator:`TIFF_RATIONAL_UNDEFINED`
    * - Any returning a status
      - ``NULL`` output
      - :c:enumerator:`TIFF_RATIONAL_INVALID_ARGUMENT`
    * - ``ToDouble``, ``ToFloat``
      - ``0/-5``
      - ``+0.0``, exact
    * - :c:func:`TIFFSRationalToDouble`
      - ``INT32_MIN/-1``
      - ``2147483648.0``, exact
    * - :c:func:`TIFFRationalToFloat`
      - ``4294967295/1``
      - ``4294967296.0f``, rounded
    * - ``FromDouble``
      - NaN
      - :c:enumerator:`TIFF_RATIONAL_UNDEFINED`
    * - ``FromDouble``
      - ±infinity
      - :c:enumerator:`TIFF_RATIONAL_RANGE`
    * - ``FromDouble``
      - ``-0.0``
      - ``0/1``, exact
    * - :c:func:`TIFFRationalFromDouble`
      - any negative value, ``4294967295.25``
      - :c:enumerator:`TIFF_RATIONAL_RANGE`
    * - :c:func:`TIFFRationalFromDouble`
      - 2\ :sup:`-33`
      - ``0/1``, rounded
    * - :c:func:`TIFFRationalFromDouble`
      - ``4294967294.5``
      - ``4294967294/1``, rounded (tie)
    * - :c:func:`TIFFRationalFromDouble`
      - ``2147483647.75``
      - ``2147483648/1``, rounded (tie with ``4294967295/2``)
    * - :c:func:`TIFFSRationalFromDouble`
      - ``-2147483648.0``
      - ``-2147483648/1``, exact
    * - :c:func:`TIFFSRationalFromDouble`
      - ``2147483648.0``
      - :c:enumerator:`TIFF_RATIONAL_RANGE`
    * - :c:func:`TIFFSRationalReduce`
      - ``INT32_MIN/-1``
      - :c:enumerator:`TIFF_RATIONAL_RANGE`
    * - :c:func:`TIFFSRationalReduce`
      - ``INT32_MIN/-3``
      - ``1431655765/2``, rounded
    * - :c:func:`TIFFSRationalReduce`
      - ``1/INT32_MIN``
      - ``-1/2147483647``, rounded
    * - :c:func:`TIFFSRationalReduce`
      - ``INT32_MIN/INT32_MIN``
      - ``1/1``, exact
    * - :c:func:`TIFFRationalToSRational`
      - ``1/4294967294``
      - ``0/1``, rounded (tie with ``1/2147483647``)
    * - :c:func:`TIFFSRationalToRational`
      - ``INT32_MIN/-1``
      - ``2147483648/1``, exact

Notes
-----

The status values are specific to these functions. They may be aligned with
a library-wide error-code scheme in a future release.

The older ``TIFFRational_t`` type, with fields ``uNum`` and ``uDenom``, is
deprecated in favour of :c:struct:`TIFFRational`, which has the same layout.
It is not defined when ``TIFF_DISABLE_DEPRECATED`` is defined.

Diagnostics
-----------

None. Every outcome is reported through the return value.

See also
--------

:doc:`libtiff` (3tiff),
:doc:`TIFFGetField` (3tiff),
:doc:`TIFFSetField` (3tiff)

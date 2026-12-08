tiffcmp
=======

.. program:: tiffcmp

Synopsis
--------

**tiffcmp** [ *options* ] *file1.tif* *file2.tif*

Description
-----------

:program:`tiffcmp` compares the tags and data in two files created according
to the Tagged Image File Format, Revision 6.0.
The schemes used for compressing data in each file
are immaterial when data are compared\-data are compared on
a scanline-by-scanline basis after decompression.
Most directory tags are checked; notable exceptions are:
``GrayResponseCurve``, ``ColorResponseCurve``, and ``ColorMap`` tags.
Data will not be compared if any of the ``BitsPerSample``,
``SamplesPerPixel``, or ``ImageWidth`` values are not equal.
By default, :program:`tiffcmp` will terminate if it encounters any difference.

Options
-------

.. option:: -l

  List each byte of image data that differs between the files.

.. option:: -z number

  List specified number of image data bytes that differs between the files.

.. option:: -t

  List every difference in the directory tags, not only the first, and
  compare the image data even when tags differ.  Without this option,
  :program:`tiffcmp` stops comparing a directory at its first differing
  tag.

Exit status
-----------

0
  No differences were found.

1
  Differences were found, in the directory tags or in the image data.
  This holds with :option:`-l`, :option:`-z` and :option:`-t` too.

2
  An error occurred: a file could not be opened, or the files could not be
  compared, for example because their bit depth or sample format is not
  supported.

Bugs
----

Tags that are not recognized by the library are not
compared; they may also generate spurious diagnostics.

The image data of tiled files is not compared, since the :c:func:`TIFFReadScanline`
function is used.  An error will be reported for tiled files.

The pixel and/or sample number reported in differences may be off
in some exotic cases. 

See also
--------

:doc:`pal2rgb` (1),
:doc:`tiffinfo` (1),
:doc:`tiffcp` (1),
:doc:`tiffmedian` (1),
:doc:`/functions/libtiff` (3tiff)

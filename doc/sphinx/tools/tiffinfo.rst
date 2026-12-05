tiffinfo
========

.. program:: tiffinfo

Synopsis
--------

**tiffinfo** [ *options* ] *input.tif* …

Description
-----------

:program:`tiffinfo` displays information about files created according
to the Tag Image File Format, Revision 6.0. By default, the contents of
each TIFF directory in each file are displayed, with the value of each
tag shown symbolically (where sensible).

Options
-------

.. option:: -c

  Display the colormap and color/gray response curves, if present.

.. option:: -D

  In addition to displaying the directory tags,
  read and decompress all the data in each image (but not display it).

.. option:: -d

  In addition to displaying the directory tags,
  print each byte of decompressed data in hexadecimal.

.. option:: -f order

  Override the fill order of the input data: *order* is ``lsb2msb`` for
  least-significant bit first, or ``msb2lsb`` for most-significant bit
  first. With :option:`-r`, the raw data are bit-reversed for display if
  *order* differs from the file's ``FillOrder`` tag.

.. option:: -h

  Display a usage summary and exit.

.. option:: -i

  Ignore read errors: continue reading the remaining strips or tiles
  after an error, instead of stopping at the first error.
  The exit status is still 1 if any read failed.

.. option:: -j

  Display any JPEG-related tags that are present.

.. option:: -M size

  Set the memory allocation limit in MiB.
  A strip or tile buffer larger than the limit is not allocated;
  the data read is skipped with an error.
  ``0`` disables the limit. The default is 256 MiB.

.. option:: -o offset

  Set the initial TIFF directory according to the specified file offset.
  The file offset may be specified using the usual C-style syntax;
  i.e. a leading ``0x`` for hexadecimal and a leading ``0`` for octal.
  It is an error if no directory can be read at that offset.

.. option:: -r

  With :option:`-D` or :option:`-d`, read the raw (still compressed) data
  of each strip or tile instead of decoding it.

.. option:: -s

  Display the offsets and byte counts for each data strip in a directory.

.. option:: -w

  With :option:`-d` and :option:`-r`, display the raw data as 16-bit
  words instead of bytes.

.. option:: -z

  Enable strip chopping when reading image data.

.. option:: -#

  Display only TIFF directory *#*, where the first directory is ``0``
  (for example, ``-2`` for the third directory).
  It is an error if the directory does not exist.

.. option:: -W

  Warn about unknown tags.

Exit status
-----------

:program:`tiffinfo` exits with one of the following values:

0:

  Success

1:

  An error occurred: an invalid option, a file that could not be opened
  or read, a selected directory that does not exist, or a data read
  that failed or was refused by the :option:`-M` limit.

See also
--------

:doc:`pal2rgb`,
:doc:`tiffcp`,
:doc:`tiffcmp`,
:doc:`tiffmedian`,
:doc:`/functions/libtiff`

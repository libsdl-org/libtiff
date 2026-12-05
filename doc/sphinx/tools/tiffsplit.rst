tiffsplit
=========

.. program:: tiffsplit

Synopsis
--------

**tiffsplit** [ *options* ] *src.tif* [ *prefix* ]

Description
-----------

:program:`tiffsplit` takes a multi-directory (page) TIFF
file and creates one or more single-directory (page) TIFF
files from it.
The output files are given names created by concatenating
a prefix, a seven-digit decimal counter starting at ``0000001``,
and the suffix :file:`.tif`
(e.g. :file:`x0000001.tif`, :file:`x0000002.tif`, …).
The name of each output file is printed on the standard output
as it is created.
If a prefix is not specified on the command line, the default prefix of
:file:`x` is used.
At most 9999999 files can be created with a given prefix;
with the default prefix, the prefix then advances to :file:`y`
and then :file:`z`.

Options
-------

.. option:: -h

  Display a usage summary and exit.

.. option:: -M size

  Set the memory allocation limit in MiB.
  ``0`` disables the limit. The default is 256 MiB.

Exit status
-----------

:program:`tiffsplit` exits with one of the following values:

0:

  Success

1:

  An error occurred: an invalid option, or a failure reading the input
  or writing results.

Bugs
----

Only a select set of "known tags" are copied when splitting.

See also
--------

:doc:`tiffcp` (1),
:doc:`tiffinfo` (1),
:doc:`/functions/libtiff` (3tiff),

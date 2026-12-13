Changes since TIFF v4.7.2 (unreleased)
======================================

.. table:: References
    :widths: auto

    ======================  ==========================================
    Current Version         unreleased (master)
    Previous Version        :doc:`v4.7.2 <v4.7.2>`
    Primary Download Site   `<https://download.osgeo.org/libtiff/>`_
    Home HTTP Site #1       `<https://libtiff.gitlab.io/libtiff/>`_
    Home HTTP Site #2       `<http://www.simplesystems.org/libtiff/>`_
    ======================  ==========================================

This document provides a summary of significant changes made to the
software between the *previous* and *current* versions (see
above). A fully-detailed change summary is provided by the :file:`ChangeLog` file
included in the release package and by the Git commit history.

Major changes
-------------

None

Software configuration changes
------------------------------

* cmake: Make version 3.20 the minimum version required

* autogen.sh: optionally obtain config.guess and config.sub from an adjacent
  gnulib checkout (:issue:`896`)

* Add a scan-build target to run clang's scan-build with options (:issue:`881`)

* Add the CMake option tiff-counted-by and the configure option
  --enable-counted-by (both off by default), which annotate the raw data buffer
  with the counted_by_or_null attribute for compilers that support it, so that
  -fsanitize=bounds can check accesses to it

* configure.ac: build the 12-bit JPEG tests when a separate 12-bit libjpeg is
  used (--enable-jpeg12), as CMake already did

* Add an option to build with run-time hardening flags, with GCC and Clang:
  stack protection, initialised automatic variables, strict flexible array
  members, control-flow protection, _FORTIFY_SOURCE=3 in optimised builds, C++
  standard library assertions, and read-only relocations.  Each is used only
  if the compiler accepts it.  Enable with the CMake option hardening=ON or the
  configure option --enable-hardening; choose how automatic variables are
  initialised with hardening-auto-var-init or --with-hardening-auto-var-init.
  The option is off by default; the CI builds use it (:issue:`1095`)

* configure.ac: add the options --enable-extra-warnings,
  --enable-broken-warnings, --enable-fatal-warnings and
  --enable-cxx-compat-warnings, which use the same compiler warning flags as
  the CMake options extra-warnings, broken-warnings, fatal-warnings and
  cxx-compat-warnings.  As with CMake, each flag is checked and used only if
  the compiler supports it.  The default warnings are now the same as CMake's
  (-Wall and others, but no longer -W).  configure no longer adds warning
  flags for compilers other than GCC and Clang (the Solaris, Digital Unix,
  AIX, IRIX, HP-UX and Cray compilers), as CMake does not

* cmake: check for fseeko(), as configure does, so that large files use
  fseeko() and ftello() rather than fseek() and ftell() (tiff2pdf output
  was limited to 2 GiB where long is 32 bits)

* cmake: give the macOS libraries the same compatibility and current
  versions as the libtool build (10 and 10.0), so that a program linked
  against a library built with either build system can load one built with
  the other

* cmake: install ChangeLog, LICENSE.md, README.md, RELEASE-DATE, TODO and
  VERSION, and the prebuilt manual pages of a release built without Sphinx,
  as configure does

* The tiff_faxtable (CMake) and faxtable (Autotools) targets now
  regenerate libtiff/tif_fax3sm.c in the source tree

* configure: --disable-tests also disables the unit and system tests, as
  with CMake

* configure: the unit tests need a C++ compiler, but no longer need the C++
  stream API (--enable-cxx), as with CMake; --enable-cxx is enabled by
  default only if a C++ compiler works

* Support a static libLerc: configure links the C++ runtime library it
  needs, and both build systems define LERC_STATIC for it (configure
  defined it whenever static libraries were built, and CMake only for a
  static libtiff)

Library changes
---------------

New/improved functionalities:

* Add the TIFFRational and TIFFSRational types, and functions to validate,
  convert, reduce and compare exact rational values, with every edge case
  reported by a TIFFRationalStatus value (:issue:`1112`).  TIFFRational_t is
  deprecated in favour of TIFFRational

* ZSTD: implement the maximum compression ratio callback used by
  TIFFGetMaxCompressionRatio()

* JBIG: decode TIFF-FX Compression=9 (ITU-T T.85, Profile J) and
  Compression=10 (ITU-T T.43 colour JBIG, Profile L) with JBIG-KIT.  T.43
  one-bit RGB, CMY and CMYK, palette, grey and L*a*b* images are supported,
  with equal bits per component.  Encoding is not supported (:issue:`1068`)

* JBIG: decode images with more than one strip, each strip holding a
  complete BIE

* JPEG: read and write images with 16 bits per sample as lossless JPEG (ITU-T
  T.81 process 14), as used by DNG, when built with libjpeg-turbo 3.0 or later.
  Reading streams with 13 to 15 bits of precision needs libjpeg-turbo 3.1 or
  later.  Lossless JPEG has no colour conversion or subsampling (:issue:`635`)

* TIFFFieldWithTag(), TIFFFieldWithName(): only warn about unknown tags when
  enabled with TIFFOpenOptionsSetWarnAboutUnknownTags() (:issue:`863`)

* Diagnostics: library errors and warnings now always pass the reporting
  function's name as the module and, where a file is involved, start the
  message with the file name. About 95 diagnostics previously passed the
  file name as the module, and a few passed a wrong or stale function name.
  Applications that match diagnostic text may need updating (:issue:`71`)

API/ABI breaks:

* None

Bug fixes:

* TIFFReadFromUserBuffer(): return 0 when the decoder fails, including CCITT fax
  decode failures that were previously reported as success

* TIFFReadFromUserBuffer(): reject invalid input sizes (:issue:`932`)

* TIFFReadFromUserBuffer(): invalidate the temporary input state when it returns

* TIFFReadEncodedTile(): return -1 when the tile decoder reports a failure, as
  the strip functions do. tiffcp now exits with status 1 on a malformed tiled
  fax image

* TIFFReadScanline(): do not run the post-decode step when the decoder fails

* tif_read, tif_write: refuse negative sizes in strip and tile I/O

* TIFFReadBufferSetup(): report a failure instead of asserting (:issue:`868`)

* TIFFReadBufferSetup(): reset the decode position, avoiding a use-after-free
  when it is called between two TIFFReadScanline() calls on the same strip

* TIFFCheckRead(): flush a pending scanline write before reading (:issue:`937`)

* TIFFReadBufferSetup(), TIFFReadFromUserBuffer(): flush a pending scanline
  write before replacing the raw data buffer, avoiding a use-after-free with LZW
  and a lost row on an update-mode handle (:issue:`988`)

* TIFFReadEncodedStrip(), TIFFReadEncodedTile(): zero the caller's buffer when
  an uncompressed strip or tile is read short on a handle that is not
  memory-mapped, as is done for mapped handles (:issue:`990`)

* TIFFFillStrip(), TIFFFillTile(): do not fail with "Data buffer too small" when
  a strip or tile read from the file mapping is followed by a larger one that
  must be copied, for example because of FillOrder=LSB2MSB (:issue:`984`)

* NeXT: zero the failed row and the rows after it when decoding fails, instead
  of leaving the white pre-fill and partly decoded pixels (:issue:`1021`)

* TIFFReadRawTile1(): fix signed integer overflow in the mmap bounds check

* tif_read, tif_write: harden the strip row calculation against overflow

* TIFFStartTile(): reject a TileLength of zero

* TIFFWriteTile(), TIFFReadTile(): fail when the tile index computed by
  TIFFComputeTile() overflows

* tif_write: bound test the caller-supplied strip index (:issue:`903`)

* TIFFWriteCheck(): check the return value of TIFFForceStrileArrayWriting()
  (:issue:`884`)

* TIFFWriteBufferSetup(): refuse raw data buffer sizes of zero or less, and LZW:
  refuse raw data buffers smaller than five bytes

* PackBits: refuse encoding into a raw data buffer that is too small

* SGILog: do not overrun a small raw data buffer in the encoders

* TIFFLinkDirectory(), TIFFWriteCustomDirectory(): fail if seeking to the end of
  the file fails (:issue:`944`)

* TIFFCheckpointDirectory(), TIFFAppendToStrip(): fail if seeking to the end of
  the file fails, without storing a bad strip offset (:issue:`1001`)

* TIFFCheckpointDirectory(): a strip or tile partly written before the
  checkpoint is moved to the end of the file when continued, instead of
  overlapping the checkpointed directory (:issue:`979`)

* TIFFAppendToStrip(): reject moving a strip or tile whose byte count runs past
  the end of the file, which with an "r+" file made the file grow without end
  (:issue:`1055`)

* _TIFFRewriteField(): stop the search at the end of the directory, instead of
  patching bytes after it when the tag is absent (:issue:`970`)

* TIFFWriteCustomDirectory(): report a directory with no fields as such,
  instead of as out of memory (:issue:`1003`)

* tif_win32: return -1 from the seek procedure on failure, so that seek failures
  are detected on Windows

* TIFFRewriteDirectorySec(): detect IFD loops (:issue:`943`)

* TIFFWriteDirectorySec(): skip codec tags that cannot be fetched after a change
  of compression scheme, instead of writing uninitialized values

* tif_dirwrite: replace assert() with runtime checks in the Short, Sshort and
  Rational array writers and for unknown custom field types

* tif_dirwrite: use the checked allocation helpers for array allocations

* tif_dirwrite: defensive hardening against a double free of the directory
  memory (:issue:`877`)

* tif_dirread: use overflow-checked allocations for directory entry arrays

* Check the strile index before a lazy offset/bytecount fetch (:issue:`858`)

* TIFFCreateCustomDirectory(): check for a valid TIFFFieldArray (:issue:`916`)

* _TIFFMergeFields(): preserve the existing fields when reallocation fails

* _TIFFmallocExt(), _TIFFreallocExt(): reject sizes of zero or less, which caused
  an out-of-bounds access when the cumulated memory limit is enabled

* tif_dir: fix use-after-free in setByteArray() and when replacing a custom tag
  value

* _TIFFVSetField(): drop a custom tag value that could not be allocated, or that
  was rejected, instead of leaving an entry with no value (:issue:`938`)

* TIFFPrintDirectory(): skip a tag when its value buffer cannot be allocated
  (:issue:`936`)

* tif_dir: setting BitsPerSample now keeps ColorMap and TransferFunction
  consistent with it: a ColorMap is kept while the new value fits its
  allocated capacity, so narrowing and then widening it again restores the
  original entries, and it is cancelled beyond that capacity; an explicitly
  set TransferFunction is cancelled on any BitsPerSample change
  (:issue:`901`)

* TIFFSetField(TIFFTAG_TRANSFERFUNCTION): report a missing curve and keep the
  previous value

* PixarLog, SGILog: do not write a ColorMap, TransferFunction,
  SMinSampleValue or SMaxSampleValue that no longer matches the
  BitsPerSample, SampleFormat or SamplesPerPixel the codec forces when the
  directory is written. In particular, files written with SGILog LogL FLOAT
  data no longer keep SMinSampleValue and SMaxSampleValue

* SGILog: check the result of the tag changes made when setting
  TIFFTAG_SGILOGDATAFMT

* SGILog: **this changes the data written in two cases.** SGILog24 encoding
  of SGILOGDATAFMT_16BIT data now uses the documented luminance offset 13314
  instead of 3314, and clamps low values instead of wrapping them; files
  written before this fix stored wrong luminance (:issue:`1022`,
  :issue:`1017`). Writing SGILog data to a file of the opposite byte order no
  longer byte-swaps the caller's buffer and stores the swapped values
  (:issue:`1016`). SGILog24 16-bit decoding no longer lets a chroma bit change
  the low bit of the luminance. A rejected TIFFTAG_SGILOGDATAFMT or
  TIFFTAG_SGILOGENCODE value no longer replaces the previous one
  (:issue:`991`)

* TIFFReadDirectory(): reset TIFF_POSTENCODE when changing directory

* _TIFFSetDefaultCompressionState(): reset TIFF_UPSAMPLED, which made strip and
  scanline sizes of subsequent subsampled YCbCr directories too large

* WebP, ZSTD, Deflate, LZMA, LERC: report an error instead of asserting on
  encode with a decode state

* Decoders: clear the part of the caller buffer that is not decoded (CCITT fax,
  uncompressed, SGILog)

* tif_getimage: fix heap out-of-bounds reads in gtStripContig() and
  gtTileContig() for subsampled YCbCr images

* tif_getimage: fix heap overread and shifted output for sub-byte
  BitsPerSample with a column offset

* tif_getimage: reject images where fromskew overflows int32_t

* tif_getimage: scale fromskew by SamplesPerPixel in the 8-bit grey and palette
  put routines

* TIFFReadRGBAImage(): align the handling of the requested orientation with the
  documentation (:issue:`791`)

* tif_fax3: fix incorrect success return on InitCCITTFax3() failure

* tif_fax3: report one error, not two, for a row-size overflow in
  Fax3SetupState()

* tif_jpeg: check the JPEGInitializeLibJPEG() return value

* tif_jpeg: fix integer overflow in the JPEGDecode() value count computation
  (:issue:`891`)

* tif_jpeg: make 12-bit sample transitions explicit (:issue:`866`)

* JPEGPostEncode(): pad 12-bit downsampled data with whole rows, instead of
  compressing uninitialized memory

* JPEG: read JPEG data stored bit-reversed with FillOrder=2, as RFC 2301
  (TIFF-FX) allows, instead of failing with "Not a JPEG file: starts with
  0xff 0x1b".  The bit order is taken from the data, since libtiff and
  other writers tag JPEG data in normal bit order with FillOrder=2; the JPEG
  encoder still never reverses bits

* JPEG: read ITU L*a*b* (PhotometricInterpretation 10) images whose a* and b*
  components are subsampled, as allowed by RFC 2301 (TIFF-FX), instead of
  failing with "Improper JPEG sampling factors"; the data is returned
  up-sampled to full resolution.  Such images are written when
  YCbCrSubsampling (TIFF-FX's ChromaSubSampling) is set explicitly
  (:issue:`39`)

* JBIG: take the bit order of the data from the BIE header, so that files
  following the FillOrder definition decode, as well as files written by
  earlier libtiff releases, whose JBIG data has the opposite bit order to
  their FillOrder (:issue:`894`).  The encoder is unchanged

* tif_jbig: validate the source extent before encoding (:issue:`866`)

* tif_predict: avoid aligned access to caller buffers (:issue:`866`)

* PixarLog, SGILog: avoid typed access to caller buffers (:issue:`866`)

* tif_predict: check the predictor return value in PredictorEncodeTile()

* tif_lerc: fix integer overflow in the estimated compressed size calculation

* tif_lzw: add missing read error handling in LZWDecodeCompat()

* tif_luv: replace an assert() on the row alignment with runtime checks

* tif_ojpeg: replace an assert() on the byte count with a runtime check

* OJPEG, PixarLog: fix reachable integer overflows

* PixarLog: decode tiled images using the tile dimensions

* PixarLog: check the PixarLogMakeTables() return value

* PixarLogEncode(): do not read past the input of a partial row

* PixarLog: fix images written into files of the opposite byte order to the
  host, which were silently corrupted (:issue:`1014`)

* PixarLog: decode three-sample (RGB) images read with
  PIXARLOGDATAFMT_8BITABGR, which failed for every output buffer size
  (:issue:`1015`)

* PixarLog: allow writing after reading, and reading after writing, on the
  same handle, and stop leaking the zlib decoder state on handles not opened
  read-only (:issue:`987`)

* WebP: refuse PlanarConfig=Separate when encoding, and check the setup result in
  TWebPPreEncode()

* TWebPPostEncode(): do not compress uninitialized memory

* WebP: report errors with the names of the functions that raised them

* tif_zip: fall back to zlib on LIBDEFLATE_INSUFFICIENT_SPACE instead of returning
  undefined data (:issue:`930`)

* ThunderScan, NeXT: honour the caller buffer contract

* tif_stream: avoid casting failed C++ stream positions to unsigned values
  (:issue:`865`)

* TIFFStreamOpen(std::istream): clear the end-of-file and fail state after a
  short read, so that the handle remains usable (:issue:`1000`)

* TIFFStreamOpen(): the seek and size procedures now report positions and sizes
  relative to the initial stream position, so that a TIFF can be written to an
  output stream after other data (:issue:`1032`)

* Harden public raw multiplication overflow cases (:issue:`874`)

* tif_extension: check allocation failures (:issue:`872`)

* TIFFRGBAImage: use TIFFVStripSize() for packed subsampled YCbCr strips, so a
  strip whose scanline size rounds down no longer under-reads the last
  sampling rows (:issue:`945`)

* TIFFRGBAImage: reject a start column that falls inside a YCbCr sampling
  block instead of silently returning pixels shifted to the block boundary

* _TIFFReadEncodedTileAndAllocBuffer(): check the tile's byte count rather
  than the raw buffer size in uncompressed mode, which wrongly rejected valid
  tiles

* TIFFWriteDirectory(): report the rejected count and the maximum allowed
  when a custom tag count overflows the directory entry size

* CCITT fax: zero the unused padding bits in the final byte of each decoded
  row when the width is not divisible by eight, instead of leaving them
  dependent on the caller buffer

* SGILog, PixarLog: report buffer size multiplication overflows through the
  TIFF handle's error handler instead of the global one, and stop after the
  first failure

* LERC: harden the segment size computations with checked multiplication

* Parse the LIBTIFF_STRILE_ARRAY_MAX_RESIZE_COUNT and
  LIBTIFF_JPEGMAXALLOWEDSCANNUMBER environment variables strictly, rejecting
  malformed and negative values

* TIFFWriteScanline(): return -1, as documented, when the codec fails to encode
  the row or to write buffered data, instead of 0. Callers that test for a
  negative result, as the manual and most tools do, now see these errors;
  callers that tested for 0 must test for a negative result instead. pal2rgb
  now detects write errors reported as -1 (:issue:`1004`)

* TIFFWriteEncodedStrip(), TIFFWriteEncodedTile(), TIFFWriteTile(): return -1
  when the compression scheme has no encoder (an unknown or unconfigured scheme)
  instead of the input byte count with nothing stored (:issue:`974`)

* TIFFPrintDirectory(): print the SamplesPerPixel count in decimal rather than
  in hexadecimal without a base marker (:issue:`1033`)

* Custom and unknown tags of type IFD: print, write and set the 64-bit values
  they are stored as.  TIFFPrintDirectory() printed wrong values, rewriting the
  directory corrupted the tag, and TIFFSetField() read past a 32-bit argument
  for a scalar tag registered with TIFFMergeFieldInfo(), whose setter and
  getter now take uint64_t like IFD8 tags (:issue:`995`)

* TIFFSetField(): changing the compression scheme discards the field bits of
  the previous codec's tags, so TIFFWriteDirectory() no longer writes tags that
  were never set for the new codec (Group3Options in Fax4 files, BadFaxLines in
  Fax3 files) or reports "not supported by codec" errors; TIFFGetField() reports
  a codec tag of another compression scheme as not set (:issue:`992`)

* TIFFFillTile(): report a read error when a memory-mapped tile runs past the
  end of the file, as TIFFFillStrip() does for strips, instead of failing
  silently; both now report 0 bytes rather than a wrapped count when the data
  offset is past the end of the file (:issue:`1049`)

* TIFFReadDirectory(): apply the RGB fallback for a 3-sample 8-bit Palette
  image without a ColorMap before checking ExtraSamples, so that the image is
  readable as RGB rather than having two of its samples marked as ExtraSamples
  (:issue:`1050`)

* TIFFAppendToStrip(): after a strip or tile rewritten in place ("r+") outgrows
  its old slot and is moved to the end of the file, append later data to it
  there instead of moving the whole strip again on every call, which made the
  I/O and the file size quadratic in the number of appends (:issue:`1052`)

* Buffered strip and tile reads (files that are not memory-mapped), and lazy
  strile loading (the "O" open flag): fix double frees where tmsize_t is 32
  bits wide, when a raw buffer or strile array size of 2 GiB or more became a
  negative size (:issue:`1164`, :issue:`1036`)

* TIFFReadBufferSetup(): reject a size that cannot be rounded up to a multiple
  of 1024, before releasing the old buffer, instead of failing with "No space
  for data buffer" (:issue:`1036`)

* TIFFClientOpen(): do not use a mapping reported with no address or with a
  size beyond TIFF_TMSIZE_T_MAX; read through the I/O procedures instead
  (:issue:`1045`)

* Do not read past a client mapping shorter than two bytes when counting
  directories, and do not truncate a BigTIFF directory offset beyond 4 GiB
  when reading a mapped file where tmsize_t is 32 bits wide (:issue:`1045`)

* TIFFOpenW(): close the file when allocating the converted file name fails
  (:issue:`1044`)

* TIFFReadScanline(), TIFFReadEncodedStrip(), TIFFReadEncodedTile(),
  TIFFReadTile(), TIFFReadFromUserBuffer(): use the scanline and tile sizes of
  the current tags.  After TIFFSetField() of a tag they depend on, such as
  ImageWidth or TileLength, reads used sizes cached when the directory was
  read, or no tile size at all, and could write past the caller's buffer.  A
  change made after decoding has started, when the codec's own state is
  sized for the old geometry, now makes the read fail with "Image geometry
  was changed after decoding started" (:issue:`904`, :issue:`1109`)

Other changes:

* TIFFOpen(), TIFFOpenExt(), TIFFOpenW(): open the file close-on-exec
  (O_CLOEXEC; O_NOINHERIT on Windows builds that use tif_unix.c rather than
  Win32 I/O), so that programs run with exec(), or child processes on
  Windows, do not inherit the descriptor.  A program that
  relied on passing the descriptor to a child can open the file itself and
  use TIFFFdOpen() (:issue:`1132`)

* The memory used to track directories now counts against the per-handle memory
  limit set with TIFFOpenOptionsSetMaxCumulatedMemAlloc()

* Correct the value of TIFFTAG_ILLUMINANTDATA3 to 52535, to match the DNG
  specification

* LZWEncode(): remove the _WINDOWS-specific hash entry handling

* Declare the memory allocation functions in tiffio.h with allocation
  attributes, so compilers can diagnose mismatched deallocation and misused
  sizes; the deallocator attribute form is skipped on Intel and NVIDIA
  compilers (:issue:`880`)

Documentation
-------------

* Add an AI policy

* Reporting bugs: remove private and stale email addresses and report security
  issues via GitLab (:issue:`942`)

* HOWTO-RELEASE: update for 2026, including the optional adjacent gnulib
  (:issue:`897`), and use HTTPS for the release archive and signature links

* TIFFRGBAImage, TIFFReadRGBAImage: document the requested orientation handling
  (:issue:`791`)

* TIFFComputeTile(): document that coordinates are not clamped

* TIFFReadBufferSetup(): document the effect of replacing the buffer while
  reading scanlines

* Defining new tags, TIFFGetField: document that the values of IFD, IFD8 and
  LONG8 tags are passed and returned as uint64_t in ClassicTIFF as well as in
  BigTIFF (:issue:`745`)

Tools changes
-------------

New/improved functionality:

* tiffcp: compress 16-bit images with lossless JPEG, keeping their photometric
  interpretation (:issue:`635`)

Bug fixes:

* tiffcp: copy YCbCr images that are not JPEG-compressed as YCbCr, with their
  sampling and colour tags.  Their unconverted samples were labelled RGB, or,
  with JPEG output, converted again as if they were RGB

* tiffset: pass the values of an IFD tag as 64-bit values when the library
  stores them so, as it does for tags registered with TIFFMergeFieldInfo() and
  for unknown tags, rather than always as 32-bit values (:issue:`745`)

* tiffgt: check the TIFFReadDirectory() return value (:issue:`883`)

* tiffgt: accept the documented -c and -r options, and document them and -f as
  having no effect, since tiffgt always uses a full colour window and runs in
  the foreground; remove the unimplemented c and r keys from the manual page
  (:issue:`1053`)

* tiff2bw, tiff2ps, tiffcrop: harden multiplication overflow cases (:issue:`874`)

* pal2rgb, raw2tiff, tiffmedian: check allocation failures (:issue:`872`)

* fax2tiff: release the TIFF handle used to decode the input

* tiff2pdf: fix the build without CCITT support

* tiff2pdf, tiffdump: do not call _TIFFmalloc() with a zero size

* tiffmedian: refuse 16-bit input and skip extra samples, which were read as
  colour data and produced a palette image that did not match the input

* tiffdump: dump directories with no entries, instead of failing with "No space
  for TIFF directory"

Changes to contributed and unsupported tools
--------------------------------------------

* thumbnail: reject filter widths that overflow uint16_t

* rgb2ycbcr, addtiffo, dbs, iptcutil, pds, ras2tiff, sgi2tiff, sgisv, ycbcr,
  tif2ras: check allocation failures (:issue:`872`)

* addtiffo: fix the destination pixel stride in TIFF_DownSample() for multi-byte
  samples (:issue:`852`)

* addtiffo: handle 32-bit signed integer samples (:issue:`977`)

* addtiffo: remove a redundant byte swap in TIFFWriteOvrRow() that corrupted
  multi-byte overview data (:issue:`978`)

* addtiffo: clamp the strip height to ImageLength, fixing a heap over-read
  with ``-r average`` on strips taller than the image

* addtiffo: sample overview cells that span source strips or tiles from the
  right source rows and columns, and write every overview row, when the strip
  or tile size is not a multiple of the reduction factor (:issue:`1054`)

* addtiffo: reject ``-r`` without a method and options without a file name,
  which read past the end of the argument list (:issue:`1054`)

* addtiffo: check the TIFFSetSubDirectory() and write results in the overview
  cache, and report failures to write the overview data (:issue:`1054`)

* addtiffo: warn that ``-subifd`` is not supported, and list it in the usage
  text; overviews are always appended to the main IFD chain (:issue:`1054`)

* oss-fuzz: add fuzzers for TIFF decoding and the PackBits decoder, and update
  the decode and read_rgba fuzzers

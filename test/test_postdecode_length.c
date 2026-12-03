/*
 * Regression test for the postdecode byte-swap length checks
 * (https://gitlab.com/libtiff/libtiff/-/issues/669).
 *
 * Reading or writing a byte count that is not a multiple of the sample
 * size on a byte-swapped file must fail cleanly instead of triggering an
 * assertion, and must leave the TIFF handle usable afterwards.  In
 * particular TIFFReadFromUserBuffer() must restore its temporary input
 * state on this failure path.
 */

#include "tiffio.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Write mode producing a file whose byte order is opposite to the host,
 * so that reads and writes go through the byte-swapping postdecode
 * routines. */
static const char *swapped_write_mode(void)
{
    union
    {
        uint16_t value;
        uint8_t bytes[2];
    } probe;
    probe.value = 1;
    return (probe.bytes[0] == 1) ? "wb" : "wl";
}

static int fail(TIFF *tif, const char *filename, const char *message)
{
    fprintf(stderr, "%s\n", message);
    if (tif != NULL)
    {
        TIFFClose(tif);
    }
    remove(filename);
    return 1;
}

static int set_common_fields(TIFF *tif, uint32_t width, uint32_t length,
                             uint16_t bitspersample)
{
    return TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width) &&
           TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length) &&
           TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bitspersample) &&
           TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1) &&
           TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK) &&
           TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) &&
           TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE) &&
           TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1);
}

/* Create a two-strip byte-swapped 16-bit file; each strip is 8 bytes. */
static int create_16bit_file(const char *filename, const uint16_t *row0,
                             const uint16_t *row1)
{
    uint16_t strip[4];

    TIFF *tif = TIFFOpen(filename, swapped_write_mode());
    if (tif == NULL)
    {
        return 0;
    }

    if (!set_common_fields(tif, 4, 2, 16))
    {
        TIFFClose(tif);
        return 0;
    }

    /* TIFFWriteEncodedStrip() byte-swaps the source buffer in place, so
     * pass copies. */
    memcpy(strip, row0, 8);
    if (TIFFWriteEncodedStrip(tif, 0, strip, 8) != 8)
    {
        TIFFClose(tif);
        return 0;
    }
    memcpy(strip, row1, 8);
    if (TIFFWriteEncodedStrip(tif, 1, strip, 8) != 8)
    {
        TIFFClose(tif);
        return 0;
    }

    TIFFClose(tif);
    return 1;
}

/* Odd read sizes on a byte-swapped 16-bit file must fail cleanly and must
 * not corrupt the handle for subsequent reads. */
static int test_16bit_reads(void)
{
    static const char filename[] = "test_postdecode_length_16.tif";
    static const uint16_t row0[4] = {0x0102, 0x0304, 0x0506, 0x0708};
    static const uint16_t row1[4] = {0x1112, 0x1314, 0x1516, 0x1718};

    uint16_t buffer[4];
    uint8_t rawstrip[8];
    uint8_t inbuf[8];
    uint16_t outbuf[4];

    if (!create_16bit_file(filename, row0, row1))
    {
        return fail(NULL, filename, "Cannot create 16-bit test file");
    }

    /* Disable memory mapping so that the uncompressed read shortcut
     * (raw read followed by postdecode) is also exercised. */
    TIFF *tif = TIFFOpen(filename, "rm");
    if (tif == NULL)
    {
        return fail(NULL, filename, "Cannot open 16-bit test file");
    }

    /* An odd byte count must be rejected... */
    if (TIFFReadEncodedStrip(tif, 0, buffer, 7) != (tmsize_t)(-1))
    {
        return fail(tif, filename,
                    "TIFFReadEncodedStrip() accepted an odd size on "
                    "byte-swapped 16-bit data");
    }

    /* ...without breaking subsequent full reads. */
    if (TIFFReadEncodedStrip(tif, 0, buffer, 8) != 8 ||
        memcmp(buffer, row0, 8) != 0)
    {
        return fail(tif, filename,
                    "TIFFReadEncodedStrip() failed after a rejected read");
    }

    if (TIFFReadRawStrip(tif, 0, rawstrip, 8) != 8)
    {
        return fail(tif, filename, "TIFFReadRawStrip() failed");
    }

    /* An odd output size must make TIFFReadFromUserBuffer() report
     * failure (zero), not a truthy -1. */
    memcpy(inbuf, rawstrip, 8);
    if (TIFFReadFromUserBuffer(tif, 0, inbuf, 8, outbuf, 7) != 0)
    {
        return fail(tif, filename,
                    "TIFFReadFromUserBuffer() did not report failure for "
                    "an odd output size");
    }

    /* The failure must restore the library-owned buffer state: a
     * subsequent normal read must not touch the caller's input buffer. */
    memset(inbuf, 0xCC, sizeof(inbuf));
    if (TIFFReadEncodedStrip(tif, 1, buffer, 8) != 8 ||
        memcmp(buffer, row1, 8) != 0)
    {
        return fail(tif, filename,
                    "TIFFReadFromUserBuffer() failure corrupted the TIFF "
                    "handle state");
    }

    /* A valid TIFFReadFromUserBuffer() call must still succeed. */
    memcpy(inbuf, rawstrip, 8);
    if (TIFFReadFromUserBuffer(tif, 0, inbuf, 8, outbuf, 8) != 1 ||
        memcmp(outbuf, row0, 8) != 0)
    {
        return fail(tif, filename, "Valid TIFFReadFromUserBuffer() failed");
    }

    TIFFClose(tif);
    remove(filename);
    return 0;
}

/* Exercise every nonzero remainder for the other swap widths, including
 * recovery after rejected reads and writes and exact-byte round trips. */
static int test_sample_lengths(uint16_t bitspersample)
{
    static const char filename[] = "test_postdecode_length_samples.tif";
    const uint64_t row[2] = {UINT64_C(0x0102030405060708),
                             UINT64_C(0x1112131415161718)};
    uint64_t strip[2];
    uint64_t buffer[2];
    const tmsize_t samplebytes = bitspersample / 8;
    const tmsize_t size = 2 * samplebytes;
    tmsize_t remainder;
    TIFF *tif = TIFFOpen(filename, swapped_write_mode());
    if (tif == NULL)
    {
        return fail(NULL, filename, "Cannot create sample-length test file");
    }
    if (!set_common_fields(tif, 2, 1, bitspersample) ||
        !TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_UINT))
    {
        return fail(tif, filename, "Cannot set sample-length fields");
    }

    for (remainder = 1; remainder < samplebytes; ++remainder)
    {
        memcpy(strip, row, sizeof(strip));
        if (TIFFWriteEncodedStrip(tif, 0, strip, size - remainder) != -1 ||
            memcmp(strip, row, sizeof(strip)) != 0)
        {
            return fail(tif, filename,
                        "Partial-sample write did not fail without swapping");
        }
    }
    memcpy(strip, row, sizeof(strip));
    if (TIFFWriteEncodedStrip(tif, 0, strip, size) != size)
    {
        return fail(tif, filename, "Full-sample write failed after rejection");
    }
    TIFFClose(tif);

    tif = TIFFOpen(filename, "rm");
    if (tif == NULL)
    {
        return fail(NULL, filename, "Cannot reopen sample-length test file");
    }
    if (!TIFFIsByteSwapped(tif))
    {
        return fail(tif, filename, "Sample-length file must require swapping");
    }
    for (remainder = 1; remainder < samplebytes; ++remainder)
    {
        if (TIFFReadEncodedStrip(tif, 0, buffer, size - remainder) != -1)
        {
            return fail(tif, filename, "Partial-sample read was accepted");
        }
        if (TIFFReadEncodedStrip(tif, 0, buffer, size) != size ||
            memcmp(buffer, row, (size_t)size) != 0)
        {
            return fail(tif, filename,
                        "Full-sample read failed after rejection");
        }
    }
    TIFFClose(tif);
    remove(filename);
    return 0;
}

static int TIFF_ATTRIBUTE((__format__(__printf__, 4, 0)))
    issue_669_error(TIFF *tif, void *user_data, const char *module,
                    const char *format, va_list args)
{
    char message[256];
    int *length_errors = (int *)user_data;
    (void)tif;
    vsnprintf(message, sizeof(message), format, args);
    if (module != NULL && strcmp(module, "TIFFReadEncodedStrip") == 0 &&
        strstr(message, "_TIFFSwab24BitData") != NULL &&
        strstr(message, "not a multiple of 3") != NULL)
    {
        ++*length_errors;
    }
    else
    {
        fprintf(stderr, "%s: %s\n", module ? module : "TIFF", message);
    }
    return 1;
}

/* Recreate the geometry and old-style LZW payload of the 152-byte issue #669
 * reproducer. Current strip sizing rounds up to a whole subsampling block
 * (18 bytes); request the original four-byte output to exercise the 24-bit
 * length rejection. Write the directory in the opposite host byte order so
 * that this exercises the same rejection on either host endianness. */
static int test_issue_669(void)
{
    static const char filename[] = "test_postdecode_length_669.tif";
    uint8_t rawstrip[] = {0, 1, 0, 0, 0, 0};
    uint64_t buffer[2];
    int length_errors = 0;
    TIFFOpenOptions *opts;
    TIFF *tif;
    if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        return 0;
    }
    tif = TIFFOpen(filename, swapped_write_mode());
    if (tif == NULL)
    {
        return fail(NULL, filename, "Cannot create issue #669 test file");
    }
    if (!set_common_fields(tif, 1, 2, 24) ||
        !TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3) ||
        !TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR) ||
        !TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, 1, 4) ||
        !TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_LZW) ||
        TIFFWriteRawStrip(tif, 0, rawstrip, sizeof(rawstrip)) !=
            (tmsize_t)sizeof(rawstrip) ||
        !TIFFWriteDirectory(tif))
    {
        return fail(tif, filename, "Cannot write issue #669 test file");
    }
    TIFFClose(tif);

    opts = TIFFOpenOptionsAlloc();
    if (opts == NULL)
    {
        return fail(NULL, filename, "Cannot allocate TIFF open options");
    }
    TIFFOpenOptionsSetErrorHandlerExtR(opts, issue_669_error, &length_errors);
    tif = TIFFOpenExt(filename, "rm", opts);
    TIFFOpenOptionsFree(opts);
    if (tif == NULL)
    {
        return fail(NULL, filename, "Cannot reopen issue #669 test file");
    }
    if (!TIFFIsByteSwapped(tif) || TIFFStripSize(tif) != 18)
    {
        return fail(tif, filename, "Unexpected issue #669 strip layout");
    }
    if (TIFFReadEncodedStrip(tif, 0, buffer, 4) != -1 || length_errors != 1)
    {
        return fail(tif, filename,
                    "Issue #669 did not report a postdecode-length error");
    }
    TIFFClose(tif);
    remove(filename);
    return 0;
}

/* The write paths share the same length check. */
static int test_16bit_writes(void)
{
    static const char filename[] = "test_postdecode_length_w16.tif";
    static const uint16_t row0[4] = {0x0102, 0x0304, 0x0506, 0x0708};

    uint16_t strip[4];
    uint16_t buffer[4];

    TIFF *tif = TIFFOpen(filename, swapped_write_mode());
    if (tif == NULL)
    {
        return fail(NULL, filename, "Cannot create 16-bit write test file");
    }

    if (!set_common_fields(tif, 4, 1, 16))
    {
        return fail(tif, filename, "Cannot set 16-bit fields");
    }

    /* An odd byte count must be rejected before the source buffer is
     * byte-swapped in place. */
    memcpy(strip, row0, 8);
    if (TIFFWriteEncodedStrip(tif, 0, strip, 7) != (tmsize_t)(-1))
    {
        return fail(tif, filename,
                    "TIFFWriteEncodedStrip() accepted an odd size on a "
                    "byte-swapped 16-bit file");
    }
    if (memcmp(strip, row0, 8) != 0)
    {
        return fail(tif, filename,
                    "Rejected TIFFWriteEncodedStrip() altered the source "
                    "buffer");
    }

    /* A full write must still succeed and round-trip. */
    if (TIFFWriteEncodedStrip(tif, 0, strip, 8) != 8)
    {
        return fail(tif, filename,
                    "TIFFWriteEncodedStrip() failed after a rejected "
                    "write");
    }
    TIFFClose(tif);

    tif = TIFFOpen(filename, "rm");
    if (tif == NULL)
    {
        return fail(NULL, filename, "Cannot reopen 16-bit write test file");
    }
    if (TIFFReadEncodedStrip(tif, 0, buffer, 8) != 8 ||
        memcmp(buffer, row0, 8) != 0)
    {
        return fail(tif, filename, "16-bit write did not round-trip");
    }

    TIFFClose(tif);
    remove(filename);
    return 0;
}

int main(void)
{
    int ret = 0;
    ret += test_16bit_reads();
    ret += test_sample_lengths(24);
    ret += test_sample_lengths(32);
    ret += test_sample_lengths(64);
    ret += test_issue_669();
    ret += test_16bit_writes();
    return ret;
}

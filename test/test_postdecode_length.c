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
        TIFFClose(tif);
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
        return 0;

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
        return fail(NULL, filename, "Cannot create 16-bit test file");

    /* Disable memory mapping so that the uncompressed read shortcut
     * (raw read followed by postdecode) is also exercised. */
    TIFF *tif = TIFFOpen(filename, "rm");
    if (tif == NULL)
        return fail(NULL, filename, "Cannot open 16-bit test file");

    /* An odd byte count must be rejected... */
    if (TIFFReadEncodedStrip(tif, 0, buffer, 7) != (tmsize_t)(-1))
        return fail(tif, filename,
                    "TIFFReadEncodedStrip() accepted an odd size on "
                    "byte-swapped 16-bit data");

    /* ...without breaking subsequent full reads. */
    if (TIFFReadEncodedStrip(tif, 0, buffer, 8) != 8 ||
        memcmp(buffer, row0, 8) != 0)
        return fail(tif, filename,
                    "TIFFReadEncodedStrip() failed after a rejected read");

    if (TIFFReadRawStrip(tif, 0, rawstrip, 8) != 8)
        return fail(tif, filename, "TIFFReadRawStrip() failed");

    /* An odd output size must make TIFFReadFromUserBuffer() report
     * failure (zero), not a truthy -1. */
    memcpy(inbuf, rawstrip, 8);
    if (TIFFReadFromUserBuffer(tif, 0, inbuf, 8, outbuf, 7) != 0)
        return fail(tif, filename,
                    "TIFFReadFromUserBuffer() did not report failure for "
                    "an odd output size");

    /* The failure must restore the library-owned buffer state: a
     * subsequent normal read must not touch the caller's input buffer. */
    memset(inbuf, 0xCC, sizeof(inbuf));
    if (TIFFReadEncodedStrip(tif, 1, buffer, 8) != 8 ||
        memcmp(buffer, row1, 8) != 0)
        return fail(tif, filename,
                    "TIFFReadFromUserBuffer() failure corrupted the TIFF "
                    "handle state");

    /* A valid TIFFReadFromUserBuffer() call must still succeed. */
    memcpy(inbuf, rawstrip, 8);
    if (TIFFReadFromUserBuffer(tif, 0, inbuf, 8, outbuf, 8) != 1 ||
        memcmp(outbuf, row0, 8) != 0)
        return fail(tif, filename, "Valid TIFFReadFromUserBuffer() failed");

    TIFFClose(tif);
    remove(filename);
    return 0;
}

/* The multiple-of-4 check for 32-bit samples. */
static int test_32bit_reads(void)
{
    static const char filename[] = "test_postdecode_length_32.tif";
    static const uint32_t row0[2] = {0x01020304, 0x05060708};

    uint32_t strip[2];
    uint32_t buffer[2];

    TIFF *tif = TIFFOpen(filename, swapped_write_mode());
    if (tif == NULL)
        return fail(NULL, filename, "Cannot create 32-bit test file");

    if (!set_common_fields(tif, 2, 1, 32) ||
        !TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_UINT))
        return fail(tif, filename, "Cannot set 32-bit fields");

    memcpy(strip, row0, 8);
    if (TIFFWriteEncodedStrip(tif, 0, strip, 8) != 8)
        return fail(tif, filename, "Cannot write 32-bit strip");
    TIFFClose(tif);

    tif = TIFFOpen(filename, "rm");
    if (tif == NULL)
        return fail(NULL, filename, "Cannot open 32-bit test file");

    if (TIFFReadEncodedStrip(tif, 0, buffer, 6) != (tmsize_t)(-1))
        return fail(tif, filename,
                    "TIFFReadEncodedStrip() accepted a size that is not a "
                    "multiple of 4 on byte-swapped 32-bit data");

    if (TIFFReadEncodedStrip(tif, 0, buffer, 8) != 8 ||
        memcmp(buffer, row0, 8) != 0)
        return fail(tif, filename,
                    "TIFFReadEncodedStrip() failed after a rejected "
                    "32-bit read");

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
        return fail(NULL, filename, "Cannot create 16-bit write test file");

    if (!set_common_fields(tif, 4, 1, 16))
        return fail(tif, filename, "Cannot set 16-bit fields");

    /* An odd byte count must be rejected before the source buffer is
     * byte-swapped in place. */
    memcpy(strip, row0, 8);
    if (TIFFWriteEncodedStrip(tif, 0, strip, 7) != (tmsize_t)(-1))
        return fail(tif, filename,
                    "TIFFWriteEncodedStrip() accepted an odd size on a "
                    "byte-swapped 16-bit file");
    if (memcmp(strip, row0, 8) != 0)
        return fail(tif, filename,
                    "Rejected TIFFWriteEncodedStrip() altered the source "
                    "buffer");

    /* A full write must still succeed and round-trip. */
    if (TIFFWriteEncodedStrip(tif, 0, strip, 8) != 8)
        return fail(tif, filename,
                    "TIFFWriteEncodedStrip() failed after a rejected "
                    "write");
    TIFFClose(tif);

    tif = TIFFOpen(filename, "rm");
    if (tif == NULL)
        return fail(NULL, filename, "Cannot reopen 16-bit write test file");
    if (TIFFReadEncodedStrip(tif, 0, buffer, 8) != 8 ||
        memcmp(buffer, row0, 8) != 0)
        return fail(tif, filename, "16-bit write did not round-trip");

    TIFFClose(tif);
    remove(filename);
    return 0;
}

int main(void)
{
    int ret = 0;
    ret += test_16bit_reads();
    ret += test_32bit_reads();
    ret += test_16bit_writes();
    return ret;
}

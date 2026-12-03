/*
 * Copyright (c) 2026, Krzysztof Janusz Kowalczykowski
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software and related documentation, and (ii) the names of
 * Sam Leffler and Silicon Graphics may not be used in any advertising or
 * publicity relating to the software without the specific, prior written
 * permission of Sam Leffler and Silicon Graphics.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
 * WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 *
 * IN NO EVENT SHALL SAM LEFFLER OR SILICON GRAPHICS BE LIABLE FOR
 * ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
 * OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 * WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
 * LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
 * OF THIS SOFTWARE.
 */

/*
 * TIFF Library
 *
 * Check that the SGILog encoders (LogL16Encode, LogLuvEncode24 and
 * LogLuvEncode32) never write past the end of a small raw data buffer
 * installed with TIFFWriteBufferSetup().
 *
 * The raw buffer is a caller-provided region followed by a guard zone, so an
 * overflow is detected deterministically even without AddressSanitizer.
 * Writing may either fail cleanly or succeed; if it succeeds, the image must
 * read back exactly as when it is written with the default raw buffer.
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#include "tiffio.h"

#ifdef LOGLUV_SUPPORT
#define FILENAME "test_sgilog_small_write_buffer.tif"
#define GUARD_SIZE 512
#define GUARD_BYTE 0xA5

static void quiet_handler(const char *module, const char *fmt, va_list ap)
{
    (void)module;
    (void)fmt;
    (void)ap;
}

/*
 * Write a 3-row image from `data`, using `rawbuf`/`bufsize` as the raw data
 * buffer when `rawbuf` is not NULL, then read it back into `readback`.
 * Returns -1 on unexpected error, 0 if writing failed, 1 on success.
 */
static int write_read(const char *name, uint16_t compression,
                      uint16_t photometric, uint32_t width, uint32_t height,
                      const uint8_t *data, tmsize_t rowsize, uint8_t *rawbuf,
                      tmsize_t bufsize, uint8_t *readback)
{
    const uint16_t spp = photometric == PHOTOMETRIC_LOGL ? 1 : 3;
    const int datafmt = photometric == PHOTOMETRIC_LOGL ? SGILOGDATAFMT_16BIT
                                                        : SGILOGDATAFMT_RAW;
    int ret = 1;
    uint32_t row;
    TIFF *tif = TIFFOpen(FILENAME, "w");

    if (tif == NULL)
    {
        fprintf(stderr, "%s: cannot create %s\n", name, FILENAME);
        return -1;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, height);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, spp);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 16);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, height);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, photometric);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, compression);
    TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, datafmt);
    if (rawbuf != NULL && !TIFFWriteBufferSetup(tif, rawbuf, bufsize))
    {
        fprintf(stderr, "%s: TIFFWriteBufferSetup() failed\n", name);
        TIFFClose(tif);
        return -1;
    }
    for (row = 0; row < height; row++)
    {
        if (TIFFWriteScanline(tif, (void *)(data + row * rowsize), row, 0) != 1)
        {
            ret = 0;
            break;
        }
    }
    TIFFClose(tif);
    if (ret == 0)
    {
        return 0;
    }

    tif = TIFFOpen(FILENAME, "r");
    if (tif == NULL)
    {
        fprintf(stderr, "%s: cannot reopen %s\n", name, FILENAME);
        return -1;
    }
    TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, datafmt);
    for (row = 0; row < height; row++)
    {
        if (TIFFReadScanline(tif, readback + row * rowsize, row, 0) != 1)
        {
            fprintf(stderr, "%s: cannot read row %u\n", name, row);
            ret = -1;
            break;
        }
    }
    TIFFClose(tif);
    return ret;
}

static int test_one(const char *name, uint16_t compression,
                    uint16_t photometric, uint32_t width, tmsize_t bufsize,
                    int must_succeed)
{
    const uint32_t height = 3;
    const tmsize_t rowsize =
        (tmsize_t)width * (photometric == PHOTOMETRIC_LOGL ? 2 : 4);
    const size_t imagesize = (size_t)(rowsize * height);
    uint8_t *data = (uint8_t *)malloc(imagesize);
    uint8_t *expected = (uint8_t *)malloc(imagesize);
    uint8_t *readback = (uint8_t *)malloc(imagesize);
    uint8_t *rawbuf = (uint8_t *)malloc((size_t)(bufsize + GUARD_SIZE));
    unsigned int seed = 1;
    int ret = 0;
    int status;
    size_t i;

    if (data == NULL || expected == NULL || readback == NULL || rawbuf == NULL)
    {
        fprintf(stderr, "%s: out of memory\n", name);
        ret = 1;
        goto end;
    }
    /* Pseudo-random bytes give long literal (non-run) blocks. */
    for (i = 0; i < imagesize; i++)
    {
        seed = seed * 1103515245U + 12345U;
        data[i] = (uint8_t)(seed >> 16);
    }
    memset(rawbuf, GUARD_BYTE, (size_t)(bufsize + GUARD_SIZE));

    /* Reference: default (large) raw buffer. */
    if (write_read(name, compression, photometric, width, height, data, rowsize,
                   NULL, 0, expected) != 1)
    {
        fprintf(stderr, "%s: reference write failed\n", name);
        ret = 1;
        goto end;
    }

    status = write_read(name, compression, photometric, width, height, data,
                        rowsize, rawbuf, bufsize, readback);
    for (i = (size_t)bufsize; i < (size_t)(bufsize + GUARD_SIZE); i++)
    {
        if (rawbuf[i] != GUARD_BYTE)
        {
            fprintf(stderr,
                    "%s: encoder wrote past the end of a %d-byte raw "
                    "buffer (offset %d)\n",
                    name, (int)bufsize, (int)i);
            ret = 1;
            goto end;
        }
    }
    if (status < 0)
    {
        ret = 1;
    }
    else if (status == 0 && must_succeed)
    {
        fprintf(stderr, "%s: write failed with a %d-byte raw buffer\n", name,
                (int)bufsize);
        ret = 1;
    }
    else if (status == 1 && memcmp(expected, readback, imagesize) != 0)
    {
        /* If the encoder accepted the data, the result must be unchanged. */
        fprintf(stderr, "%s: output differs from default-buffer output\n",
                name);
        ret = 1;
    }

end:
    unlink(FILENAME);
    free(data);
    free(expected);
    free(readback);
    free(rawbuf);
    return ret;
}

#endif /* LOGLUV_SUPPORT */

int main(void)
{
#ifndef LOGLUV_SUPPORT
    /* Built without SGILog: skip with status 77 (Autotools; CMake matches
     * the message with SKIP_REGULAR_EXPRESSION). */
    fprintf(stderr, "SGILog compression support is not configured: skipped\n");
    return 77;
#else
    int ret = 0;

    /* The overflow cases are expected to fail writing: keep stderr clean. */
    TIFFSetErrorHandler(quiet_handler);
    TIFFSetWarningHandler(quiet_handler);

    /* Raw buffers smaller than one literal block (1 + 127 bytes). */
    ret |= test_one("LogL16Encode", COMPRESSION_SGILOG, PHOTOMETRIC_LOGL, 400,
                    64, 0);
    ret |= test_one("LogLuvEncode32", COMPRESSION_SGILOG, PHOTOMETRIC_LOGLUV,
                    200, 64, 0);
    /* Raw buffer smaller than one 3-byte LogLuv24 pixel. */
    ret |= test_one("LogLuvEncode24", COMPRESSION_SGILOG24, PHOTOMETRIC_LOGLUV,
                    50, 2, 0);

    /* Control: a buffer large enough for any unit must still work. */
    ret |= test_one("LogL16Encode/control", COMPRESSION_SGILOG,
                    PHOTOMETRIC_LOGL, 400, 256, 1);
    ret |= test_one("LogLuvEncode32/control", COMPRESSION_SGILOG,
                    PHOTOMETRIC_LOGLUV, 200, 256, 1);
    ret |= test_one("LogLuvEncode24/control", COMPRESSION_SGILOG24,
                    PHOTOMETRIC_LOGLUV, 50, 256, 1);
    return ret;
#endif
}

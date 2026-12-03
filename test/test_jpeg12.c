/*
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
 * Tests of 12-bit YCbCr JPEG encoding and decoding:
 *
 * - a strip whose height is not a multiple of the MCU height is padded
 *   with initialized data: a strip of constant value must read back
 *   unchanged;
 * - data read in raw (downsampled) mode keeps all 12 bits of each sample.
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#include "tiffio.h"

#define WIDTH 16
/* Mid-scale: encodes as a DC coefficient of 0, so it reads back exactly,
 * and mid-grey YCbCr converts to R = G = B = VALUE. */
#define VALUE 0x800U

/* MCU padding test: the second strip has 4 rows, less than one 16-row MCU. */
#define PADDING_ROWSPERSTRIP 16
#define PADDING_LENGTH (PADDING_ROWSPERSTRIP + 4)

/* Raw read test: a single strip of whole MCU rows. */
#define RAW_LENGTH 16

static const char padding_filename[] = "test_jpeg12_padding.tif";
static const char raw_filename[] = "test_jpeg12_raw_read.tif";

/* Store a 12-bit sample in a packed 12-bit buffer. */
static void put_sample(unsigned char *buf, tmsize_t i, unsigned value)
{
    unsigned char *p = buf + (i / 2) * 3;

    if (i % 2 == 0)
    {
        p[0] = (unsigned char)(value >> 4);
        p[1] = (unsigned char)((p[1] & 0x0f) | ((value & 0x0f) << 4));
    }
    else
    {
        p[1] = (unsigned char)((p[1] & 0xf0) | (value >> 8));
        p[2] = (unsigned char)(value & 0xff);
    }
}

static unsigned get_sample(const unsigned char *buf, tmsize_t i)
{
    const unsigned char *p = buf + (i / 2) * 3;

    if (i % 2 == 0)
    {
        return ((unsigned)p[0] << 4) | (p[1] >> 4);
    }
    return ((unsigned)(p[1] & 0x0f) << 8) | p[2];
}

/*
 * Write a WIDTH x length 12-bit YCbCr 4:2:0 JPEG image with the given strip
 * height.  The last strip is filled with VALUE; any earlier strips are
 * filled with varying values.
 */
static int write_file(const char *filename, uint32_t length,
                      uint32_t rowsperstrip)
{
    unsigned char *buf;
    tmsize_t size, i;
    uint32_t strip, nstrips;
    TIFF *tif = TIFFOpen(filename, "w");

    if (tif == NULL)
    {
        fprintf(stderr, "Cannot create %s\n", filename);
        return 1;
    }
    if (!TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, WIDTH) ||
        !TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length) ||
        !TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 12) ||
        !TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3) ||
        !TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) ||
        !TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR) ||
        !TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, 2, 2) ||
        !TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsperstrip) ||
        !TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_JPEG))
    {
        fprintf(stderr, "Cannot set tags\n");
        TIFFClose(tif);
        return 1;
    }

    size = TIFFStripSize(tif);
    buf = (unsigned char *)calloc(1, (size_t)size);
    if (buf == NULL)
    {
        TIFFClose(tif);
        return 1;
    }

    nstrips = (length + rowsperstrip - 1) / rowsperstrip;
    for (strip = 0; strip < nstrips; strip++)
    {
        uint32_t rows = length - strip * rowsperstrip;
        if (rows > rowsperstrip)
        {
            rows = rowsperstrip;
        }
        size = TIFFVStripSize(tif, rows);
        for (i = 0; i < size * 2 / 3; i++)
        {
            if (strip + 1 < nstrips)
            {
                put_sample(buf, i, (unsigned)((i * 2654435761U) >> 20));
            }
            else
            {
                put_sample(buf, i, VALUE);
            }
        }
        if (TIFFWriteEncodedStrip(tif, strip, buf, size) != size)
        {
            fprintf(stderr, "Cannot write strip %u\n", (unsigned)strip);
            free(buf);
            TIFFClose(tif);
            return 1;
        }
    }

    free(buf);
    TIFFClose(tif);
    return 0;
}

/* Read back the given strip of 'rows' rows and check every sample is VALUE. */
static int check_strip(TIFF *tif, uint32_t strip, uint32_t rows)
{
    unsigned char *buf;
    tmsize_t size, i;
    int ret = 0;

    size = TIFFVStripSize(tif, rows);
    buf = (unsigned char *)malloc((size_t)size);
    if (buf == NULL || TIFFReadEncodedStrip(tif, strip, buf, size) != size)
    {
        fprintf(stderr, "Cannot read strip %u\n", (unsigned)strip);
        free(buf);
        return 1;
    }
    for (i = 0; i < size * 2 / 3; i++)
    {
        unsigned value = get_sample(buf, i);
        if (value != VALUE)
        {
            fprintf(stderr,
                    "Sample %ld of strip %u is 0x%03x, expected 0x%03x\n",
                    (long)i, (unsigned)strip, value, VALUE);
            ret = 1;
            break;
        }
    }
    free(buf);
    return ret;
}

/* The partial MCU row of strip 1 must read back unchanged as RGB. */
static int test_mcu_padding(void)
{
    TIFF *tif;
    int ret =
        write_file(padding_filename, PADDING_LENGTH, PADDING_ROWSPERSTRIP);

    if (ret == 0)
    {
        tif = TIFFOpen(padding_filename, "r");
        if (tif == NULL)
        {
            fprintf(stderr, "Cannot open %s\n", padding_filename);
            ret = 1;
        }
        else
        {
            if (!TIFFSetField(tif, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB))
            {
                fprintf(stderr, "Cannot set JPEGCOLORMODE_RGB\n");
                ret = 1;
            }
            else
            {
                ret =
                    check_strip(tif, 1, PADDING_LENGTH - PADDING_ROWSPERSTRIP);
            }
            TIFFClose(tif);
        }
    }
    unlink(padding_filename);
    if (ret != 0)
    {
        fprintf(stderr, "test_mcu_padding failed\n");
    }
    return ret;
}

/* Raw (downsampled) data must keep all 12 bits of each sample. */
static int test_raw_read(void)
{
    TIFF *tif;
    int ret = write_file(raw_filename, RAW_LENGTH, RAW_LENGTH);

    if (ret == 0)
    {
        tif = TIFFOpen(raw_filename, "r");
        if (tif == NULL)
        {
            fprintf(stderr, "Cannot open %s\n", raw_filename);
            ret = 1;
        }
        else
        {
            ret = check_strip(tif, 0, RAW_LENGTH);
            TIFFClose(tif);
        }
    }
    unlink(raw_filename);
    if (ret != 0)
    {
        fprintf(stderr, "test_raw_read failed\n");
    }
    return ret;
}

int main(void)
{
    int ret = 0;

    ret |= test_mcu_padding();
    ret |= test_raw_read();
    return ret;
}

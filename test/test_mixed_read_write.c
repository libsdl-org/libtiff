/*
 * Copyright (c) 2026, 0b53rv3r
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
 * Test TIFFReadScanline() after TIFFWriteScanline() on a "r+" handle.
 * The scanline write leaves its strip pending in the raw data buffer, and
 * the strip read next is larger than that buffer, so the read reallocates
 * it. The pending strip must be written out first, both when the read
 * succeeds and when it fails because the file is truncated.
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tiffio.h"

#define WIDTH 16384

static const char filename[] = "test_mixed_read_write.tif";

static uint8_t row0[WIDTH], row1[WIDTH], new_row0[WIDTH], buf[WIDTH];

/* Two one-row LZW strips. Random data does not compress, so the encoded
 * second strip is larger than the raw buffer TIFFWriteScanline() sets up. */
static int write_file(void)
{
    TIFF *tif = TIFFOpen(filename, "w");
    int ok;

    if (!tif)
    {
        return 0;
    }
    ok = TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, WIDTH) &&
         TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 2) &&
         TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8) &&
         TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1) &&
         TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1) &&
         TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) &&
         TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK) &&
         TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_LZW) &&
         TIFFWriteScanline(tif, row0, 0, 0) == 1 &&
         TIFFWriteScanline(tif, row1, 1, 0) == 1;
    TIFFClose(tif);
    return ok;
}

/* Make the second strip extend past the end of the file, by patching the
 * second value of the StripByteCounts array written by write_file(). */
static int truncate_second_strip(void)
{
    TIFF *tif = TIFFOpen(filename, "r");
    FILE *fp;
    uint64_t diroff;
    uint16_t i, count;
    uint32_t value = 60000;
    int swapped, ok = 0;

    if (!tif)
    {
        return 0;
    }
    diroff = TIFFCurrentDirOffset(tif);
    swapped = TIFFIsByteSwapped(tif);
    TIFFClose(tif);
    if (swapped)
    {
        TIFFSwabLong(&value);
    }

    fp = fopen(filename, "r+b");
    if (!fp)
    {
        return 0;
    }
    if (fseek(fp, (long)diroff, SEEK_SET) != 0 || fread(&count, 2, 1, fp) != 1)
    {
        goto done;
    }
    if (swapped)
    {
        TIFFSwabShort(&count);
    }
    for (i = 0; i < count; i++)
    {
        uint16_t entry[2];
        uint32_t offset;

        if (fread(entry, 2, 2, fp) != 2 || fseek(fp, 4, SEEK_CUR) != 0 ||
            fread(&offset, 4, 1, fp) != 1)
        {
            goto done;
        }
        if (swapped)
        {
            TIFFSwabArrayOfShort(entry, 2);
            TIFFSwabLong(&offset);
        }
        if (entry[0] != TIFFTAG_STRIPBYTECOUNTS)
        {
            continue;
        }
        if (entry[1] == TIFF_LONG &&
            fseek(fp, (long)offset + 4, SEEK_SET) == 0 &&
            fwrite(&value, 4, 1, fp) == 1)
        {
            ok = 1;
        }
        break;
    }
done:
    return fclose(fp) == 0 && ok;
}

static int check_row(TIFF *tif, uint32_t row, const uint8_t *expected)
{
    if (TIFFReadScanline(tif, buf, row, 0) != 1)
    {
        fprintf(stderr, "TIFFReadScanline() of row %u failed\n", row);
        return 0;
    }
    if (memcmp(buf, expected, WIDTH) != 0)
    {
        fprintf(stderr, "row %u has unexpected content\n", row);
        return 0;
    }
    return 1;
}

static int test(int truncated)
{
    TIFF *tif;
    int ok;

    if (!write_file() || (truncated && !truncate_second_strip()))
    {
        fprintf(stderr, "Cannot create %s\n", filename);
        return 0;
    }

    tif = TIFFOpen(filename, "r+");
    if (!tif)
    {
        return 0;
    }
    ok = TIFFWriteScanline(tif, new_row0, 0, 0) == 1;
    if (ok && truncated)
    {
        ok = TIFFReadScanline(tif, buf, 1, 0) == -1;
    }
    else if (ok)
    {
        ok = check_row(tif, 1, row1);
    }
    TIFFClose(tif);
    if (!ok)
    {
        fprintf(stderr, "Write then read on the \"r+\" handle failed\n");
        return 0;
    }

    tif = TIFFOpen(filename, "r");
    if (!tif)
    {
        return 0;
    }
    ok = check_row(tif, 0, new_row0);
    TIFFClose(tif);
    return ok;
}

int main(void)
{
    uint32_t seed = 1;
    int i;

    if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        fprintf(stderr, "test_mixed_read_write: LZW compression support is not "
                        "configured, skipping\n");
        return 77;
    }

    memset(row0, 0x20, WIDTH);
    memset(new_row0, 0xA5, WIDTH);
    for (i = 0; i < WIDTH; i++)
    {
        seed = seed * 1664525U + 1013904223U;
        row1[i] = (uint8_t)(seed >> 24);
    }

    if (!test(1))
    {
        return 1;
    }
    if (!test(0))
    {
        return 1;
    }
    remove(filename);
    return 0;
}

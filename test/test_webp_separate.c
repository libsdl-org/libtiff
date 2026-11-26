/*
 * Copyright (c) 2026, Andrew Stellman <astellman at stellman-greene.com>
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
 * Test that the WebP encoder refuses PlanarConfig=Separate, which the WebP
 * reader cannot read, both for a new file and when rewriting a strip of an
 * existing separate-plane file opened with "r+".
 */

#include "tif_config.h"

#include <stdio.h>

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#include "tiffio.h"

static void set_fields(TIFF *tif, uint16_t planar)
{
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 4);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 3);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, planar);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_WEBP);
    TIFFSetField(tif, TIFFTAG_WEBP_LOSSLESS, 1);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 3);
}

/* Read strip 0 of an existing file opened "r+" and write it back. */
static tmsize_t read_then_write(const char *filename, tmsize_t expected_read)
{
    unsigned char buf[36];
    tmsize_t ret = -1;
    TIFF *tif = TIFFOpen(filename, "r+");
    if (!tif)
    {
        fprintf(stderr, "Cannot open %s\n", filename);
        return -2;
    }
    if (TIFFReadEncodedStrip(tif, 0, buf, sizeof(buf)) != expected_read)
    {
        fprintf(stderr, "Reading strip 0 of %s failed\n", filename);
        ret = -2;
    }
    else
        ret = TIFFWriteEncodedStrip(tif, 0, buf, expected_read);
    TIFFClose(tif);
    return ret;
}

int main(void)
{
    static const char filename[] = "test_webp_separate.tif";
    static const char contig_filename[] = "test_webp_separate_contig.tif";
    unsigned char pixels[36] = {0};
    unsigned char blob[4096];
    tmsize_t blob_size;
    uint16_t s;
    int ret = 0;

    /* A new separate-plane file. */
    TIFF *tif = TIFFOpen(filename, "w");
    if (!tif)
    {
        fprintf(stderr, "Cannot create %s\n", filename);
        return 1;
    }
    set_fields(tif, PLANARCONFIG_SEPARATE);
    if (TIFFWriteEncodedStrip(tif, 0, pixels, 12) != -1)
    {
        fprintf(stderr, "Writing separate-plane WebP data was accepted\n");
        ret = 1;
    }
    TIFFClose(tif);

    /* A contiguous file, which can be read and written back. */
    tif = TIFFOpen(contig_filename, "w");
    if (!tif)
    {
        fprintf(stderr, "Cannot create %s\n", contig_filename);
        return 1;
    }
    set_fields(tif, PLANARCONFIG_CONTIG);
    if (TIFFWriteEncodedStrip(tif, 0, pixels, sizeof(pixels)) == -1)
    {
        fprintf(stderr, "Writing contiguous WebP data failed\n");
        ret = 1;
    }
    TIFFClose(tif);
    if (read_then_write(contig_filename, sizeof(pixels)) != sizeof(pixels))
    {
        fprintf(stderr, "Rewriting a contiguous strip failed\n");
        ret = 1;
    }

    /*
     * An existing separate-plane file, made by storing the 4x3 RGB WebP
     * blob of the contiguous file as the strip of each plane, as older
     * versions of the encoder did.
     */
    tif = TIFFOpen(contig_filename, "r");
    if (!tif)
    {
        fprintf(stderr, "Cannot open %s\n", contig_filename);
        return 1;
    }
    blob_size = TIFFReadRawStrip(tif, 0, blob, sizeof(blob));
    TIFFClose(tif);
    if (blob_size <= 0 || blob_size == (tmsize_t)sizeof(blob))
    {
        fprintf(stderr, "Cannot read the WebP blob\n");
        return 1;
    }
    tif = TIFFOpen(filename, "w");
    if (!tif)
    {
        fprintf(stderr, "Cannot create %s\n", filename);
        return 1;
    }
    set_fields(tif, PLANARCONFIG_SEPARATE);
    for (s = 0; s < 3; s++)
    {
        if (TIFFWriteRawStrip(tif, s, blob, blob_size) != blob_size)
        {
            fprintf(stderr, "Writing raw strip %u failed\n", s);
            ret = 1;
        }
    }
    TIFFClose(tif);
    if (read_then_write(filename, 12) != -1)
    {
        fprintf(stderr, "Rewriting a separate-plane strip was accepted\n");
        ret = 1;
    }

    unlink(filename);
    unlink(contig_filename);
    return ret;
}

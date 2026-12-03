/*
 * Copyright (c) 2026, libtiff contributors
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
 * Helper program for the tiff2pdf JPEG passthrough test
 * (tiff2pdf-jpeg-passthrough.sh and Tiff2PdfJpegPassthroughTest.cmake),
 * for merge request !811 / issue #756.
 *
 * Usage:
 *   test_tiff2pdf_jpeg gen-degenerate <out.tiff>
 *     Write a JPEG-compressed TIFF whose single strip ends inside the
 *     SOS marker segment with the bytes ff d9.  tiff2pdf must not crash
 *     on it (it used to compute a negative remainder and pass a huge
 *     size to memcpy).
 *
 *   test_tiff2pdf_jpeg check <in.tiff> <in.pdf> <tmp.tiff>
 *     Extract the JPEG stream from the PDF written by tiff2pdf for the
 *     given TIFF file, check that it is structurally valid (a single
 *     SOI and EOI marker, a DRI marker and correctly numbered restart
 *     markers between the strips of a multi-strip image, at most one
 *     APP14 marker), wrap it into a single-strip JPEG TIFF (tmp.tiff),
 *     and check that it decodes to exactly the same pixels as the
 *     original image.
 *
 * With no arguments the program exits with status 77 (skipped); it is
 * run by the test scripts named above.
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tiffio.h"

static int gen_degenerate(const char *path)
{
    /* A JPEG strip whose SOS segment is the last thing in the strip and
     * whose final two header bytes (Se, Ah/Al) are 0xff 0xd9, so that a
     * naive search for a trailing EOI marker finds the end of the SOS
     * header instead. */
    static const unsigned char strip[] = {
        0xff, 0xd8,             /* SOI */
        0xff, 0xda, 0x00, 0x08, /* SOS, length 8 */
        0x01, 0x01, 0x00,       /* Ns=1, Cs=1, Td/Ta=0 */
        0x00, 0xff, 0xd9};      /* Ss=0, Se=0xff, Ah/Al=0xd9 */
    TIFF *t;

    t = TIFFOpen(path, "w");
    if (!t)
    {
        return 1;
    }
    TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 8);
    TIFFSetField(t, TIFFTAG_IMAGELENGTH, 8);
    TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1);
    TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
    TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 8);
    TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_JPEG);
    if (TIFFWriteRawStrip(t, 0, (void *)strip, sizeof(strip)) < 0)
    {
        TIFFClose(t);
        return 1;
    }
    TIFFClose(t);
    return 0;
}

/* Find the JPEG (DCTDecode) stream in a PDF file.  Returns nonzero on
 * success and sets *jpeg and *jpeglen. */
static int find_jpeg_in_pdf(const unsigned char *pdf, size_t pdflen,
                            const unsigned char **jpeg, size_t *jpeglen)
{
    static const char dct[] = "/DCTDecode";
    static const char streamkw[] = "stream";
    static const char endstreamkw[] = "endstream";
    size_t i, start, end;

    for (i = 0; i + sizeof(dct) - 1 <= pdflen; i++)
    {
        if (memcmp(&pdf[i], dct, sizeof(dct) - 1) == 0)
        {
            break;
        }
    }
    if (i + sizeof(dct) - 1 > pdflen)
    {
        fprintf(stderr, "no /DCTDecode stream in PDF\n");
        return 0;
    }
    for (; i + sizeof(streamkw) - 1 <= pdflen; i++)
    {
        if (memcmp(&pdf[i], streamkw, sizeof(streamkw) - 1) == 0)
        {
            break;
        }
    }
    if (i + sizeof(streamkw) - 1 > pdflen)
    {
        fprintf(stderr, "no stream keyword after /DCTDecode\n");
        return 0;
    }
    i += sizeof(streamkw) - 1;
    if (i < pdflen && pdf[i] == '\r')
    {
        i++;
    }
    if (i < pdflen && pdf[i] == '\n')
    {
        i++;
    }
    start = i;
    for (; i + sizeof(endstreamkw) - 1 <= pdflen; i++)
    {
        if (memcmp(&pdf[i], endstreamkw, sizeof(endstreamkw) - 1) == 0)
        {
            break;
        }
    }
    if (i + sizeof(endstreamkw) - 1 > pdflen)
    {
        fprintf(stderr, "no endstream keyword after stream\n");
        return 0;
    }
    end = i;
    while (end > start && (pdf[end - 1] == '\n' || pdf[end - 1] == '\r'))
    {
        end--;
    }
    if (end <= start)
    {
        fprintf(stderr, "empty JPEG stream in PDF\n");
        return 0;
    }
    *jpeg = &pdf[start];
    *jpeglen = end - start;
    return 1;
}

/* Check the structure of a JPEG stream written by tiff2pdf for an image
 * with the given number of strips: a single SOI marker at the start and
 * a single EOI marker at the end, a single frame, valid marker segment
 * lengths, at most one APP14 marker (exactly one when expect_app14 is
 * set), and, for a multi-strip image, one DRI marker and strips-1
 * sequentially numbered restart markers. */
static int check_jpeg_structure(const unsigned char *d, size_t len,
                                uint32_t strips, int expect_app14)
{
    size_t i;
    unsigned int nsof = 0, ndri = 0, napp14 = 0, nrst = 0;
    int have_eoi = 0;

    if (len < 4 || d[0] != 0xff || d[1] != 0xd8)
    {
        fprintf(stderr, "JPEG stream does not start with SOI\n");
        return 0;
    }
    i = 2;
    /* marker segments up to the start of scan */
    while (!have_eoi)
    {
        size_t j, datalen;
        unsigned char marker;

        if (i >= len || d[i] != 0xff)
        {
            fprintf(stderr, "expected marker at offset %lu\n",
                    (unsigned long)i);
            return 0;
        }
        j = i + 1;
        while (j < len && d[j] == 0xff)
        {
            j++;
        }
        if (j >= len)
        {
            fprintf(stderr, "truncated marker at offset %lu\n",
                    (unsigned long)i);
            return 0;
        }
        marker = d[j];
        if (marker == 0xd8)
        {
            fprintf(stderr, "duplicate SOI marker at offset %lu\n",
                    (unsigned long)i);
            return 0;
        }
        if (marker == 0xd9)
        {
            fprintf(stderr, "EOI marker before start of scan\n");
            return 0;
        }
        if (marker >= 0xd0 && marker <= 0xd7)
        {
            fprintf(stderr, "restart marker outside a scan\n");
            return 0;
        }
        if (j + 2 >= len)
        {
            fprintf(stderr, "truncated marker segment\n");
            return 0;
        }
        datalen = ((size_t)d[j + 1] << 8) | d[j + 2];
        if (datalen < 2 || j + 1 + datalen > len)
        {
            fprintf(stderr, "bad marker segment length\n");
            return 0;
        }
        if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 &&
            marker != 0xc8 && marker != 0xcc)
        {
            nsof++;
        }
        else if (marker == 0xdd)
        {
            unsigned int interval;
            if (datalen != 4)
            {
                fprintf(stderr, "bad DRI marker length\n");
                return 0;
            }
            interval = ((unsigned int)d[j + 3] << 8) | d[j + 4];
            if (strips > 1 && interval == 0)
            {
                fprintf(stderr, "zero restart interval\n");
                return 0;
            }
            ndri++;
        }
        else if (marker == 0xee)
        {
            napp14++;
        }
        i = j + 1 + datalen;
        if (marker == 0xda)
        {
            break; /* start of scan */
        }
    }
    /* entropy-coded data */
    while (i < len)
    {
        if (d[i] != 0xff)
        {
            i++;
            continue;
        }
        if (i + 1 >= len)
        {
            fprintf(stderr, "truncated marker in scan\n");
            return 0;
        }
        if (d[i + 1] == 0x00)
        {
            i += 2; /* stuffed 0xff data byte */
        }
        else if (d[i + 1] >= 0xd0 && d[i + 1] <= 0xd7)
        {
            if ((unsigned int)(d[i + 1] - 0xd0) != nrst % 8)
            {
                fprintf(stderr, "restart marker out of sequence\n");
                return 0;
            }
            nrst++;
            i += 2;
        }
        else if (d[i + 1] == 0xd9)
        {
            have_eoi = 1;
            i += 2;
            break;
        }
        else
        {
            fprintf(stderr, "unexpected marker 0x%02x in scan\n", d[i + 1]);
            return 0;
        }
    }
    if (!have_eoi)
    {
        fprintf(stderr, "missing EOI marker\n");
        return 0;
    }
    if (i != len)
    {
        fprintf(stderr, "trailing data after EOI marker\n");
        return 0;
    }
    if (nsof != 1)
    {
        fprintf(stderr, "%u SOF markers instead of 1\n", nsof);
        return 0;
    }
    if (napp14 > 1 || (expect_app14 && napp14 != 1))
    {
        fprintf(stderr, "%u APP14 markers\n", napp14);
        return 0;
    }
    if (strips > 1)
    {
        if (ndri != 1)
        {
            fprintf(stderr, "%u DRI markers instead of 1\n", ndri);
            return 0;
        }
        if (nrst != strips - 1)
        {
            fprintf(stderr, "%u restart markers instead of %u\n", nrst,
                    (unsigned int)(strips - 1));
            return 0;
        }
    }
    else if (nrst != 0)
    {
        fprintf(stderr, "%u restart markers in a single-strip image\n", nrst);
        return 0;
    }
    return 1;
}

/* Read the image as RGBA.  Returns a buffer to be freed by the caller,
 * or NULL on failure. */
static uint32_t *read_rgba(TIFF *tif, uint32_t width, uint32_t height)
{
    uint32_t *raster;
    tmsize_t pixels = (tmsize_t)width * height;

    raster = (uint32_t *)_TIFFmalloc(pixels * 4);
    if (!raster)
    {
        fprintf(stderr, "out of memory\n");
        return NULL;
    }
    if (!TIFFReadRGBAImageOriented(tif, width, height, raster,
                                   ORIENTATION_TOPLEFT, 1))
    {
        fprintf(stderr, "can't decode %s\n", TIFFFileName(tif));
        _TIFFfree(raster);
        return NULL;
    }
    return raster;
}

static int check(const char *tiffpath, const char *pdfpath, const char *tmppath)
{
    FILE *f;
    long pdfsize;
    unsigned char *pdf;
    const unsigned char *jpeg;
    size_t jpeglen;
    TIFF *in, *tmp;
    uint32_t width = 0, height = 0, strips, rowsperstrip = 1;
    uint16_t bps = 0, spp = 0, photometric = 0, planar = 0;
    uint16_t subsampling[2] = {1, 1};
    uint32_t *expected, *actual;
    int status = 1;

    /* Read the PDF and locate the JPEG stream. */
    f = fopen(pdfpath, "rb");
    if (!f)
    {
        perror(pdfpath);
        return 1;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (pdfsize = ftell(f)) <= 0 ||
        fseek(f, 0, SEEK_SET) != 0)
    {
        perror(pdfpath);
        fclose(f);
        return 1;
    }
    pdf = (unsigned char *)malloc((size_t)pdfsize);
    if (!pdf || fread(pdf, 1, (size_t)pdfsize, f) != (size_t)pdfsize)
    {
        perror(pdfpath);
        free(pdf);
        fclose(f);
        return 1;
    }
    fclose(f);
    if (!find_jpeg_in_pdf(pdf, (size_t)pdfsize, &jpeg, &jpeglen))
    {
        free(pdf);
        return 1;
    }

    /* Check the JPEG structure against the layout of the input. */
    in = TIFFOpen(tiffpath, "r");
    if (!in)
    {
        free(pdf);
        return 1;
    }
    TIFFGetField(in, TIFFTAG_IMAGEWIDTH, &width);
    TIFFGetField(in, TIFFTAG_IMAGELENGTH, &height);
    TIFFGetField(in, TIFFTAG_BITSPERSAMPLE, &bps);
    TIFFGetField(in, TIFFTAG_SAMPLESPERPIXEL, &spp);
    TIFFGetField(in, TIFFTAG_PHOTOMETRIC, &photometric);
    TIFFGetField(in, TIFFTAG_PLANARCONFIG, &planar);
    TIFFGetFieldDefaulted(in, TIFFTAG_ROWSPERSTRIP, &rowsperstrip);
    if (rowsperstrip == 0 || rowsperstrip > height)
    {
        rowsperstrip = height;
    }
    strips = TIFFNumberOfStrips(in);
    if (!check_jpeg_structure(jpeg, jpeglen, strips,
                              photometric == PHOTOMETRIC_RGB))
    {
        TIFFClose(in);
        free(pdf);
        return 1;
    }

    /* Wrap the JPEG stream into a single-strip TIFF file and compare
     * the decoded pixels with the original. */
    tmp = TIFFOpen(tmppath, "w");
    if (!tmp)
    {
        TIFFClose(in);
        free(pdf);
        return 1;
    }
    TIFFSetField(tmp, TIFFTAG_IMAGEWIDTH, width);
    TIFFSetField(tmp, TIFFTAG_IMAGELENGTH, height);
    TIFFSetField(tmp, TIFFTAG_BITSPERSAMPLE, bps);
    TIFFSetField(tmp, TIFFTAG_SAMPLESPERPIXEL, spp);
    TIFFSetField(tmp, TIFFTAG_PHOTOMETRIC, photometric);
    TIFFSetField(tmp, TIFFTAG_PLANARCONFIG, planar);
    TIFFSetField(tmp, TIFFTAG_ROWSPERSTRIP, height);
    TIFFSetField(tmp, TIFFTAG_COMPRESSION, COMPRESSION_JPEG);
    if (photometric == PHOTOMETRIC_YCBCR)
    {
        TIFFGetFieldDefaulted(in, TIFFTAG_YCBCRSUBSAMPLING, &subsampling[0],
                              &subsampling[1]);
        TIFFSetField(tmp, TIFFTAG_YCBCRSUBSAMPLING, subsampling[0],
                     subsampling[1]);
    }
    if (TIFFWriteRawStrip(tmp, 0, (void *)jpeg, (tmsize_t)jpeglen) < 0)
    {
        TIFFClose(tmp);
        TIFFClose(in);
        free(pdf);
        return 1;
    }
    TIFFClose(tmp);
    free(pdf);

    expected = read_rgba(in, width, height);
    TIFFClose(in);
    if (!expected)
    {
        return 1;
    }

    tmp = TIFFOpen(tmppath, "r");
    if (!tmp)
    {
        _TIFFfree(expected);
        return 1;
    }
    actual = read_rgba(tmp, width, height);
    TIFFClose(tmp);
    if (actual)
    {
        if (memcmp(expected, actual, (size_t)width * height * 4) == 0)
        {
            status = 0;
        }
        else if (photometric == PHOTOMETRIC_YCBCR && strips > 1 &&
                 (subsampling[0] > 1 || subsampling[1] > 1))
        {
            /* The strips of a subsampled image are decoded as separate
             * JPEG images, so the chroma upsampling of the decoder
             * cannot interpolate across the strip boundaries, while in
             * the combined image written to the PDF it can.  Allow
             * small differences in the rows around each strip
             * boundary. */
            const unsigned char *pe = (const unsigned char *)expected;
            const unsigned char *pa = (const unsigned char *)actual;
            size_t off;
            status = 0;
            for (off = 0; off < (size_t)width * height * 4; off++)
            {
                int diff = abs((int)pe[off] - (int)pa[off]);
                uint32_t row = (uint32_t)(off / 4 / width);
                uint32_t dist = row % rowsperstrip;
                if (dist >= 2 && dist < rowsperstrip - 2)
                {
                    if (diff != 0)
                    {
                        fprintf(stderr,
                                "JPEG stream in %s decodes differently "
                                "from %s away from a strip boundary "
                                "(row %u)\n",
                                pdfpath, tiffpath, row);
                        status = 1;
                        break;
                    }
                }
                else if (diff > 64)
                {
                    fprintf(stderr,
                            "JPEG stream in %s decodes too differently "
                            "from %s at a strip boundary (row %u, "
                            "difference %d)\n",
                            pdfpath, tiffpath, row, diff);
                    status = 1;
                    break;
                }
            }
        }
        else
        {
            fprintf(stderr, "JPEG stream in %s decodes differently from %s\n",
                    pdfpath, tiffpath);
        }
        _TIFFfree(actual);
    }
    _TIFFfree(expected);
    return status;
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "gen-degenerate") == 0)
    {
        return gen_degenerate(argv[2]);
    }
    if (argc == 5 && strcmp(argv[1], "check") == 0)
    {
        return check(argv[2], argv[3], argv[4]);
    }
    fprintf(stderr,
            "usage: %s gen-degenerate out.tiff | check in.tiff in.pdf "
            "tmp.tiff\n",
            argv[0]);
    /* Skip when run without arguments as part of the plain test list;
     * the real work is driven by tiff2pdf-jpeg-passthrough.sh and
     * Tiff2PdfJpegPassthroughTest.cmake. */
    return 77;
}

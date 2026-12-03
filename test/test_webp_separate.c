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
 * Test that the WebP encoder refuses PlanarConfig=Separate, both for a new
 * file and when rewriting a strip of an existing separate-plane file opened
 * with "r+". (The WebP reader reports an error for such existing files but
 * still decodes them.) For the rewrite, check that the refusal comes from
 * TWebPSetupEncode, propagated by TWebPPreEncode, rather than from the
 * encoder's later state check.
 */

#include "tif_config.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#include "tiffio.h"

/* Errors reported through a handle opened with open_recording(). */
typedef struct
{
    int setup_encode_contig; /* TWebPSetupEncode contiguity errors */
    int not_initialized;     /* "not initialized for encoding" errors */
} error_record;

static int record_error(TIFF *tif, void *user_data, const char *module,
                        const char *fmt, va_list ap)
{
    error_record *rec = (error_record *)user_data;

    /*
     * Match the unexpanded format: -Wformat-nonliteral forbids vsnprintf,
     * and the messages matched have no conversions.
     */
    (void)tif;
    (void)ap;
    if (strstr(fmt, "requires data to be stored contiguously"))
    {
        /* Also reported by TWebPFixupTags when reading such a file. */
        if (module && strcmp(module, "TWebPSetupEncode") == 0)
        {
            rec->setup_encode_contig++;
        }
    }
    else
    {
        if (strstr(fmt, "not initialized for encoding"))
        {
            rec->not_initialized++;
        }
        fprintf(stderr, "error: %s: %s\n", module ? module : "(null)", fmt);
    }
    return 1;
}

static int ignore_message(TIFF *tif, void *user_data, const char *module,
                          const char *fmt, va_list ap)
{
    (void)tif;
    (void)user_data;
    (void)module;
    (void)fmt;
    (void)ap;
    return 1;
}

/* Open a file, recording its errors in *rec and discarding warnings. */
static TIFF *open_recording(const char *filename, const char *mode,
                            error_record *rec)
{
    TIFF *tif;
    TIFFOpenOptions *opts = TIFFOpenOptionsAlloc();
    if (!opts)
    {
        return NULL;
    }
    TIFFOpenOptionsSetErrorHandlerExtR(opts, record_error, rec);
    TIFFOpenOptionsSetWarningHandlerExtR(opts, ignore_message, NULL);
    tif = TIFFOpenExt(filename, mode, opts);
    TIFFOpenOptionsFree(opts);
    return tif;
}

static int set_fields(TIFF *tif, uint16_t planar)
{
    if (!TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 4) ||
        !TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 3) ||
        !TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8) ||
        !TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3) ||
        !TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB) ||
        !TIFFSetField(tif, TIFFTAG_PLANARCONFIG, planar) ||
        !TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_WEBP) ||
        !TIFFSetField(tif, TIFFTAG_WEBP_LOSSLESS, 1) ||
        !TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 3))
    {
        fprintf(stderr, "Setting the fields of %s failed\n", TIFFFileName(tif));
        return 0;
    }
    return 1;
}

/* Read strip 0 of an existing file opened "r+" and write it back. */
static tmsize_t read_then_write(const char *filename, tmsize_t expected_read,
                                error_record *rec)
{
    unsigned char buf[36];
    tmsize_t ret = -1;
    TIFF *tif = open_recording(filename, "r+", rec);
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
    {
        ret = TIFFWriteEncodedStrip(tif, 0, buf, expected_read);
    }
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
    error_record rec;
    TIFF *tif;
    int ret = 0;

    /* A new separate-plane file. */
    memset(&rec, 0, sizeof(rec));
    tif = open_recording(filename, "w", &rec);
    if (!tif)
    {
        fprintf(stderr, "Cannot create %s\n", filename);
        return 1;
    }
    if (!set_fields(tif, PLANARCONFIG_SEPARATE))
    {
        ret = 1;
    }
    else if (TIFFWriteEncodedStrip(tif, 0, pixels, 12) != -1)
    {
        fprintf(stderr, "Writing separate-plane WebP data was accepted\n");
        ret = 1;
    }
    else if (rec.setup_encode_contig == 0)
    {
        fprintf(stderr, "TWebPSetupEncode did not refuse separate-plane "
                        "data for a new file\n");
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
    if (!set_fields(tif, PLANARCONFIG_CONTIG))
    {
        ret = 1;
    }
    else if (TIFFWriteEncodedStrip(tif, 0, pixels, sizeof(pixels)) == -1)
    {
        fprintf(stderr, "Writing contiguous WebP data failed\n");
        ret = 1;
    }
    TIFFClose(tif);
    memset(&rec, 0, sizeof(rec));
    if (read_then_write(contig_filename, sizeof(pixels), &rec) !=
        sizeof(pixels))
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
    if (!set_fields(tif, PLANARCONFIG_SEPARATE))
    {
        ret = 1;
    }
    else
    {
        for (s = 0; s < 3; s++)
        {
            if (TIFFWriteRawStrip(tif, s, blob, blob_size) != blob_size)
            {
                fprintf(stderr, "Writing raw strip %u failed\n", s);
                ret = 1;
            }
        }
    }
    TIFFClose(tif);
    memset(&rec, 0, sizeof(rec));
    if (read_then_write(filename, 12, &rec) != -1)
    {
        fprintf(stderr, "Rewriting a separate-plane strip was accepted\n");
        ret = 1;
    }
    if (rec.setup_encode_contig == 0)
    {
        fprintf(stderr, "TWebPSetupEncode did not refuse rewriting a "
                        "separate-plane strip\n");
        ret = 1;
    }
    if (rec.not_initialized != 0)
    {
        fprintf(stderr, "Rewriting a separate-plane strip reached the "
                        "encoder without a successful setup\n");
        ret = 1;
    }

    unlink(filename);
    unlink(contig_filename);
    return ret;
}

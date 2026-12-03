/*
 * Copyright (c) 2026, LibTIFF Contributors
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software and related documentation, and (ii) the names of
 * the authors may not be used in any advertising or
 * publicity relating to the software without the specific, prior written
 * permission of the authors.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
 * WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 *
 * IN NO EVENT SHALL THE AUTHORS BE LIABLE FOR
 * ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
 * OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 * WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
 * LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
 * OF THIS SOFTWARE.
 */

/*
 * Tests for tif_dirwrite.c hardening.
 *
 * test_large_xresolution / test_tiny_xresolution: DoubleToRational boundary
 * paths (large-value and near-zero early returns).
 *
 * test_srational_large: DoubleToSrational large-value early return via a
 * custom TIFF_SRATIONAL field.
 *
 * The numerator and denominator written by each of these are checked by
 * parsing the IFD by hand: reading the tag back with TIFFGetField() is no
 * use, since a rational with a zero numerator or denominator is read as 0.
 *
 * test_custom_type_notype: white-box probe for TIFFWriteDirectorySec
 * rejection of a custom field with TIFF_NOTYPE.  It injects TIFF_NOTYPE into
 * a registered field's info pointer and checks that TIFFWriteCustomDirectory
 * returns failure without modifying the caller's offset.
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#include "tiffio.h"
#include "tiffiop.h"

#define OUTFILE "test_dirwrite_asserts_out.tif"

static TIFF *make_tiff(void)
{
    TIFF *tif = TIFFOpen(OUTFILE, "w");
    if (!tif)
    {
        fprintf(stderr, "Cannot create %s\n", OUTFILE);
        return NULL;
    }
    if (!TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, (uint32_t)1) ||
        !TIFFSetField(tif, TIFFTAG_IMAGELENGTH, (uint32_t)1) ||
        !TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, (uint16_t)8) ||
        !TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, (uint16_t)1) ||
        !TIFFSetField(tif, TIFFTAG_PLANARCONFIG, (uint16_t)PLANARCONFIG_CONTIG))
    {
        fprintf(stderr, "Cannot set the basic tags of %s\n", OUTFILE);
        TIFFClose(tif);
        return NULL;
    }
    return tif;
}

/* Decode a 16- or 32-bit value stored in the byte order of the file. */
static uint16_t get16(int big_endian, const unsigned char *p)
{
    return big_endian ? (uint16_t)((p[0] << 8) | p[1])
                      : (uint16_t)((p[1] << 8) | p[0]);
}

static uint32_t get32(int big_endian, const unsigned char *p)
{
    return big_endian ? ((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
                         (uint32_t)p[2] << 8 | (uint32_t)p[3])
                      : ((uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 |
                         (uint32_t)p[1] << 8 | (uint32_t)p[0]);
}

/* Find @p tag in the first IFD of the classic TIFF file @p path, check that
 * it holds a single value of @p type (TIFF_RATIONAL or TIFF_SRATIONAL), and
 * return the numerator and denominator words that follow its offset through
 * @p nump and @p denomp.  The file is parsed by hand so that the check sees
 * what was written, not what libtiff makes of it when reading.  Returns 0 on
 * success, 1 if the file cannot be parsed or the tag is not there. */
static int read_first_ifd_rational(const char *path, uint16_t tag,
                                   uint16_t type, uint32_t *nump,
                                   uint32_t *denomp)
{
    FILE *fp;
    unsigned char hdr[8];
    unsigned char entry[12];
    unsigned char buf[8];
    int big_endian;
    uint32_t offset;
    uint16_t nentries;
    uint16_t n;
    int ret = 1;

    fp = fopen(path, "rb");
    if (fp == NULL)
    {
        return 1;
    }
    if (fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr))
    {
        goto done;
    }
    if (hdr[0] == 'I' && hdr[1] == 'I')
    {
        big_endian = 0;
    }
    else if (hdr[0] == 'M' && hdr[1] == 'M')
    {
        big_endian = 1;
    }
    else
    {
        goto done;
    }
    if (get16(big_endian, hdr + 2) != 42) /* classic TIFF only */
    {
        goto done;
    }
    offset = get32(big_endian, hdr + 4);
    if (fseek(fp, (long)offset, SEEK_SET) != 0 || fread(buf, 1, 2, fp) != 2)
    {
        goto done;
    }
    nentries = get16(big_endian, buf);
    for (n = 0; n < nentries; n++)
    {
        if (fread(entry, 1, sizeof(entry), fp) != sizeof(entry))
        {
            goto done;
        }
        if (get16(big_endian, entry) != tag)
        {
            continue;
        }
        /* A single (S)RATIONAL is 8 bytes, so it never fits in the entry
         * and the last word is always an offset. */
        if (get16(big_endian, entry + 2) != type ||
            get32(big_endian, entry + 4) != 1)
        {
            goto done;
        }
        offset = get32(big_endian, entry + 8);
        if (fseek(fp, (long)offset, SEEK_SET) != 0 ||
            fread(buf, 1, sizeof(buf), fp) != sizeof(buf))
        {
            goto done;
        }
        *nump = get32(big_endian, buf);
        *denomp = get32(big_endian, buf + 4);
        ret = 0;
        goto done;
    }

done:
    fclose(fp);
    return ret;
}

/* Check that @p tag was written to OUTFILE as the rational @p num/@p denom.
 * Returns 0 if it was, 1 otherwise. */
static int check_rational(uint16_t tag, uint16_t type, uint32_t num,
                          uint32_t denom)
{
    uint32_t got_num = 0;
    uint32_t got_denom = 0;

    if (read_first_ifd_rational(OUTFILE, tag, type, &got_num, &got_denom))
    {
        fprintf(stderr, "Cannot find a single rational for tag %u in %s\n", tag,
                OUTFILE);
        return 1;
    }
    if (got_num != num || got_denom != denom)
    {
        fprintf(stderr,
                "Tag %u written as 0x%08" PRIX32 "/0x%08" PRIX32
                ", expected 0x%08" PRIX32 "/0x%08" PRIX32 "\n",
                tag, got_num, got_denom, num, denom);
        return 1;
    }
    return 0;
}

/* value > UINT32_MAX: hits large-value early return in DoubleToRational */
static int test_large_xresolution(void)
{
    TIFF *tif = make_tiff();
    if (!tif)
    {
        return 1;
    }
    if (!TIFFSetField(tif, TIFFTAG_XRESOLUTION, 1e14) ||
        !TIFFSetField(tif, TIFFTAG_YRESOLUTION, 1e14))
    {
        fprintf(stderr, "TIFFSetField failed for large resolution\n");
        TIFFClose(tif);
        return 1;
    }
    if (!TIFFWriteDirectory(tif))
    {
        fprintf(stderr, "TIFFWriteDirectory failed for large resolution\n");
        TIFFClose(tif);
        return 1;
    }
    TIFFClose(tif);
    /* Saturated to the largest numerator over a zero denominator. */
    return check_rational(TIFFTAG_XRESOLUTION, TIFF_RATIONAL, 0xFFFFFFFFU, 0) |
           check_rational(TIFFTAG_YRESOLUTION, TIFF_RATIONAL, 0xFFFFFFFFU, 0);
}

/* value near zero: hits the too-small early return in DoubleToRational */
static int test_tiny_xresolution(void)
{
    TIFF *tif = make_tiff();
    if (!tif)
    {
        return 1;
    }
    if (!TIFFSetField(tif, TIFFTAG_XRESOLUTION, 1e-20))
    {
        fprintf(stderr, "TIFFSetField failed for tiny resolution\n");
        TIFFClose(tif);
        return 1;
    }
    if (!TIFFWriteDirectory(tif))
    {
        fprintf(stderr, "TIFFWriteDirectory failed for tiny resolution\n");
        TIFFClose(tif);
        return 1;
    }
    TIFFClose(tif);
    /* Saturated to a zero numerator over the largest denominator. */
    return check_rational(TIFFTAG_XRESOLUTION, TIFF_RATIONAL, 0, 0xFFFFFFFFU);
}

/* value > INT32_MAX: hits large-value early return in DoubleToSrational */
static int test_srational_large(void)
{
    static const TIFFFieldInfo srfi = {65001,        1, 1, TIFF_SRATIONAL,
                                       FIELD_CUSTOM, 1, 0, "TestSRat"};
    TIFF *tif = make_tiff();
    if (!tif)
    {
        return 1;
    }
    if (TIFFMergeFieldInfo(tif, &srfi, 1) != 0)
    {
        fprintf(stderr, "TIFFMergeFieldInfo failed for SRATIONAL field\n");
        TIFFClose(tif);
        return 1;
    }
    if (!TIFFSetField(tif, (uint32_t)65001, (double)3e9))
    {
        fprintf(stderr, "TIFFSetField failed for large SRATIONAL\n");
        TIFFClose(tif);
        return 1;
    }
    if (!TIFFWriteDirectory(tif))
    {
        fprintf(stderr, "TIFFWriteDirectory failed for large SRATIONAL\n");
        TIFFClose(tif);
        return 1;
    }
    TIFFClose(tif);
    /* Saturated to the largest signed numerator over a zero denominator. */
    return check_rational(65001, TIFF_SRATIONAL, 0x7FFFFFFFU, 0);
}

/*
 * White-box probe: inject TIFF_NOTYPE into a registered custom field and
 * verify that TIFFWriteCustomDirectory returns failure (0) without touching
 * the caller's offset.  Based on the probe from MR !1043 review.
 */
static int test_custom_type_notype(void)
{
    static TIFFFieldInfo info = {65000,        1, 1, TIFF_LONG,
                                 FIELD_CUSTOM, 1, 0, "Probe"};
    TIFF *tif = TIFFOpen("test_dirwrite_notype_probe.tif", "w");
    if (!tif)
    {
        return 1;
    }
    if (TIFFMergeFieldInfo(tif, &info, 1) != 0 ||
        !TIFFSetField(tif, (uint32_t)65000, (uint32_t)7))
    {
        TIFFClose(tif);
        return 1;
    }
    const TIFFField *original = tif->tif_dir.td_customValues[0].info;
    TIFFField modified = *original;
    modified.field_type = TIFF_NOTYPE;
    tif->tif_dir.td_customValues[0].info = &modified;
    uint64_t offset = UINT64_MAX;
    int rc = TIFFWriteCustomDirectory(tif, &offset);
    tif->tif_dir.td_customValues[0].info = original;
    TIFFClose(tif);
    remove("test_dirwrite_notype_probe.tif");
    if (rc != 0 || offset != UINT64_MAX)
    {
        fprintf(stderr, "expected failure: return=%d offset=%" PRIu64 "\n", rc,
                offset);
        return 1;
    }
    return 0;
}

int main(void)
{
    int ret = 0;
    ret |= test_large_xresolution();
    ret |= test_tiny_xresolution();
    ret |= test_srational_large();
    ret |= test_custom_type_notype();
    unlink(OUTFILE);
    return ret;
}

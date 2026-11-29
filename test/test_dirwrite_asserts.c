/*
 * Tests for tif_dirwrite.c hardening.
 *
 * test_large_xresolution / test_tiny_xresolution: DoubleToRational boundary
 * paths (large-value and near-zero early returns).
 *
 * test_srational_large: DoubleToSrational large-value early return via a
 * custom TIFF_SRATIONAL field.
 *
 * test_custom_type_notype: white-box probe for _TIFFWriteDirectorySec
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
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, (uint32_t)1);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, (uint32_t)1);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, (uint16_t)8);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, (uint16_t)1);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, (uint16_t)PLANARCONFIG_CONTIG);
    return tif;
}

/* value > UINT32_MAX: hits large-value early return in DoubleToRational */
static int test_large_xresolution(void)
{
    TIFF *tif = make_tiff();
    if (!tif)
        return 1;
    TIFFSetField(tif, TIFFTAG_XRESOLUTION, 1e14);
    TIFFSetField(tif, TIFFTAG_YRESOLUTION, 1e14);
    if (!TIFFWriteDirectory(tif))
    {
        fprintf(stderr, "TIFFWriteDirectory failed for large resolution\n");
        TIFFClose(tif);
        return 1;
    }
    TIFFClose(tif);
    return 0;
}

/* value near zero: hits the too-small early return in DoubleToRational */
static int test_tiny_xresolution(void)
{
    TIFF *tif = make_tiff();
    if (!tif)
        return 1;
    TIFFSetField(tif, TIFFTAG_XRESOLUTION, 1e-20);
    if (!TIFFWriteDirectory(tif))
    {
        fprintf(stderr, "TIFFWriteDirectory failed for tiny resolution\n");
        TIFFClose(tif);
        return 1;
    }
    TIFFClose(tif);
    return 0;
}

/* value > INT32_MAX: hits large-value early return in DoubleToSrational */
static int test_srational_large(void)
{
    static const TIFFFieldInfo srfi = {65001,        1, 1, TIFF_SRATIONAL,
                                       FIELD_CUSTOM, 1, 0, "TestSRat"};
    TIFF *tif = make_tiff();
    if (!tif)
        return 1;
    if (TIFFMergeFieldInfo(tif, &srfi, 1) != 0)
    {
        fprintf(stderr, "TIFFMergeFieldInfo failed for SRATIONAL field\n");
        TIFFClose(tif);
        return 1;
    }
    TIFFSetField(tif, (uint32_t)65001, (double)3e9);
    if (!TIFFWriteDirectory(tif))
    {
        fprintf(stderr, "TIFFWriteDirectory failed for large SRATIONAL\n");
        TIFFClose(tif);
        return 1;
    }
    TIFFClose(tif);
    return 0;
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
        return 1;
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

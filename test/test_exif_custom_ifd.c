/*
 * Regression test for the custom-IFD default-field lookup in
 * TIFFReadCustomDirectory (libtiff !1023).
 *
 * When TIFFReadCustomDirectory() encounters a tag that is not in the
 * custom directory's field array, it now consults the default TIFF
 * field array before creating an anonymous field, but only for
 * FIELD_CUSTOM descriptors with a usable get/set convention and a
 * compatible on-disk type.
 *
 * Covers:
 *   - GPSIFD/EXIFIFD (FIELD_CUSTOM, TIFF_SETGET_UINT64) read from a
 *     directory that does not define them use the default scalar
 *     descriptor instead of an anonymous (count+pointer) field, in
 *     both ClassicTIFF (on-disk TIFF_LONG/TIFF_IFD vs declared
 *     TIFF_LONG8) and BigTIFF.
 *   - ColorMap and TransferFunction (TIFF_SETGET_OTHER) must NOT be
 *     pulled from the default field array: before the fix they would
 *     reach TIFFFetchNormalTag() and hit
 *     assert(fip->set_get_field_type != TIFF_SETGET_OTHER).
 *   - StripOffsets/StripByteCounts (TIFF_SETGET_UNDEFINED) and other
 *     non-FIELD_CUSTOM tags (ImageWidth, Compression, ...) keep the
 *     anonymous-field behaviour instead of being dropped, erroring,
 *     or triggering side effects such as TIFFSetCompressionScheme().
 */

#include "tif_config.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#include "tiffio.h"

#define FNAME "test_exif_custom_ifd.tif"

/* Check that a tag is present as an anonymous passcount field and can
 * be read with the (count, pointer) convention. */
static int check_anonymous_tag(TIFF *tif, uint32_t tag, const char *what)
{
    const TIFFField *fld = TIFFFieldWithTag(tif, tag);
    if (!fld)
    {
        fprintf(stderr, "%s: tag %u not registered\n", what, tag);
        return 1;
    }
    if (!TIFFFieldIsAnonymous(fld))
    {
        fprintf(stderr, "%s: tag %u not anonymous\n", what, tag);
        return 1;
    }
    if (!TIFFFieldPassCount(fld))
    {
        fprintf(stderr, "%s: tag %u not passcount\n", what, tag);
        return 1;
    }
    uint32_t count = 0;
    void *data = NULL;
    if (!TIFFGetField(tif, tag, &count, &data) || count == 0 || data == NULL)
    {
        fprintf(stderr, "%s: tag %u not readable as anonymous field\n", what,
                tag);
        return 1;
    }
    return 0;
}

/*
 * test_main_ifd_as_exif - write a palette ClassicTIFF and then read
 * IFD 0 as an Exif custom directory.  None of the main-IFD tags are in
 * the Exif field array, so every entry takes the default-field lookup
 * path:
 *   - ColorMap/TransferFunction are TIFF_SETGET_OTHER (assert abort
 *     in TIFFFetchNormalTag() if merged),
 *   - StripOffsets/StripByteCounts are TIFF_SETGET_UNDEFINED (read
 *     error if merged),
 *   - Compression is FIELD_COMPRESSION (would invoke
 *     TIFFSetCompressionScheme() if merged),
 *   - ImageWidth etc. are other non-custom field bits.
 * All of them must fall back to anonymous fields, as on master, and
 * the main IFD must still be readable afterwards.
 */
static int test_main_ifd_as_exif(void)
{
    TIFF *tif;
    uint64_t ifd0_off;

    tif = TIFFOpen(FNAME, "w");
    if (!tif)
    {
        return 1;
    }

    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 1);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_PALETTE);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);

    uint16_t cmap[3 * 256];
    memset(cmap, 0, sizeof(cmap));
    TIFFSetField(tif, TIFFTAG_COLORMAP, cmap, cmap + 256, cmap + 512);

    uint16_t tf[256];
    memset(tf, 0, sizeof(tf));
    TIFFSetField(tif, TIFFTAG_TRANSFERFUNCTION, tf);

    unsigned char pixel = 42;
    TIFFWriteEncodedStrip(tif, 0, &pixel, 1);
    TIFFWriteDirectory(tif);
    TIFFClose(tif);

    /* Re-open and read IFD 0 as if it were an Exif directory. */
    tif = TIFFOpen(FNAME, "r");
    if (!tif)
    {
        return 1;
    }

    ifd0_off = TIFFCurrentDirOffset(tif);

    /* Before the fix this would trigger:
     *   assert(fip->set_get_field_type != TIFF_SETGET_OTHER) */
    if (!TIFFReadEXIFDirectory(tif, ifd0_off))
    {
        fprintf(stderr, "P1: TIFFReadEXIFDirectory on IFD 0 failed\n");
        TIFFClose(tif);
        return 1;
    }

    int failures = 0;
    failures += check_anonymous_tag(tif, TIFFTAG_COLORMAP, "P1 (SETGET_OTHER)");
    failures +=
        check_anonymous_tag(tif, TIFFTAG_TRANSFERFUNCTION, "P1 (SETGET_OTHER)");
    failures +=
        check_anonymous_tag(tif, TIFFTAG_STRIPOFFSETS, "P1 (SETGET_UNDEFINED)");
    failures += check_anonymous_tag(tif, TIFFTAG_STRIPBYTECOUNTS,
                                    "P1 (SETGET_UNDEFINED)");
    failures +=
        check_anonymous_tag(tif, TIFFTAG_COMPRESSION, "P1 (FIELD_COMPRESSION)");
    failures += check_anonymous_tag(tif, TIFFTAG_IMAGEWIDTH,
                                    "P1 (FIELD_IMAGEDIMENSIONS)");

    /* The main IFD must still be readable after visiting it as a
     * custom directory. */
    if (!TIFFSetDirectory(tif, 0))
    {
        fprintf(stderr, "P1: TIFFSetDirectory(0) failed\n");
        failures++;
    }
    else
    {
        unsigned char read_pixel = 0;
        if (TIFFReadEncodedStrip(tif, 0, &read_pixel, 1) != 1 ||
            read_pixel != 42)
        {
            fprintf(stderr, "P1: main IFD strip not readable\n");
            failures++;
        }
    }

    TIFFClose(tif);
    unlink(FNAME);
    if (!failures)
    {
        fprintf(stderr, "P1 (non-custom default tags stay anonymous): PASS\n");
    }
    return failures ? 1 : 0;
}

/*
 * test_gpsifd_scalar - write a TIFF (ClassicTIFF mode "w" or BigTIFF
 * mode "w8") with GPSIFD and EXIFIFD in IFD 0, then read IFD 0 back as
 * an Exif custom directory.  Neither tag is in the Exif field array,
 * so both hit the default-field lookup.  In ClassicTIFF the tags are
 * stored on disk as TIFF_LONG/TIFF_IFD while the default field array
 * declares them TIFF_LONG8; the IFD-family type compatibility must
 * accept them.  Both must be registered with the default scalar
 * (TIFF_SETGET_UINT64, passcount=FALSE) convention, not as anonymous
 * passcount fields.
 */
static int test_gpsifd_scalar(const char *mode)
{
    TIFF *tif;
    uint64_t ifd0_off;
    uint64_t gps_off_write = 0;
    int ok;

    /* --- write a file with GPSIFD and EXIFIFD in IFD 0 --- */
    tif = TIFFOpen(FNAME, mode);
    if (!tif)
    {
        return 1;
    }

    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 1);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);

    /* Reserve space for GPSIFD and EXIFIFD in IFD 0. */
    TIFFSetField(tif, TIFFTAG_GPSIFD, (uint64_t)0);
    TIFFSetField(tif, TIFFTAG_EXIFIFD, (uint64_t)0);

    unsigned char pixel = 0;
    TIFFWriteEncodedStrip(tif, 0, &pixel, 1);
    TIFFWriteDirectory(tif);

    /* Create a GPS sub-IFD with a tag so it's not empty. */
    TIFFCreateGPSDirectory(tif);
    TIFFSetField(tif, GPSTAG_LATITUDEREF, "N");
    TIFFWriteCustomDirectory(tif, &gps_off_write);

    /* Go back to IFD 0 and update the offsets. */
    TIFFSetDirectory(tif, 0);
    TIFFSetField(tif, TIFFTAG_GPSIFD, gps_off_write);
    TIFFSetField(tif, TIFFTAG_EXIFIFD, gps_off_write);
    TIFFWriteDirectory(tif);
    TIFFClose(tif);

    /* --- read back: open and re-read IFD 0 as Exif directory --- */
    tif = TIFFOpen(FNAME, "r");
    if (!tif)
    {
        return 1;
    }

    /* Verify GPSIFD is readable from IFD 0 normally first. */
    uint64_t gps_off_read = 0;
    ok = TIFFGetField(tif, TIFFTAG_GPSIFD, &gps_off_read);
    if (!ok || gps_off_read != gps_off_write)
    {
        fprintf(stderr, "P2(%s): GPSIFD not readable from IFD 0\n", mode);
        TIFFClose(tif);
        return 1;
    }

    /* Now read IFD 0 as a custom (Exif) directory.  GPSIFD and
     * EXIFIFD are not in the Exif field array, so they hit the
     * FAILED_FII fallback.  With the fix, they use the default
     * definition (TIFF_SETGET_UINT64) and the IFD-family type check
     * accepts the ClassicTIFF on-disk type. */
    ifd0_off = TIFFCurrentDirOffset(tif);
    ok = TIFFReadEXIFDirectory(tif, ifd0_off);
    if (!ok)
    {
        fprintf(stderr, "P2(%s): TIFFReadEXIFDirectory on IFD 0 failed\n",
                mode);
        TIFFClose(tif);
        return 1;
    }

    int failures = 0;
    static const struct
    {
        uint32_t tag;
        const char *name;
    } ifd_tags[] = {
        {TIFFTAG_GPSIFD, "GPSIFD"},
        {TIFFTAG_EXIFIFD, "EXIFIFD"},
    };
    for (size_t i = 0; i < sizeof(ifd_tags) / sizeof(ifd_tags[0]); i++)
    {
        const TIFFField *fld = TIFFFieldWithTag(tif, ifd_tags[i].tag);
        if (!fld || TIFFFieldIsAnonymous(fld) || TIFFFieldPassCount(fld))
        {
            fprintf(stderr,
                    "P2(%s): %s not registered with default scalar "
                    "definition\n",
                    mode, ifd_tags[i].name);
            failures++;
            continue;
        }
        uint64_t off = 0;
        ok = TIFFGetField(tif, ifd_tags[i].tag, &off);
        if (!ok)
        {
            fprintf(stderr,
                    "P2(%s): %s not found after TIFFReadEXIFDirectory\n", mode,
                    ifd_tags[i].name);
            failures++;
        }
        else if (off != gps_off_write)
        {
            fprintf(stderr,
                    "P2(%s): %s mismatch: wrote %" PRIu64 ", read %" PRIu64
                    "\n",
                    mode, ifd_tags[i].name, gps_off_write, off);
            failures++;
        }
    }

    TIFFClose(tif);
    unlink(FNAME);
    if (!failures)
    {
        fprintf(stderr,
                "P2(%s) (IFD offset tags use scalar convention): "
                "PASS\n",
                mode);
    }
    return failures ? 1 : 0;
}

int main(void)
{
    int failures = 0;

    failures += test_main_ifd_as_exif();
    failures += test_gpsifd_scalar("w");  /* ClassicTIFF */
    failures += test_gpsifd_scalar("w8"); /* BigTIFF */

    return failures ? 1 : 0;
}

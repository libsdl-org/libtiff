/*
 * Copyright (c) 2026, Roger Leigh
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that the above copyright notice appear in all copies and that both that
 * copyright notice and this permission notice appear in supporting
 * documentation, and that the name of Roger Leigh not be used in advertising
 * or publicity pertaining to distribution of the software without specific,
 * written prior permission.  Roger Leigh makes no representations about the
 * suitability of this software for any purpose.  It is provided "as is"
 * without express or implied warranty.
 */

/*
 * Regression test for EXIF sub-IFD preservation in tiffcp (issue #793).
 *
 * tiffcp copies the EXIF IFD of each source directory to the output.  The
 * copy must be best-effort: EXIF content that cannot be reproduced (unknown
 * private tags, IFD-valued links such as the Interoperability IFD, the
 * MakerNote, or an unreadable EXIF directory) must be skipped with a
 * warning, not fail the whole copy, which would be a regression against
 * tiffcp without EXIF support.
 *
 * Cells:
 *  - roundtrip: a single page with standard EXIF tags; every tag must be
 *    copied, and the rewritten main IFD must reuse its reserved slot
 *    rather than orphaning a stale copy of itself (the main IFD must stay
 *    in front of the EXIF IFD that was written after it);
 *  - multi-page: the EXIF IFD of each page is copied to that page;
 *  - interop: an EXIF IFD holding an Interoperability IFD link (40965);
 *    the link must be dropped, the other tags copied;
 *  - unknown: a private tag (65000) in the EXIF IFD must be dropped, the
 *    other tags copied;
 *  - bad link, self link, zero entries, MakerNote only: EXIF IFDs that
 *    yield nothing copyable; the image must still be copied with no
 *    EXIFIFD tag, no empty EXIF directory and no bogus extra directory;
 *  - subchain: tiffcp -o into a SubIFD chain; the EXIF copy must restore
 *    the input position by offset so that the copy continues in the
 *    SubIFD chain, not in the main chain.
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/wait.h>
#endif

#include <tiffio.h>

#ifndef TIFFCP_PATH
#define TIFFCP_PATH "tiffcp"
#endif

#define SIZE 8
#define RAW_SIZE 4096

static int test_failed = 0;

static void check(int cond, const char *label, const char *what)
{
    if (!cond)
    {
        fprintf(stderr, "FAIL %s: %s\n", label, what);
        test_failed++;
    }
}

/*
 * Run tiffcp and return its exit status, or -1 if it could not be run or
 * did not exit normally.  The file names are fixed and need no quoting,
 * and no redirection is used, so that the command line is interpreted the
 * same way by a POSIX shell and by cmd.exe.
 */
static int run_tiffcp(const char *opt, const char *in, const char *out)
{
    char cmd[1024];
    int status;
    remove(out);
    snprintf(cmd, sizeof(cmd), "\"%s\" %s %s %s", TIFFCP_PATH, opt, in, out);
    status = system(cmd);
    if (status == -1)
    {
        return -1;
    }
#ifdef _WIN32
    return status;
#else
    if (!WIFEXITED(status))
    {
        return -1;
    }
    return WEXITSTATUS(status);
#endif
}

/* ------------------------------------------------------------------ */
/* Input written through the libtiff API with a well-formed EXIF IFD. */

static const char *page_datetime(int page)
{
    return page ? "2026:01:02 12:00:00" : "2026:01:01 12:00:00";
}

static float page_fnumber(int page) { return page ? 4.0f : 2.8f; }

static float page_distance(int page) { return page ? 2.5f : 1.5f; }

static uint16_t page_iso(int page) { return (uint16_t)(100 + 100 * page); }

static unsigned char page_pixel(int page)
{
    return (unsigned char)(0x11 * (page + 1));
}

static int write_exif_fields(TIFF *tif, int page)
{
    static const uint8_t exif_version[4] = {'0', '2', '3', '1'};
    uint16_t iso[2];

    iso[0] = page_iso(page);
    iso[1] = 400;
    if (!TIFFSetField(tif, EXIFTAG_EXIFVERSION, exif_version) ||
        !TIFFSetField(tif, EXIFTAG_DATETIMEORIGINAL, page_datetime(page)) ||
        !TIFFSetField(tif, EXIFTAG_FNUMBER, (double)page_fnumber(page)) ||
        !TIFFSetField(tif, EXIFTAG_ISOSPEEDRATINGS, (uint16_t)2, iso) ||
        !TIFFSetField(tif, EXIFTAG_PIXELXDIMENSION, (uint32_t)SIZE) ||
        !TIFFSetField(tif, EXIFTAG_SUBJECTDISTANCE,
                      (double)page_distance(page)))
    {
        return 0;
    }
    return 1;
}

static int write_image_page(TIFF *tif, int page)
{
    unsigned char row[SIZE];
    uint32_t y;

    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, SIZE);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, SIZE);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, SIZE);
    memset(row, page_pixel(page), sizeof(row));
    for (y = 0; y < SIZE; y++)
    {
        if (TIFFWriteScanline(tif, row, y, 0) < 0)
        {
            return 0;
        }
    }
    return 1;
}

static int write_api_input(const char *path, int npages)
{
    TIFF *tif = TIFFOpen(path, "w");
    int page;

    if (tif == NULL)
    {
        return 0;
    }
    for (page = 0; page < npages; page++)
    {
        if (!write_image_page(tif, page) || !TIFFWriteDirectory(tif))
        {
            TIFFClose(tif);
            return 0;
        }
    }
    for (page = 0; page < npages; page++)
    {
        uint64_t exif_offset = 0;

        if (TIFFCreateEXIFDirectory(tif) != 0 ||
            !write_exif_fields(tif, page) ||
            !TIFFWriteCustomDirectory(tif, &exif_offset) ||
            !TIFFSetDirectory(tif, (tdir_t)page) ||
            !TIFFSetField(tif, TIFFTAG_EXIFIFD, exif_offset) ||
            !TIFFWriteDirectory(tif))
        {
            TIFFClose(tif);
            return 0;
        }
    }
    TIFFClose(tif);
    return 1;
}

/* ------------------------------------------------------------ */
/* Raw little-endian classic TIFF fixtures with special EXIF.   */

struct raw_tag
{
    uint16_t tag;
    uint16_t type;
    uint32_t count;
    uint32_t value; /* inline value, little-endian */
};

static void put16(uint8_t *buf, uint32_t off, uint16_t v)
{
    buf[off] = (uint8_t)(v & 0xff);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *buf, uint32_t off, uint32_t v)
{
    buf[off] = (uint8_t)(v & 0xff);
    buf[off + 1] = (uint8_t)((v >> 8) & 0xff);
    buf[off + 2] = (uint8_t)((v >> 16) & 0xff);
    buf[off + 3] = (uint8_t)((v >> 24) & 0xff);
}

static void raw_ifd(uint8_t *buf, uint32_t off, const struct raw_tag *tags,
                    int n, uint32_t next)
{
    int i;

    put16(buf, off, (uint16_t)n);
    for (i = 0; i < n; i++)
    {
        uint32_t entry = off + 2 + 12 * (uint32_t)i;
        put16(buf, entry, tags[i].tag);
        put16(buf, entry + 2, tags[i].type);
        put32(buf, entry + 4, tags[i].count);
        put32(buf, entry + 8, tags[i].value);
    }
    put32(buf, off + 2 + 12 * (uint32_t)n, next);
}

/* A 1x1 8-bit grey image IFD; the single pixel lives at pixpos. */
static void raw_image_ifd(uint8_t *buf, uint32_t off, uint32_t pixpos,
                          uint8_t pixel, uint32_t next, uint32_t exif,
                          uint32_t subifd)
{
    struct raw_tag tags[12];
    int n = 0;

    tags[n].tag = 256, tags[n].type = 4, tags[n].count = 1, tags[n].value = 1;
    n++; /* ImageWidth */
    tags[n].tag = 257, tags[n].type = 4, tags[n].count = 1, tags[n].value = 1;
    n++; /* ImageLength */
    tags[n].tag = 258, tags[n].type = 3, tags[n].count = 1, tags[n].value = 8;
    n++; /* BitsPerSample */
    tags[n].tag = 259, tags[n].type = 3, tags[n].count = 1, tags[n].value = 1;
    n++; /* Compression */
    tags[n].tag = 262, tags[n].type = 3, tags[n].count = 1, tags[n].value = 1;
    n++; /* Photometric */
    tags[n].tag = 273, tags[n].type = 4, tags[n].count = 1,
    tags[n].value = pixpos;
    n++; /* StripOffsets */
    tags[n].tag = 277, tags[n].type = 3, tags[n].count = 1, tags[n].value = 1;
    n++; /* SamplesPerPixel */
    tags[n].tag = 278, tags[n].type = 4, tags[n].count = 1, tags[n].value = 1;
    n++; /* RowsPerStrip */
    tags[n].tag = 279, tags[n].type = 4, tags[n].count = 1, tags[n].value = 1;
    n++; /* StripByteCounts */
    tags[n].tag = 284, tags[n].type = 3, tags[n].count = 1, tags[n].value = 1;
    n++; /* PlanarConfig */
    if (subifd != 0)
    {
        tags[n].tag = 330, tags[n].type = 4, tags[n].count = 1,
        tags[n].value = subifd;
        n++; /* SubIFD */
    }
    if (exif != 0)
    {
        tags[n].tag = 34665, tags[n].type = 4, tags[n].count = 1,
        tags[n].value = exif;
        n++; /* ExifIFD */
    }
    buf[pixpos] = pixel;
    raw_ifd(buf, off, tags, n, next);
}

enum raw_kind
{
    RAW_INTEROP,
    RAW_UNKNOWN,
    RAW_BADLINK,
    RAW_SELFLINK,
    RAW_ZEROENTRY,
    RAW_MAKERNOTE,
    RAW_SUBCHAIN
};

#define RAW_EXIF_VERSION_VALUE                                                 \
    ((uint32_t)'0' | ((uint32_t)'2' << 8) | ((uint32_t)'3' << 16) |            \
     ((uint32_t)'1' << 24))

static int write_raw_fixture(const char *path, enum raw_kind kind)
{
    uint8_t buf[RAW_SIZE];
    FILE *f;

    memset(buf, 0, sizeof(buf));
    buf[0] = 'I';
    buf[1] = 'I';
    put16(buf, 2, 42);
    put32(buf, 4, 8);

    if (kind == RAW_SUBCHAIN)
    {
        /* Main chain: pixels 1, 20.  SubIFD chain at 400: pixels 10, 30,
         * with an EXIF IFD on the first SubIFD image. */
        raw_image_ifd(buf, 8, 3000, 1, 600, 0, 400);
        raw_image_ifd(buf, 400, 3001, 10, 1000, 800, 0);
        raw_image_ifd(buf, 600, 3002, 20, 0, 0, 0);
        raw_image_ifd(buf, 1000, 3003, 30, 0, 0, 0);
        {
            struct raw_tag exif[1];
            exif[0].tag = 36864, exif[0].type = 7, exif[0].count = 4,
            exif[0].value = RAW_EXIF_VERSION_VALUE; /* ExifVersion */
            raw_ifd(buf, 800, exif, 1, 0);
        }
    }
    else
    {
        uint32_t exif_link = 800;

        if (kind == RAW_BADLINK)
        {
            exif_link = 100000; /* beyond EOF */
        }
        else if (kind == RAW_SELFLINK)
        {
            exif_link = 8; /* points back at IFD0 */
        }
        raw_image_ifd(buf, 8, 3000, 42, 0, exif_link, 0);
        switch (kind)
        {
            case RAW_INTEROP:
            {
                struct raw_tag exif[2];
                struct raw_tag interop[1];
                exif[0].tag = 36864, exif[0].type = 7, exif[0].count = 4,
                exif[0].value = RAW_EXIF_VERSION_VALUE;
                exif[1].tag = 40965, exif[1].type = 4, exif[1].count = 1,
                exif[1].value = 1200; /* InteroperabilityIFD */
                raw_ifd(buf, 800, exif, 2, 0);
                interop[0].tag = 1, interop[0].type = 2, interop[0].count = 4,
                interop[0].value = (uint32_t)'R' | ((uint32_t)'9' << 8) |
                                   ((uint32_t)'8' << 16);
                raw_ifd(buf, 1200, interop, 1, 0);
                break;
            }
            case RAW_UNKNOWN:
            {
                struct raw_tag exif[2];
                exif[0].tag = 36864, exif[0].type = 7, exif[0].count = 4,
                exif[0].value = RAW_EXIF_VERSION_VALUE;
                exif[1].tag = 65000, exif[1].type = 3, exif[1].count = 1,
                exif[1].value = 77; /* private tag */
                raw_ifd(buf, 800, exif, 2, 0);
                break;
            }
            case RAW_ZEROENTRY:
                raw_ifd(buf, 800, NULL, 0, 0);
                break;
            case RAW_MAKERNOTE:
            {
                struct raw_tag exif[1];
                exif[0].tag = 37500, exif[0].type = 7, exif[0].count = 4,
                exif[0].value = (uint32_t)'A' | ((uint32_t)'B' << 8) |
                                ((uint32_t)'C' << 16) | ((uint32_t)'D' << 24);
                raw_ifd(buf, 800, exif, 1, 0);
                break;
            }
            case RAW_BADLINK:
            case RAW_SELFLINK:
            case RAW_SUBCHAIN:
            default:
                break;
        }
    }

    f = fopen(path, "wb");
    if (f == NULL)
    {
        return 0;
    }
    if (fwrite(buf, 1, sizeof(buf), f) != sizeof(buf))
    {
        fclose(f);
        return 0;
    }
    fclose(f);
    return 1;
}

/* ------------------------------------------------------------ */
/* Output checks.                                               */

static int count_dirs(const char *path)
{
    TIFF *tif = TIFFOpen(path, "r");
    int n;

    if (tif == NULL)
    {
        return -1;
    }
    n = (int)TIFFNumberOfDirectories(tif);
    TIFFClose(tif);
    return n;
}

static int read_pixel(const char *path, tdir_t dir, unsigned char *pixel)
{
    TIFF *tif = TIFFOpen(path, "r");
    unsigned char row[SIZE];
    int ok = 0;

    if (tif == NULL)
    {
        return 0;
    }
    memset(row, 0, sizeof(row));
    if (TIFFSetDirectory(tif, dir) && TIFFReadScanline(tif, row, 0, 0) >= 0)
    {
        *pixel = row[0];
        ok = 1;
    }
    TIFFClose(tif);
    return ok;
}

static int exif_has_tag(TIFF *tif, uint32_t tag)
{
    int i, n = TIFFGetTagListCount(tif);

    for (i = 0; i < n; i++)
    {
        if (TIFFGetTagListEntry(tif, i) == tag)
        {
            return 1;
        }
    }
    return 0;
}

/* Check the EXIF content written by write_api_input() for one page. */
static void check_api_exif(TIFF *tif, const char *label, int page)
{
    uint8_t *version = NULL;
    char *datetime = NULL;
    float fnumber = 0.0f, distance = 0.0f, diff;
    uint16_t iso_count = 0;
    uint16_t *iso = NULL;
    uint32_t xdim = 0;

    check(TIFFGetField(tif, EXIFTAG_EXIFVERSION, &version) && version &&
              memcmp(version, "0231", 4) == 0,
          label, "ExifVersion was not copied");
    check(TIFFGetField(tif, EXIFTAG_DATETIMEORIGINAL, &datetime) && datetime &&
              strcmp(datetime, page_datetime(page)) == 0,
          label, "DateTimeOriginal was not copied");
    diff = 1.0f;
    if (TIFFGetField(tif, EXIFTAG_FNUMBER, &fnumber))
    {
        diff = fnumber - page_fnumber(page);
        if (diff < 0.0f)
        {
            diff = -diff;
        }
    }
    check(diff < 0.01f, label, "FNumber was not copied");
    check(TIFFGetField(tif, EXIFTAG_ISOSPEEDRATINGS, &iso_count, &iso) &&
              iso_count == 2 && iso != NULL && iso[0] == page_iso(page) &&
              iso[1] == 400,
          label, "ISOSpeedRatings was not copied");
    check(TIFFGetField(tif, EXIFTAG_PIXELXDIMENSION, &xdim) && xdim == SIZE,
          label, "PixelXDimension was not copied");
    diff = 1.0f;
    if (TIFFGetField(tif, EXIFTAG_SUBJECTDISTANCE, &distance))
    {
        diff = distance - page_distance(page);
        if (diff < 0.0f)
        {
            diff = -diff;
        }
    }
    check(diff < 0.01f, label, "SubjectDistance was not copied");
}

/*
 * Open the EXIF directory of page dir.  On success the handle is
 * positioned inside the EXIF directory.  main_offset and exif_offset
 * receive the file offsets of the main and EXIF IFDs.
 */
static TIFF *open_exif(const char *path, tdir_t dir, uint64_t *main_offset,
                       uint64_t *exif_offset)
{
    TIFF *tif = TIFFOpen(path, "r");
    uint64_t offset = 0;

    if (tif == NULL)
    {
        return NULL;
    }
    if (!TIFFSetDirectory(tif, dir))
    {
        TIFFClose(tif);
        return NULL;
    }
    if (main_offset != NULL)
    {
        *main_offset = TIFFCurrentDirOffset(tif);
    }
    if (!TIFFGetField(tif, TIFFTAG_EXIFIFD, &offset) ||
        !TIFFReadEXIFDirectory(tif, offset))
    {
        TIFFClose(tif);
        return NULL;
    }
    if (exif_offset != NULL)
    {
        *exif_offset = offset;
    }
    return tif;
}

/* The output page must have no EXIFIFD tag at all. */
static void check_no_exif(const char *path, const char *label)
{
    TIFF *tif = TIFFOpen(path, "r");
    uint64_t offset = 0;

    if (tif == NULL)
    {
        check(0, label, "can not open tiffcp output");
        return;
    }
    check(!TIFFGetField(tif, TIFFTAG_EXIFIFD, &offset), label,
          "output still has an EXIFIFD tag");
    TIFFClose(tif);
}

/* ------------------------------------------------------------ */
/* Test cases.                                                  */

static const char *in_file = "test_tiffcp_exif_in.tif";
static const char *out_file = "test_tiffcp_exif_out.tif";

static void test_roundtrip(void)
{
    const char *label = "roundtrip";
    uint64_t main_offset = 0, exif_offset = 0;
    unsigned char pixel = 0;
    TIFF *tif;

    if (!write_api_input(in_file, 1))
    {
        check(0, label, "can not write input");
        return;
    }
    check(run_tiffcp("", in_file, out_file) == 0, label, "tiffcp failed");
    check(count_dirs(out_file) == 1, label,
          "output does not have exactly one directory");
    check(read_pixel(out_file, 0, &pixel) && pixel == page_pixel(0), label,
          "pixel data was not copied");
    tif = open_exif(out_file, 0, &main_offset, &exif_offset);
    if (tif == NULL)
    {
        check(0, label, "output has no readable EXIF directory");
        return;
    }
    check_api_exif(tif, label, 0);
    TIFFClose(tif);
    /* The main IFD is written before the EXIF IFD and is then rewritten
     * with the final EXIFIFD value.  The rewrite must reuse the space
     * reserved for it instead of appending a second copy of the main IFD
     * behind the EXIF IFD and orphaning the first copy. */
    check(main_offset < exif_offset, label,
          "main IFD was rewritten behind the EXIF IFD (orphaned IFD)");
}

static void test_multipage(void)
{
    const char *label = "multi-page";
    int page;

    if (!write_api_input(in_file, 2))
    {
        check(0, label, "can not write input");
        return;
    }
    check(run_tiffcp("", in_file, out_file) == 0, label, "tiffcp failed");
    check(count_dirs(out_file) == 2, label,
          "output does not have exactly two directories");
    for (page = 0; page < 2; page++)
    {
        uint64_t main_offset = 0, exif_offset = 0;
        unsigned char pixel = 0;
        TIFF *tif;

        check(read_pixel(out_file, (tdir_t)page, &pixel) &&
                  pixel == page_pixel(page),
              label, "pixel data was not copied");
        tif = open_exif(out_file, (tdir_t)page, &main_offset, &exif_offset);
        if (tif == NULL)
        {
            check(0, label, "output page has no readable EXIF directory");
            continue;
        }
        check_api_exif(tif, label, page);
        TIFFClose(tif);
        check(main_offset < exif_offset, label,
              "main IFD was rewritten behind the EXIF IFD (orphaned IFD)");
    }
}

static void test_interop(void)
{
    const char *label = "interop link";
    uint8_t *version = NULL;
    TIFF *tif;

    if (!write_raw_fixture(in_file, RAW_INTEROP))
    {
        check(0, label, "can not write input");
        return;
    }
    check(run_tiffcp("", in_file, out_file) == 0, label,
          "tiffcp failed on an EXIF IFD with an Interoperability link");
    check(count_dirs(out_file) == 1, label,
          "output does not have exactly one directory");
    tif = open_exif(out_file, 0, NULL, NULL);
    if (tif == NULL)
    {
        check(0, label, "output has no readable EXIF directory");
        return;
    }
    check(TIFFGetField(tif, EXIFTAG_EXIFVERSION, &version) && version &&
              memcmp(version, "0231", 4) == 0,
          label, "ExifVersion was not copied");
    check(!exif_has_tag(tif, 40965), label,
          "stale Interoperability IFD link was copied");
    TIFFClose(tif);
}

static void test_unknown_tag(void)
{
    const char *label = "unknown tag";
    uint8_t *version = NULL;
    TIFF *tif;

    if (!write_raw_fixture(in_file, RAW_UNKNOWN))
    {
        check(0, label, "can not write input");
        return;
    }
    check(run_tiffcp("", in_file, out_file) == 0, label,
          "tiffcp failed on an EXIF IFD with a private tag");
    check(count_dirs(out_file) == 1, label,
          "output does not have exactly one directory");
    tif = open_exif(out_file, 0, NULL, NULL);
    if (tif == NULL)
    {
        check(0, label, "output has no readable EXIF directory");
        return;
    }
    check(TIFFGetField(tif, EXIFTAG_EXIFVERSION, &version) && version &&
              memcmp(version, "0231", 4) == 0,
          label, "ExifVersion was not copied");
    check(!exif_has_tag(tif, 65000), label, "private tag was copied");
    TIFFClose(tif);
}

/* EXIF IFDs with nothing copyable: the image must be copied without an
 * EXIFIFD tag, with no empty EXIF directory and no bogus extra page. */
static void test_nothing_copyable(const char *label, enum raw_kind kind)
{
    unsigned char pixel = 0;

    if (!write_raw_fixture(in_file, kind))
    {
        check(0, label, "can not write input");
        return;
    }
    check(run_tiffcp("", in_file, out_file) == 0, label, "tiffcp failed");
    check(count_dirs(out_file) == 1, label,
          "output does not have exactly one directory");
    check(read_pixel(out_file, 0, &pixel) && pixel == 42, label,
          "pixel data was not copied");
    check_no_exif(out_file, label);
}

static void test_subchain(void)
{
    const char *label = "-o SubIFD chain";
    uint8_t *version = NULL;
    unsigned char pixel = 0;
    TIFF *tif;

    if (!write_raw_fixture(in_file, RAW_SUBCHAIN))
    {
        check(0, label, "can not write input");
        return;
    }
    check(run_tiffcp("-o 400", in_file, out_file) == 0, label, "tiffcp failed");
    check(count_dirs(out_file) == 2, label,
          "output does not have exactly two directories");
    check(read_pixel(out_file, 0, &pixel) && pixel == 10, label,
          "first SubIFD chain image was not copied");
    check(read_pixel(out_file, 1, &pixel) && pixel == 30, label,
          "copy did not continue in the SubIFD chain");
    tif = open_exif(out_file, 0, NULL, NULL);
    if (tif == NULL)
    {
        check(0, label, "output has no readable EXIF directory");
        return;
    }
    check(TIFFGetField(tif, EXIFTAG_EXIFVERSION, &version) && version &&
              memcmp(version, "0231", 4) == 0,
          label, "ExifVersion was not copied");
    TIFFClose(tif);
}

int main(void)
{
    int failed_before = 0;
    static const struct
    {
        const char *label;
        enum raw_kind kind;
    } nothing_copyable[] = {
        {"bad EXIF link", RAW_BADLINK},
        {"self EXIF link", RAW_SELFLINK},
        {"zero-entry EXIF", RAW_ZEROENTRY},
        {"MakerNote-only EXIF", RAW_MAKERNOTE},
    };
    size_t i;

    test_roundtrip();
    if (test_failed == failed_before)
    {
        printf("PASS: roundtrip\n");
    }
    failed_before = test_failed;
    test_multipage();
    if (test_failed == failed_before)
    {
        printf("PASS: multi-page\n");
    }
    failed_before = test_failed;
    test_interop();
    if (test_failed == failed_before)
    {
        printf("PASS: interop link\n");
    }
    failed_before = test_failed;
    test_unknown_tag();
    if (test_failed == failed_before)
    {
        printf("PASS: unknown tag\n");
    }
    failed_before = test_failed;
    for (i = 0; i < sizeof(nothing_copyable) / sizeof(nothing_copyable[0]); i++)
    {
        test_nothing_copyable(nothing_copyable[i].label,
                              nothing_copyable[i].kind);
        if (test_failed == failed_before)
        {
            printf("PASS: %s\n", nothing_copyable[i].label);
        }
        failed_before = test_failed;
    }
    test_subchain();
    if (test_failed == failed_before)
    {
        printf("PASS: -o SubIFD chain\n");
    }

    remove(in_file);
    remove(out_file);
    return test_failed ? 1 : 0;
}

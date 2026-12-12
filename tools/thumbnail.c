/*
 * Copyright (c) 1994-1997 Sam Leffler
 * Copyright (c) 1994-1997 Silicon Graphics, Inc.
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

#include "libport.h"
#include "tif_config.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#include "tiff_tools.h"
#include "tiffio.h"
#include "tiffiop.h"

#ifndef EXIT_SUCCESS
#define EXIT_SUCCESS 0
#endif
#ifndef EXIT_FAILURE
#define EXIT_FAILURE 1
#endif

#define streq(a, b) (strcmp(a, b) == 0)

#ifndef TIFFhowmany8
#define TIFFhowmany8(x)                                                        \
    ((int)((((x) & 0x07) ? ((uint32_t)(x) >> 3) + 1 : (uint32_t)(x) >> 3)))
#endif

typedef enum
{
    EXP50,
    EXP60,
    EXP70,
    EXP80,
    EXP90,
    EXP,
    LINEAR
} Contrast;

static uint32_t tnw = 216;         /* thumbnail width */
static uint32_t tnh = 274;         /* thumbnail height */
static Contrast contrast = LINEAR; /* current contrast */
static uint8_t *thumbnail;

static int cpIFD(TIFF *, TIFF *);
static int generateThumbnail(TIFF *, TIFF *);
static void initScale(void);
static void usage(int code) TIFF_ATTRIBUTE((__noreturn__));

#if !HAVE_DECL_OPTARG
extern char *optarg;
extern int optind;
#endif

int main(int argc, char *argv[])
{
    TIFF *in;
    TIFF *out;
    int outremovable;
    int c;
    long v;

    while ((c = getopt(argc, argv, "w:h:c:")) != -1)
    {
        switch (c)
        {
            case 'w':
                v = strtol(optarg, NULL, 0);
                if (v <= 0)
                {
                    usage(EXIT_FAILURE);
                }
                tnw = (uint32_t)v;
                break;
            case 'h':
                v = strtol(optarg, NULL, 0);
                if (v <= 0)
                {
                    usage(EXIT_FAILURE);
                }
                tnh = (uint32_t)v;
                break;
            case 'c':
                if (streq(optarg, "exp50"))
                {
                    contrast = EXP50;
                }
                else if (streq(optarg, "exp60"))
                {
                    contrast = EXP60;
                }
                else if (streq(optarg, "exp70"))
                {
                    contrast = EXP70;
                }
                else if (streq(optarg, "exp80"))
                {
                    contrast = EXP80;
                }
                else if (streq(optarg, "exp90"))
                {
                    contrast = EXP90;
                }
                else if (streq(optarg, "exp"))
                {
                    contrast = EXP;
                }
                else if (streq(optarg, "linear"))
                {
                    contrast = LINEAR;
                }
                else
                {
                    usage(EXIT_FAILURE);
                }
                break;
            default:
                usage(EXIT_FAILURE);
        }
    }
    if (argc - optind != 2)
    {
        usage(EXIT_FAILURE);
    }

    uint32_t thumbsize =
        _TIFFMultiply32(NULL, tnw, tnh, "allocating thumbnail buffer");
    if (thumbsize == 0)
    {
        /* _TIFFMultiply32() has reported the overflow. */
        return EXIT_FAILURE;
    }

    in = TIFFOpen(argv[optind], "r");
    if (in == NULL)
    {
        return EXIT_FAILURE;
    }
    outremovable = TIFFToolsOutputRemovable(argv[optind + 1], 0);
    out = TIFFOpen(argv[optind + 1], "w");
    if (out == NULL)
    {
        TIFFClose(in);
        return EXIT_FAILURE;
    }

    thumbnail = (uint8_t *)_TIFFmalloc(thumbsize);
    if (!thumbnail)
    {
        TIFFError(TIFFFileName(in),
                  "Can't allocate space for thumbnail buffer.");
        TIFFClose(in);
        TIFFClose(out);
        if (outremovable)
        {
            (void)remove(argv[optind + 1]);
        }
        return EXIT_FAILURE;
    }

    if (in != NULL)
    {
        initScale();
        do
        {
            if (!generateThumbnail(in, out))
            {
                goto bad;
            }
            if (!cpIFD(in, out) || !TIFFWriteDirectory(out))
            {
                goto bad;
            }
        } while (TIFFReadDirectory(in));
        TIFFClose(in);
    }
    TIFFClose(out);
    _TIFFfree(thumbnail);
    return EXIT_SUCCESS;
bad:
    TIFFClose(in);
    TIFFClose(out);
    if (outremovable)
    {
        (void)remove(argv[optind + 1]);
    }
    _TIFFfree(thumbnail);
    return EXIT_FAILURE;
}

#define CopyField(tag, v)                                                      \
    if (TIFFGetField(in, tag, &(v)))                                           \
    TIFFSetField(out, tag, v)
#define CopyFieldFloat(tag, v)                                                 \
    if (TIFFGetField(in, tag, &(v)))                                           \
    TIFFSetField(out, tag, (double)(v))
#define CopyField2(tag, v1, v2)                                                \
    if (TIFFGetField(in, tag, &(v1), &(v2)))                                   \
    TIFFSetField(out, tag, v1, v2)
#define CopyField4(tag, v1, v2, v3, v4)                                        \
    if (TIFFGetField(in, tag, &(v1), &(v2), &(v3), &(v4)))                     \
    TIFFSetField(out, tag, v1, v2, v3, v4)

static void cpTag(TIFF *in, TIFF *out, uint16_t tag, uint16_t count,
                  TIFFDataType type)
{
    switch (type)
    {
        case TIFF_SHORT:
            if (count == 1)
            {
                uint16_t shortv;
                CopyField(tag, shortv);
            }
            else if (count == 2)
            {
                uint16_t shortv1, shortv2;
                CopyField2(tag, shortv1, shortv2);
            }
            else if (count == 4)
            {
                /* TIFFGetField() sets one or three of these. */
                uint16_t *tr = NULL, *tg = NULL, *tb = NULL, *ta = NULL;
                CopyField4(tag, tr, tg, tb, ta);
            }
            else if (count == (uint16_t)-1)
            {
                uint16_t shortv1;
                uint16_t *shortav;
                CopyField2(tag, shortv1, shortav);
            }
            break;
        case TIFF_LONG:
        {
            uint32_t longv;
            CopyField(tag, longv);
        }
        break;
        case TIFF_LONG8:
        {
            uint64_t longv8;
            CopyField(tag, longv8);
        }
        break;
        case TIFF_SLONG8:
        {
            int64_t longv8;
            CopyField(tag, longv8);
        }
        break;
        case TIFF_RATIONAL:
            if (count == 1)
            {
                float floatv;
                CopyFieldFloat(tag, floatv);
            }
            else if (count == (uint16_t)-1)
            {
                float *floatav;
                CopyField(tag, floatav);
            }
            break;
        case TIFF_ASCII:
        {
            char *stringv;
            CopyField(tag, stringv);
        }
        break;
        case TIFF_DOUBLE:
            if (count == 1)
            {
                double doublev;
                CopyField(tag, doublev);
            }
            else if (count == (uint16_t)-1)
            {
                double *doubleav;
                CopyField(tag, doubleav);
            }
            break;
        case TIFF_IFD8:
        {
            toff_t ifd8;
            CopyField(tag, ifd8);
        }
        break;
        case TIFF_NOTYPE:
        case TIFF_BYTE:
        case TIFF_SBYTE:
        case TIFF_UNDEFINED:
        case TIFF_SSHORT:
        case TIFF_SLONG:
        case TIFF_SRATIONAL:
        case TIFF_FLOAT:
        case TIFF_IFD:
        default:
            TIFFError(TIFFFileName(in),
                      "Data type %u is not supported, tag %d skipped.", type,
                      tag);
    }
}

#undef CopyField4
#undef CopyField3
#undef CopyField2
#undef CopyField

static const struct cpTag
{
    uint16_t tag;
    uint16_t count;
    TIFFDataType type;
} tags[] = {
    {TIFFTAG_IMAGEWIDTH, 1, TIFF_LONG},
    {TIFFTAG_IMAGELENGTH, 1, TIFF_LONG},
    {TIFFTAG_BITSPERSAMPLE, 1, TIFF_SHORT},
    {TIFFTAG_COMPRESSION, 1, TIFF_SHORT},
    {TIFFTAG_FILLORDER, 1, TIFF_SHORT},
    {TIFFTAG_SAMPLESPERPIXEL, 1, TIFF_SHORT},
    {TIFFTAG_ROWSPERSTRIP, 1, TIFF_LONG},
    {TIFFTAG_PLANARCONFIG, 1, TIFF_SHORT},
    {TIFFTAG_GROUP3OPTIONS, 1, TIFF_LONG},
    {TIFFTAG_SUBFILETYPE, 1, TIFF_LONG},
    {TIFFTAG_PHOTOMETRIC, 1, TIFF_SHORT},
    {TIFFTAG_THRESHHOLDING, 1, TIFF_SHORT},
    {TIFFTAG_DOCUMENTNAME, 1, TIFF_ASCII},
    {TIFFTAG_IMAGEDESCRIPTION, 1, TIFF_ASCII},
    {TIFFTAG_MAKE, 1, TIFF_ASCII},
    {TIFFTAG_MODEL, 1, TIFF_ASCII},
    {TIFFTAG_ORIENTATION, 1, TIFF_SHORT},
    {TIFFTAG_MINSAMPLEVALUE, 1, TIFF_SHORT},
    {TIFFTAG_MAXSAMPLEVALUE, 1, TIFF_SHORT},
    {TIFFTAG_XRESOLUTION, 1, TIFF_RATIONAL},
    {TIFFTAG_YRESOLUTION, 1, TIFF_RATIONAL},
    {TIFFTAG_PAGENAME, 1, TIFF_ASCII},
    {TIFFTAG_XPOSITION, 1, TIFF_RATIONAL},
    {TIFFTAG_YPOSITION, 1, TIFF_RATIONAL},
    {TIFFTAG_GROUP4OPTIONS, 1, TIFF_LONG},
    {TIFFTAG_RESOLUTIONUNIT, 1, TIFF_SHORT},
    {TIFFTAG_PAGENUMBER, 2, TIFF_SHORT},
    {TIFFTAG_SOFTWARE, 1, TIFF_ASCII},
    {TIFFTAG_DATETIME, 1, TIFF_ASCII},
    {TIFFTAG_ARTIST, 1, TIFF_ASCII},
    {TIFFTAG_HOSTCOMPUTER, 1, TIFF_ASCII},
    {TIFFTAG_WHITEPOINT, 2, TIFF_RATIONAL},
    {TIFFTAG_PRIMARYCHROMATICITIES, (uint16_t)-1, TIFF_RATIONAL},
    {TIFFTAG_HALFTONEHINTS, 2, TIFF_SHORT},
    {TIFFTAG_BADFAXLINES, 1, TIFF_LONG},
    {TIFFTAG_CLEANFAXDATA, 1, TIFF_SHORT},
    {TIFFTAG_CONSECUTIVEBADFAXLINES, 1, TIFF_LONG},
    {TIFFTAG_INKSET, 1, TIFF_SHORT},
    /*{ TIFFTAG_INKNAMES,			1, TIFF_ASCII },*/ /* Needs much
                                                                      more
                                                                      complicated
                                                                      logic. See
                                                                      tiffcp */
    {TIFFTAG_DOTRANGE, 2, TIFF_SHORT},
    {TIFFTAG_TARGETPRINTER, 1, TIFF_ASCII},
    {TIFFTAG_SAMPLEFORMAT, 1, TIFF_SHORT},
    {TIFFTAG_YCBCRCOEFFICIENTS, (uint16_t)-1, TIFF_RATIONAL},
    {TIFFTAG_YCBCRSUBSAMPLING, 2, TIFF_SHORT},
    {TIFFTAG_YCBCRPOSITIONING, 1, TIFF_SHORT},
    {TIFFTAG_REFERENCEBLACKWHITE, (uint16_t)-1, TIFF_RATIONAL},
    {TIFFTAG_EXTRASAMPLES, (uint16_t)-1, TIFF_SHORT},
};
#define NTAGS (sizeof(tags) / sizeof(tags[0]))

static void cpTags(TIFF *in, TIFF *out)
{
    const struct cpTag *p;
    for (p = tags; p < &tags[NTAGS]; p++)
    {
        /* Horrible: but TIFFGetField() expects 2 arguments to be passed */
        /* if we request a tag that is defined in a codec, but that codec */
        /* isn't used */
        if (p->tag == TIFFTAG_GROUP3OPTIONS)
        {
            uint16_t compression;
            if (!TIFFGetField(in, TIFFTAG_COMPRESSION, &compression) ||
                compression != COMPRESSION_CCITTFAX3)
            {
                continue;
            }
        }
        if (p->tag == TIFFTAG_GROUP4OPTIONS)
        {
            uint16_t compression;
            if (!TIFFGetField(in, TIFFTAG_COMPRESSION, &compression) ||
                compression != COMPRESSION_CCITTFAX4)
            {
                continue;
            }
        }
        cpTag(in, out, p->tag, p->count, p->type);
    }
}
#undef NTAGS

static int cpStrips(TIFF *in, TIFF *out)
{
    tsize_t bufsize = TIFFStripSize(in);
    unsigned char *buf = (unsigned char *)_TIFFmalloc(bufsize);

    if (buf)
    {
        tstrip_t s, ns = TIFFNumberOfStrips(in);
        uint64_t *bytecounts;

        if (!TIFFGetField(in, TIFFTAG_STRIPBYTECOUNTS, &bytecounts))
        {
            TIFFError(TIFFFileName(in), "Strip byte counts are missing.");
            _TIFFfree(buf);
            return 0;
        }
        for (s = 0; s < ns; s++)
        {
            if (bytecounts[s] > (uint64_t)bufsize)
            {
                buf =
                    (unsigned char *)_TIFFrealloc(buf, (tmsize_t)bytecounts[s]);
                if (!buf)
                {
                    goto bad;
                }
                bufsize = (tmsize_t)bytecounts[s];
            }
            if (TIFFReadRawStrip(in, s, buf, (tmsize_t)bytecounts[s]) < 0 ||
                TIFFWriteRawStrip(out, s, buf, (tmsize_t)bytecounts[s]) < 0)
            {
                _TIFFfree(buf);
                return 0;
            }
        }
        _TIFFfree(buf);
        return 1;
    }

bad:
    TIFFError(TIFFFileName(in), "Can't allocate space for strip buffer.");
    return 0;
}

static int cpTiles(TIFF *in, TIFF *out)
{
    tsize_t bufsize = TIFFTileSize(in);
    unsigned char *buf = (unsigned char *)_TIFFmalloc(bufsize);

    if (buf)
    {
        ttile_t t, nt = TIFFNumberOfTiles(in);
        uint64_t *bytecounts;

        if (!TIFFGetField(in, TIFFTAG_TILEBYTECOUNTS, &bytecounts))
        {
            TIFFError(TIFFFileName(in), "Tile byte counts are missing.");
            _TIFFfree(buf);
            return 0;
        }
        for (t = 0; t < nt; t++)
        {
            if (bytecounts[t] > (uint64_t)bufsize)
            {
                buf =
                    (unsigned char *)_TIFFrealloc(buf, (tmsize_t)bytecounts[t]);
                if (!buf)
                {
                    goto bad;
                }
                bufsize = (tmsize_t)bytecounts[t];
            }
            if (TIFFReadRawTile(in, t, buf, (tmsize_t)bytecounts[t]) < 0 ||
                TIFFWriteRawTile(out, t, buf, (tmsize_t)bytecounts[t]) < 0)
            {
                _TIFFfree(buf);
                return 0;
            }
        }
        _TIFFfree(buf);
        return 1;
    }

bad:
    TIFFError(TIFFFileName(in), "Can't allocate space for tile buffer.");
    return (0);
}

static int cpIFD(TIFF *in, TIFF *out)
{
    cpTags(in, out);
    if (TIFFIsTiled(in))
    {
        if (!cpTiles(in, out))
        {
            return (0);
        }
    }
    else
    {
        if (!cpStrips(in, out))
        {
            return (0);
        }
    }
    return (1);
}

static uint16_t photometric;  /* current photometric of raster */
static uint32_t stepSrcWidth; /* src image stepping width */
static uint32_t stepDstWidth; /* dest stepping width */
static uint8_t *src0;         /* horizontal bit stepping (start) */
static uint16_t *src1;        /* horizontal bit stepping (middle) */
static uint8_t *src2;         /* horizontal bit stepping (end) */
static uint32_t *rowoff;      /* row offset for stepping */
static uint32_t *winwidth;    /* filter window width in pixels */
static uint8_t cmap[256];     /* colormap indexes */
static uint8_t bits[256];     /* count of bits set */

static void setupBitsTables(void)
{
    int i;
    for (i = 0; i < 256; i++)
    {
        int n = 0;
        if (i & 0x01)
        {
            n++;
        }
        if (i & 0x02)
        {
            n++;
        }
        if (i & 0x04)
        {
            n++;
        }
        if (i & 0x08)
        {
            n++;
        }
        if (i & 0x10)
        {
            n++;
        }
        if (i & 0x20)
        {
            n++;
        }
        if (i & 0x40)
        {
            n++;
        }
        if (i & 0x80)
        {
            n++;
        }
        bits[i] = (uint8_t)n;
    }
}

static int clamp(float v, int low, int high)
{
    return (v<(float)low ? low : v>(float) high ? high : (int)v);
}

#ifndef M_E
#define M_E 2.7182818284590452354
#endif

static void expFill(float pct[], uint32_t p, uint32_t n)
{
    uint32_t i;
    uint32_t c = (p * n) / 100;
    for (i = 1; i < c; i++)
    {
        pct[i] = (float)(1 - exp(i / ((double)(n - 1))) / M_E);
    }
    for (; i < n; i++)
    {
        pct[i] = 0.0f;
    }
}

static void setupCmap(void)
{
    float pct[256]; /* known to be large enough */
    uint32_t i;
    pct[0] = 1; /* force white */
    switch (contrast)
    {
        case EXP50:
            expFill(pct, 50, 256);
            break;
        case EXP60:
            expFill(pct, 60, 256);
            break;
        case EXP70:
            expFill(pct, 70, 256);
            break;
        case EXP80:
            expFill(pct, 80, 256);
            break;
        case EXP90:
            expFill(pct, 90, 256);
            break;
        case EXP:
            expFill(pct, 100, 256);
            break;
        case LINEAR:
            for (i = 1; i < 256; i++)
            {
                pct[i] = 1 - ((float)i) / (256 - 1);
            }
            break;
        default:
            break;
    }
    switch (photometric)
    {
        case PHOTOMETRIC_MINISWHITE:
            for (i = 0; i < 256; i++)
            {
                cmap[i] = (uint8_t)clamp(255 * pct[(256 - 1) - i], 0, 255);
            }
            break;
        case PHOTOMETRIC_MINISBLACK:
            for (i = 0; i < 256; i++)
            {
                cmap[i] = (uint8_t)clamp(255 * pct[i], 0, 255);
            }
            break;
        default:
            break;
    }
}

static void initScale(void)
{
    src0 =
        (uint8_t *)_TIFFCheckMalloc(NULL, tnw, sizeof(uint8_t), "scale table");
    src1 = (uint16_t *)_TIFFCheckMalloc(NULL, tnw, sizeof(uint16_t),
                                        "scale table");
    src2 =
        (uint8_t *)_TIFFCheckMalloc(NULL, tnw, sizeof(uint8_t), "scale table");
    rowoff = (uint32_t *)_TIFFCheckMalloc(NULL, tnw, sizeof(uint32_t),
                                          "scale table");
    winwidth = (uint32_t *)_TIFFCheckMalloc(NULL, tnw, sizeof(uint32_t),
                                            "scale table");
    if (src0 == NULL || src1 == NULL || src2 == NULL || rowoff == NULL ||
        winwidth == NULL)
    {
        TIFFError("thumbnail", "Can't allocate space for scale tables");
        exit(EXIT_FAILURE);
    }
    stepDstWidth = stepSrcWidth = 0;
    setupBitsTables();
}

/*
 * Calculate the horizontal accumulation parameters
 * according to the widths of the src and dst images.
 */
static void setupStepTables(uint32_t sw)
{
    if (stepSrcWidth != sw || stepDstWidth != tnw)
    {
        int step = (int)sw;
        int limit = (int)tnw;
        int err = 0;
        uint32_t sx = 0;
        uint32_t x;
        int fw;
        uint8_t b;
        for (x = 0; x < tnw; x++)
        {
            uint32_t sx0 = sx;
            err += step;
            while (err >= limit)
            {
                err -= limit;
                sx++;
            }
            rowoff[x] = sx0 >> 3;
            fw = (int)(sx - sx0); /* width */
            if (fw == 0)
            {
                /* Enlarging: sample the source pixel the window starts
                 * in (sx0 is always inside the row). */
                fw = 1;
            }
            winwidth[x] = (uint32_t)fw;
            b = (fw < 8) ? (uint8_t)(0xff << (8 - fw)) : (uint8_t)0xff;
            src0[x] = (uint8_t)(b >> (sx0 & 7));
            fw -= (int)(8 - (sx0 & 7));
            if (fw < 0)
            {
                fw = 0;
            }
            src1[x] = (uint16_t)(fw >> 3);
            fw -= (fw >> 3) << 3;
            src2[x] = (uint8_t)(0xff << (8 - fw));
        }
        stepSrcWidth = sw;
        stepDstWidth = tnw;
    }
}

static void setrow(uint8_t *row, uint32_t nrows, const uint8_t *rows[])
{
    uint32_t x;
    for (x = 0; x < tnw; x++)
    {
        /* Normalise by this window's own width: the windows are not all
         * the same width when the widths do not divide evenly. */
        uint32_t area = nrows * winwidth[x];
        uint32_t mask0 = src0[x];
        uint32_t fw = src1[x];
        uint32_t mask1 = src2[x];
        uint32_t off = rowoff[x];
        uint32_t acc = 0;
        uint32_t y, i;
        for (y = 0; y < nrows; y++)
        {
            const uint8_t *src = rows[y] + off;
            acc += bits[*src++ & mask0];
            /* NOLINTBEGIN(bugprone-branch-clone): unrolled fall-through */
            switch (fw)
            {
                default:
                    for (i = fw; i > 8; i--)
                    {
                        acc += bits[*src++];
                    }
                    TIFF_FALLTHROUGH;
                case 8:
                    acc += bits[*src++];
                    TIFF_FALLTHROUGH;
                case 7:
                    acc += bits[*src++];
                    TIFF_FALLTHROUGH;
                case 6:
                    acc += bits[*src++];
                    TIFF_FALLTHROUGH;
                case 5:
                    acc += bits[*src++];
                    TIFF_FALLTHROUGH;
                case 4:
                    acc += bits[*src++];
                    TIFF_FALLTHROUGH;
                case 3:
                    acc += bits[*src++];
                    TIFF_FALLTHROUGH;
                case 2:
                    acc += bits[*src++];
                    TIFF_FALLTHROUGH;
                case 1:
                    acc += bits[*src++];
                    TIFF_FALLTHROUGH;
                case 0:
                    break;
            }
            /* NOLINTEND(bugprone-branch-clone) */
            acc += bits[*src & mask1];
        }
        /* acc cannot exceed area, but clamp to the darkest level. */
        uint32_t level = 255 * acc / area;
        *row++ = cmap[level > 255 ? 255 : level];
    }
}

/*
 * Install the specified image.  The
 * image is resized to fit the display page using
 * a box filter.  The resultant pixels are mapped
 * with a user-selectable contrast curve.
 */
static void setImage1(const uint8_t *br, uint32_t rw, uint32_t rh)
{
    int step = (int)rh;
    int limit = (int)tnh;
    int err = 0;
    int bpr = TIFFhowmany8(rw);
    int sy = 0;
    uint8_t *row = thumbnail;
    uint32_t dy;
    for (dy = 0; dy < tnh; dy++)
    {
        const uint8_t *rows[256];
        uint32_t nrows = 1;
        tmsize_t row_offset = _TIFFComputeRowOffset(NULL, bpr, (uint32_t)sy,
                                                    "thumbnail row offset");
        if (row_offset == 0 && sy != 0 && bpr != 0)
        {
            TIFFError("thumbnail",
                      "Integer overflow detected while calculating row offset");
            exit(EXIT_FAILURE);
        }
        rows[0] = br + row_offset;
        err += step;
        while (err >= limit)
        {
            err -= limit;
            sy++;
            /* Cap at 256 rows but keep draining err so the Bresenham
             * accumulator stays in [0, limit).  A premature break here
             * would leave err >= limit and cause it to grow by
             * (step - 255*limit) each outer iteration, overflowing. */
            if (err >= limit && nrows < 256)
            {
                row_offset = _TIFFComputeRowOffset(NULL, bpr, (uint32_t)sy,
                                                   "thumbnail row offset");
                if (row_offset == 0 && sy != 0 && bpr != 0)
                {
                    TIFFError("thumbnail",
                              "Integer overflow detected while calculating "
                              "row offset");
                    exit(EXIT_FAILURE);
                }
                rows[nrows++] = br + row_offset;
            }
        }
        setrow(row, nrows, rows);
        row += tnw;
    }
}

static int setImage(const uint8_t *br, uint32_t rw, uint32_t rh)
{
    uint64_t requiredWidth;

    if (tnw == 0)
    {
        TIFFError("thumbnail", "Invalid thumbnail width");
        return 0;
    }
    /* The widest filter window, whose byte count src1[] holds. */
    requiredWidth = ((uint64_t)rw + tnw - 1) / tnw;
    if (requiredWidth == 0 || requiredWidth > UINT16_MAX)
    {
        TIFFError("thumbnail", "Image width exceeds the scaling limit");
        return 0;
    }
    setupStepTables(rw);
    setImage1(br, rw, rh);
    return 1;
}

static int generateThumbnail(TIFF *in, TIFF *out)
{
    unsigned char *raster;
    unsigned char *rp;
    uint32_t sw, sh, rps;
    uint16_t bps, spp;
    tsize_t rowsize, rastersize;
    tstrip_t s, ns = TIFFNumberOfStrips(in);
    toff_t diroff[1];

    TIFFGetField(in, TIFFTAG_IMAGEWIDTH, &sw);
    TIFFGetField(in, TIFFTAG_IMAGELENGTH, &sh);
    TIFFGetFieldDefaulted(in, TIFFTAG_BITSPERSAMPLE, &bps);
    TIFFGetFieldDefaulted(in, TIFFTAG_SAMPLESPERPIXEL, &spp);
    TIFFGetFieldDefaulted(in, TIFFTAG_ROWSPERSTRIP, &rps);
    if (spp != 1 || bps != 1)
    {
        TIFFError(TIFFFileName(in),
                  "Not a bilevel image (%" PRIu16 " samples of %" PRIu16
                  " bits): only 1-bit images with one sample are supported",
                  spp, bps);
        return 0;
    }
    rowsize = TIFFScanlineSize(in);
    rastersize = _TIFFMultiplySSize(in, rowsize, sh, "raster buffer size");
    if (rastersize == 0 || (uint64_t)rastersize > (uint64_t)INT32_MAX - 3U)
    {
        TIFFError(TIFFFileName(in), "Image is too large to fit in memory");
        return 0;
    }
    /* +3 : add a few guard bytes since setrow() can read a bit */
    /* outside buffer */
    raster = (unsigned char *)_TIFFmalloc(rastersize + 3);
    if (!raster)
    {
        TIFFError(TIFFFileName(in), "Can't allocate space for raster buffer.");
        return 0;
    }
    raster[rastersize] = 0;
    raster[rastersize + 1] = 0;
    raster[rastersize + 2] = 0;
    rp = raster;
    for (s = 0; s < ns; s++)
    {
        (void)TIFFReadEncodedStrip(in, s, rp, -1);
        {
            /* NOLINTBEGIN(readability-suspicious-call-argument): rowsize is
             * the row stride and rps the row count */
            tmsize_t strip_offset =
                _TIFFComputeRowOffset(in, rowsize, rps, "strip buffer offset");
            /* NOLINTEND(readability-suspicious-call-argument) */
            if (strip_offset == 0 && rps != 0 && rowsize != 0)
            {
                _TIFFfree(raster);
                return 0;
            }
            rp += strip_offset;
        }
    }
    TIFFGetField(in, TIFFTAG_PHOTOMETRIC, &photometric);
    setupCmap();
    if (!setImage(raster, sw, sh))
    {
        _TIFFfree(raster);
        return 0;
    }
    _TIFFfree(raster);

    TIFFSetField(out, TIFFTAG_SUBFILETYPE, FILETYPE_REDUCEDIMAGE);
    TIFFSetField(out, TIFFTAG_IMAGEWIDTH, tnw);
    TIFFSetField(out, TIFFTAG_IMAGELENGTH, tnh);
    TIFFSetField(out, TIFFTAG_BITSPERSAMPLE, (uint16_t)8);
    TIFFSetField(out, TIFFTAG_SAMPLESPERPIXEL, (uint16_t)1);
    TIFFSetField(out, TIFFTAG_COMPRESSION, COMPRESSION_PACKBITS);
    TIFFSetField(out, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISWHITE);
    TIFFSetField(out, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(out, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
    cpTag(in, out, TIFFTAG_SOFTWARE, (uint16_t)-1, TIFF_ASCII);
    cpTag(in, out, TIFFTAG_IMAGEDESCRIPTION, (uint16_t)-1, TIFF_ASCII);
    cpTag(in, out, TIFFTAG_DATETIME, (uint16_t)-1, TIFF_ASCII);
    cpTag(in, out, TIFFTAG_HOSTCOMPUTER, (uint16_t)-1, TIFF_ASCII);
    diroff[0] = 0UL;
    TIFFSetField(out, TIFFTAG_SUBIFD, 1, diroff);
    {
        uint32_t thumbsize =
            _TIFFMultiply32(out, tnw, tnh, "thumbnail strip size");
        if (thumbsize == 0)
        {
            return 0;
        }
        return (TIFFWriteEncodedStrip(out, 0, thumbnail, thumbsize) != -1 &&
                TIFFWriteDirectory(out) != -1);
    }
}

static const char *usage_info[] = {
    /* NOLINTNEXTLINE(bugprone-suspicious-missing-comma): one entry */
    "Create a TIFF file with thumbnail images\n\n"
    "usage: thumbnail [options] input.tif output.tif",
    "where options are:",
    " -h #		specify thumbnail image height (default is 274)",
    " -w #		specify thumbnail image width (default is 216)",
    "",
    " -c linear	use linear contrast curve",
    " -c exp50	use 50% exponential contrast curve",
    " -c exp60	use 60% exponential contrast curve",
    " -c exp70	use 70% exponential contrast curve",
    " -c exp80	use 80% exponential contrast curve",
    " -c exp90	use 90% exponential contrast curve",
    " -c exp		use pure exponential contrast curve",
    NULL};

static void usage(int code)
{
    int i;
    FILE *out = (code == EXIT_SUCCESS) ? stdout : stderr;

    fprintf(out, "%s\n\n", TIFFGetVersion());
    for (i = 0; usage_info[i] != NULL; i++)
    {
        fprintf(out, "%s\n", usage_info[i]);
    }
    exit(code);
}

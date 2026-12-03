/* Copyright (c) 1988-1997 Sam Leffler
 * Copyright (c) 1991-1997 Silicon Graphics, Inc.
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

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <tiffio.h>

#include "tiff_memory_reader.h"

/* stolen from tiffiop.h, which is a private header so we can't just include it
 */
/* safe multiply returns either the multiplied value or 0 if it overflowed */
#define __TIFFSafeMultiply(t, v, m)                                            \
    ((((t)(m) != (t)0) && (((t)(((v) * (m)) / (m))) == (t)(v)))                \
         ? (t)((v) * (m))                                                      \
         : (t)0)

const uint64_t MAX_SIZE = TIFF_FUZZ_MAX_ALLOC;
const uint32_t MAX_STRILES = 4096;
const int MAX_DIRS = 16;

extern "C" void handle_error(const char *unused, const char *unused2,
                             va_list unused3)
{
    return;
}

/* One function per codec, so that each codec gets its own crash signature.
 * The volatile store keeps the compiler from merging the instances. */
template <uint16_t compression>
[[noreturn]] __attribute__((noinline)) static void unwritten_output()
{
    volatile uint16_t c = compression;
    (void)c;
    abort();
}

static void report_unwritten_output(uint16_t compression)
{
    switch (compression)
    {
#define CODEC(c)                                                               \
    case c:                                                                    \
        unwritten_output<c>();
        CODEC(COMPRESSION_NONE)
        CODEC(COMPRESSION_LZW)
        CODEC(COMPRESSION_OJPEG)
        CODEC(COMPRESSION_JPEG)
        CODEC(COMPRESSION_ADOBE_DEFLATE)
        CODEC(COMPRESSION_DEFLATE)
        CODEC(COMPRESSION_NEXT)
        CODEC(COMPRESSION_PACKBITS)
        CODEC(COMPRESSION_THUNDERSCAN)
        CODEC(COMPRESSION_PIXARLOG)
        CODEC(COMPRESSION_SGILOG)
        CODEC(COMPRESSION_SGILOG24)
        CODEC(COMPRESSION_JBIG)
        CODEC(COMPRESSION_LERC)
        CODEC(COMPRESSION_LZMA)
        CODEC(COMPRESSION_ZSTD)
        CODEC(COMPRESSION_WEBP)
#undef CODEC
        default:
            unwritten_output<0>();
    }
}

/* A strip or tile read that reports success must have written every byte it
 * reports. Decode it twice into buffers filled with different patterns: a
 * byte that still holds its pattern in both buffers was never written. (Some
 * decoders produce different output when the same strip or tile is read
 * again, so the buffers are not simply compared.)
 *
 * The second decode uses a second handle on the same input, both advancing
 * through the striles in order. Re-reading a strile on the same handle makes
 * OJPEG restart its libjpeg session and skip from the beginning of the
 * stream, which turns a multi-strip file into quadratic work. */
static void read_strile_twice(tmsize_t (*read_fn)(TIFF *, uint32_t, void *,
                                                  tmsize_t),
                              TIFF *tif, TIFF *tif2, uint32_t strile,
                              uint8_t *buf1, uint8_t *buf2, tmsize_t size)
{
    uint16_t compression = COMPRESSION_NONE;
    TIFFGetField(tif, TIFFTAG_COMPRESSION, &compression);

    memset(buf1, 0x55, (size_t)size);
    tmsize_t ret1 = read_fn(tif, strile, buf1, size);
    /* The CCITT decoders deliberately return success for badly terminated
     * data, leaving the remaining rows unwritten. */
    if (ret1 <= 0 || tif2 == nullptr || compression == COMPRESSION_CCITTRLE ||
        compression == COMPRESSION_CCITTRLEW ||
        compression == COMPRESSION_CCITTFAX3 ||
        compression == COMPRESSION_CCITTFAX4)
    {
        return;
    }
    memset(buf2, 0xAA, (size_t)size);
    tmsize_t ret2 = read_fn(tif2, strile, buf2, size);
    if (ret2 != ret1)
    {
        return;
    }
    for (tmsize_t i = 0; i < ret1; i++)
    {
        if (buf1[i] == 0x55 && buf2[i] == 0xAA)
        {
            report_unwritten_output(compression);
        }
    }
}

static void read_striles(TIFF *tif, TIFF *tif2)
{
    if (TIFFIsTiled(tif))
    {
        /* another hack to work around an OOM in tif_fax3.c */
        uint32_t tilewidth = 0;
        uint32_t imagewidth = 0;
        TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tilewidth);
        TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &imagewidth);
        tilewidth = __TIFFSafeMultiply(uint32_t, tilewidth, 2);
        imagewidth = __TIFFSafeMultiply(uint32_t, imagewidth, 2);
        if (tilewidth * 2 > MAX_SIZE || imagewidth * 2 > MAX_SIZE ||
            tilewidth == 0 || imagewidth == 0)
        {
            return;
        }

        tmsize_t tilesize = TIFFTileSize(tif);
        if (tilesize <= 0 || (uint64_t)tilesize > MAX_SIZE)
        {
            return;
        }
        uint8_t *buf = (uint8_t *)_TIFFmalloc(tilesize);
        uint8_t *buf2 = (uint8_t *)_TIFFmalloc(tilesize);
        if (buf == NULL || buf2 == NULL)
        {
            _TIFFfree(buf);
            _TIFFfree(buf2);
            return;
        }
        uint32_t ntiles = TIFFNumberOfTiles(tif);
        if (ntiles > MAX_STRILES)
        {
            ntiles = MAX_STRILES;
        }
        for (uint32_t tile = 0; tile < ntiles; tile++)
        {
            read_strile_twice(TIFFReadEncodedTile, tif, tif2, tile, buf, buf2,
                              tilesize);
        }
        _TIFFfree(buf);
        _TIFFfree(buf2);
    }
    else
    {
        // check the size of the non-tiled image
        uint32_t rowsize = 0;
        TIFFGetField(tif, TIFFTAG_ROWSPERSTRIP, &rowsize);
        uint32_t stripbytes = TIFFStripSize(tif);
        rowsize = __TIFFSafeMultiply(uint32_t, rowsize, 2);
        stripbytes = __TIFFSafeMultiply(uint32_t, stripbytes, 2);
        if (rowsize * 2 > MAX_SIZE || stripbytes * 2 > MAX_SIZE ||
            rowsize == 0 || stripbytes == 0)
        {
            return;
        }

        tmsize_t stripsize = TIFFStripSize(tif);
        if (stripsize <= 0 || (uint64_t)stripsize > MAX_SIZE)
        {
            return;
        }
        uint8_t *buf = (uint8_t *)_TIFFmalloc(stripsize);
        uint8_t *buf2 = (uint8_t *)_TIFFmalloc(stripsize);
        if (buf == NULL || buf2 == NULL)
        {
            _TIFFfree(buf);
            _TIFFfree(buf2);
            return;
        }
        uint32_t nstrips = TIFFNumberOfStrips(tif);
        if (nstrips > MAX_STRILES)
        {
            nstrips = MAX_STRILES;
        }
        for (uint32_t strip = 0; strip < nstrips; strip++)
        {
            read_strile_twice(TIFFReadEncodedStrip, tif, tif2, strip, buf, buf2,
                              stripsize);
        }
        _TIFFfree(buf);
        _TIFFfree(buf2);
    }
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *Data, size_t Size)
{
#ifndef STANDALONE
    TIFFSetErrorHandler(handle_error);
    TIFFSetWarningHandler(handle_error);
#endif
#if defined(__has_feature)
#if __has_feature(memory_sanitizer)
    // libjpeg-turbo has issues with MSAN and SIMD code
    // See https://bugs.chromium.org/p/oss-fuzz/issues/detail?id=7547
    // and https://github.com/libjpeg-turbo/libjpeg-turbo/pull/365
    setenv("JSIMD_FORCENONE", "1", 1);
#endif
#endif
    TIFFMemoryReader reader;
    TIFFMemoryReader reader2;
    TIFF *tif = TIFFOpenMemory("MemTIFF", Data, Size, &reader);
    if (!tif)
    {
        return 0;
    }
    TIFF *tif2 = TIFFOpenMemory("MemTIFF2", Data, Size, &reader2);

    int dirs = 0;
    do
    {
        if (++dirs > MAX_DIRS)
        {
            break;
        }

        /* Keep the second handle on the directory being read. */
        if (tif2 != nullptr && !TIFFSetDirectory(tif2, (tdir_t)(dirs - 1)))
        {
            TIFFClose(tif2);
            tif2 = nullptr;
        }

        read_striles(tif, tif2);

        uint32_t w = 0, h = 0;
        TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w);
        TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h);
        uint32_t size = __TIFFSafeMultiply(uint32_t, w, h);
        if (size != 0 && size <= MAX_SIZE / sizeof(uint32_t))
        {
            uint32_t *raster = (uint32_t *)_TIFFmalloc(size * sizeof(uint32_t));
            if (raster != NULL)
            {
                TIFFReadRGBAImageOriented(tif, w, h, raster,
                                          ORIENTATION_TOPLEFT, 0);
                _TIFFfree(raster);
            }
        }
    } while (TIFFReadDirectory(tif));

    if (tif2 != nullptr)
    {
        TIFFClose(tif2);
    }
    TIFFClose(tif);
    return 0;
}

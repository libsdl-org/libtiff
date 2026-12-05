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

/* Behavioural tests for the JBIG codec (tif_jbig.c). */

#include <cstdint>
#include <cstring>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_test_support.h"
#include "tiffio.h"

using tifftest::ErrorCapture;
using tifftest::MemoryTiff;

namespace
{

// Every test skips when the codec is not compiled in.
class Jbig : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_JBIG))
        {
            GTEST_SKIP() << "JBIG codec not configured";
        }
    }
};

constexpr uint32_t kJbigWidth = 32;
constexpr uint32_t kJbigHeight = 32;
/* Decoded plane size of the test image: ceil(width / 8) * height. */
constexpr unsigned long kJbigDecodedSize =
    (unsigned long)(kJbigWidth / 8) * kJbigHeight;

/* Write a one-strip bilevel JBIG image holding `data`. */
void writeJbigFile(MemoryTiff &mem, const unsigned char *data, size_t size)
{
    ErrorCapture cap;
    TIFF *tif = mem.open("w", cap.options());
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kJbigWidth), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kJbigHeight), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISWHITE),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_JBIG), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kJbigHeight), 1);
    ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, const_cast<unsigned char *>(data),
                                    (tmsize_t)size),
              (tmsize_t)size);
    TIFFClose(tif);
}

/* Read strip 0 back; returns the byte count or -1. */
tmsize_t readJbigStrip(MemoryTiff &mem, unsigned char *buffer, tmsize_t size)
{
    ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    EXPECT_NE(tif, nullptr);
    if (tif == nullptr)
    {
        return -1;
    }
    const tmsize_t n = TIFFReadEncodedStrip(tif, 0, buffer, size);
    TIFFClose(tif);
    return n;
}

} // namespace

TEST_F(Jbig, BilevelStripRoundTrips)
{
    unsigned char data[kJbigWidth * kJbigHeight / 8];
    for (size_t i = 0; i < sizeof(data); i++)
    {
        data[i] = (unsigned char)(i * 29u + (i >> 4));
    }
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeJbigFile(mem, data, sizeof(data)));
    unsigned char out[sizeof(data)];
    memset(out, 0x5A, sizeof(out));
    ASSERT_EQ(readJbigStrip(mem, out, (tmsize_t)sizeof(out)),
              (tmsize_t)sizeof(out));
    EXPECT_EQ(memcmp(out, data, sizeof(data)), 0)
        << "the decoded strip differs from the encoded data";
}

/* ===================================================================== */
/* ported from test/test_jbig_decoded_size.c                             */
/*                                                                       */
/* jbg_dec_getsize() reports the decoded plane size as unsigned long     */
/* while the destination buffer size is tmsize_t.  A decoded size above  */
/* TIFF_TMSIZE_T_MAX must be rejected before any copy or tail-zeroing is */
/* performed: narrowing it to tmsize_t first would turn it negative,     */
/* bypass the bounds compare and drive an out-of-bounds write into the   */
/* decode buffer.                                                        */
/*                                                                       */
/* The oversize decoded size is injected by interposing                  */
/* jbg_dec_getsize() with a weak definition; the real JBIG               */
/* encode/decode path through TIFFReadEncodedStrip() is exercised with   */
/* only the reported decoded size altered.  Where the platform or        */
/* linkage resolves jbg_dec_getsize() to the real jbig-kit definition    */
/* instead (macOS two-level namespace, PE/DLL, stock static archives),   */
/* the gate cannot be exercised and the test skips after checking the    */
/* control path.                                                         */
/* ===================================================================== */

struct jbg_dec_state; /* opaque here: only the symbol interposition matters */

/* A compiler without weak symbols (MSVC) cannot define the interposer at
 * all: a strong definition collides with the jbig library's at link time
 * now that the suite links the static internals archive. */
#if defined(__GNUC__) || defined(__clang__)

extern "C" unsigned long jbg_dec_getsize(const struct jbg_dec_state *s);

namespace
{
volatile int g_interposedCalls = 0;
volatile int g_injectOversize = 0;
} // namespace

extern "C" __attribute__((weak)) unsigned long
jbg_dec_getsize(const struct jbg_dec_state *s)
{
    (void)s;
    g_interposedCalls = g_interposedCalls + 1;
    if (g_injectOversize)
    {
        return (unsigned long)-1; /* larger than TIFF_TMSIZE_T_MAX */
    }
    return kJbigDecodedSize;
}

#endif /* weak symbols */

TEST_F(Jbig, OversizeDecodedSizeIsRejected)
{
#if !defined(__GNUC__) && !defined(__clang__)
    GTEST_SKIP() << "no weak-symbol interposition with this compiler; "
                    "size gate not exercised";
#else
    unsigned char data[kJbigWidth * kJbigHeight / 8];
    memset(data, 0xa5, sizeof(data));
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeJbigFile(mem, data, sizeof(data)));

    /* Control: the true decoded size must decode normally. */
    unsigned char buffer[sizeof(data)];
    g_injectOversize = 0;
    ASSERT_GT(readJbigStrip(mem, buffer, (tmsize_t)sizeof(buffer)), 0)
        << "control decode failed";

    /* The weak jbg_dec_getsize() override takes effect only where libtiff
     * resolves the symbol to this image's definition (for example ELF
     * shared builds). */
    if (g_interposedCalls == 0)
    {
        GTEST_SKIP() << "jbg_dec_getsize() interposition unavailable with "
                        "this linkage; size gate not exercised";
    }

    /* Trigger: an oversize decoded size must be rejected without any
     * out-of-bounds access; an unpatched decoder accepts it and writes
     * past the destination buffer. */
    g_injectOversize = 1;
    const tmsize_t trigger =
        readJbigStrip(mem, buffer, (tmsize_t)sizeof(buffer));
    g_injectOversize = 0;
    EXPECT_LT(trigger, 0) << "oversize decoded size accepted";
#endif /* weak symbols */
}

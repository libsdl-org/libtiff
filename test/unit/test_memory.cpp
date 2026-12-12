/*
 * Black-box tests for the memory allocators (tif_unix.c / tif_win32.c):
 * _TIFFmalloc, _TIFFrealloc, _TIFFfree, _TIFFmemset, _TIFFmemcpy and
 * _TIFFmemcmp.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * TIFFmemory(3tiff) documents that _TIFFmemset, _TIFFmemcpy and _TIFFmemcmp
 * conform to memset, memcpy and memcmp, so they are checked against the C
 * library functions.  It does not say whether _TIFFfree(NULL) is permitted,
 * so that case is not tested.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_test_support.h"
#include "tiffio.h"

namespace
{

using tifftest::ErrorCapture;
using tifftest::MemoryTiff;

/* Owns a buffer from _TIFFmalloc/_TIFFrealloc so a failed ASSERT cannot
 * leak it. */
struct TiffFree
{
    void operator()(void *p) const { _TIFFfree(p); }
};
using TiffBuffer = std::unique_ptr<uint8_t, TiffFree>;

TiffBuffer tiffAlloc(tmsize_t n)
{
    return TiffBuffer(static_cast<uint8_t *>(_TIFFmalloc(n)));
}

/* _TIFFrealloc() the storage owned by buf.  As with realloc(), buf keeps
 * its original storage if the reallocation fails. */
bool tiffRealloc(TiffBuffer &buf, tmsize_t n)
{
    uint8_t *old = buf.release();
    void *p = _TIFFrealloc(old, n);
    buf.reset(p != nullptr ? static_cast<uint8_t *>(p) : old);
    return p != nullptr;
}

/* Owns a FILE so that a failed ASSERT cannot leak it. */
struct FileCloser
{
    void operator()(FILE *fp) const { std::fclose(fp); }
};
using FilePtr = std::unique_ptr<FILE, FileCloser>;

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

/* A deterministic, non-repeating-at-small-periods byte pattern. */
uint8_t patternByte(size_t i) { return static_cast<uint8_t>(i * 7u + 3u); }

void fillPattern(uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; ++i)
    {
        p[i] = patternByte(i);
    }
}

void expectPattern(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; ++i)
    {
        ASSERT_EQ(p[i], patternByte(i)) << "at offset " << i;
    }
}

/* Sign of a comparison result: -1, 0 or 1. */
int sign(int v) { return (v > 0) - (v < 0); }

/* ---- _TIFFmalloc / _TIFFrealloc / _TIFFfree --------------------------- */

TEST(Memory, MallocReturnsWritableBuffer)
{
    constexpr tmsize_t n = 256;
    TiffBuffer buf = tiffAlloc(n);
    ASSERT_NE(buf.get(), nullptr);
    fillPattern(buf.get(), n);
    ASSERT_NO_FATAL_FAILURE(expectPattern(buf.get(), n));
}

TEST(Memory, MallocZeroReturnsNull)
{
    /* Pinned: _TIFFmalloc(0) returns NULL explicitly on both the Unix and
     * Win32 implementations, rather than deferring to malloc(0), whose
     * result is implementation-defined. */
    void *p = _TIFFmalloc(0);
    EXPECT_EQ(p, nullptr);
    if (p)
    {
        _TIFFfree(p);
    }
}

TEST(Memory, MallocFreeCycleRepeats)
{
    for (tmsize_t n = 1; n <= 4096; n *= 4)
    {
        TiffBuffer buf = tiffAlloc(n);
        ASSERT_NE(buf.get(), nullptr) << "size " << n;
        fillPattern(buf.get(), static_cast<size_t>(n));
        ASSERT_NO_FATAL_FAILURE(
            expectPattern(buf.get(), static_cast<size_t>(n)));
    }
}

TEST(Memory, ReallocNullAllocates)
{
    constexpr tmsize_t n = 64;
    TiffBuffer buf(static_cast<uint8_t *>(_TIFFrealloc(nullptr, n)));
    ASSERT_NE(buf.get(), nullptr);
    fillPattern(buf.get(), n);
    ASSERT_NO_FATAL_FAILURE(expectPattern(buf.get(), n));
}

TEST(Memory, ReallocGrowPreservesContents)
{
    constexpr tmsize_t small = 100;
    constexpr tmsize_t large = 10000;
    TiffBuffer buf = tiffAlloc(small);
    ASSERT_NE(buf.get(), nullptr);
    fillPattern(buf.get(), small);

    ASSERT_TRUE(tiffRealloc(buf, large));

    ASSERT_NO_FATAL_FAILURE(expectPattern(buf.get(), small));
    /* The new tail is usable. */
    _TIFFmemset(buf.get() + small, 0xA5, large - small);
    EXPECT_EQ(buf.get()[large - 1], 0xA5);
}

TEST(Memory, ReallocShrinkPreservesPrefix)
{
    constexpr tmsize_t large = 10000;
    constexpr tmsize_t small = 100;
    TiffBuffer buf = tiffAlloc(large);
    ASSERT_NE(buf.get(), nullptr);
    fillPattern(buf.get(), large);

    ASSERT_TRUE(tiffRealloc(buf, small));

    ASSERT_NO_FATAL_FAILURE(expectPattern(buf.get(), small));
}

TEST(Memory, ReallocGrowThenShrinkPreservesPrefix)
{
    constexpr tmsize_t n0 = 32;
    constexpr tmsize_t n1 = 4096;
    constexpr tmsize_t n2 = 16;
    TiffBuffer buf = tiffAlloc(n0);
    ASSERT_NE(buf.get(), nullptr);
    fillPattern(buf.get(), n0);

    ASSERT_TRUE(tiffRealloc(buf, n1));
    ASSERT_NO_FATAL_FAILURE(expectPattern(buf.get(), n0));

    /* Extend the pattern over the grown buffer, then shrink. */
    fillPattern(buf.get(), n1);
    ASSERT_TRUE(tiffRealloc(buf, n2));
    ASSERT_NO_FATAL_FAILURE(expectPattern(buf.get(), n2));
}

/* ---- _TIFFmemset ------------------------------------------------------ */

TEST(Memory, MemsetMatchesMemset)
{
    std::vector<uint8_t> a(64), b(64);
    fillPattern(a.data(), a.size());
    fillPattern(b.data(), b.size());

    _TIFFmemset(a.data() + 8, 0x5A, 40);
    std::memset(b.data() + 8, 0x5A, 40);
    EXPECT_EQ(a, b);
}

TEST(Memory, MemsetUsesLowByteOfValue)
{
    /* As memset: the value is converted to unsigned char. */
    std::vector<uint8_t> a(16, 0), b(16, 0);
    _TIFFmemset(a.data(), 0x1FF, static_cast<tmsize_t>(a.size()));
    std::memset(b.data(), 0xFF, b.size());
    EXPECT_EQ(a, b);
    EXPECT_EQ(a[0], 0xFF);
}

TEST(Memory, MemsetZeroLengthIsNoOp)
{
    std::vector<uint8_t> a(16);
    fillPattern(a.data(), a.size());
    _TIFFmemset(a.data(), 0, 0);
    ASSERT_NO_FATAL_FAILURE(expectPattern(a.data(), a.size()));
}

/* ---- _TIFFmemcpy ------------------------------------------------------ */

TEST(Memory, MemcpyMatchesMemcpy)
{
    std::vector<uint8_t> src(128);
    fillPattern(src.data(), src.size());
    std::vector<uint8_t> a(128, 0xEE), b(128, 0xEE);

    _TIFFmemcpy(a.data() + 4, src.data() + 10, 100);
    std::memcpy(b.data() + 4, src.data() + 10, 100);
    EXPECT_EQ(a, b);
}

TEST(Memory, MemcpyZeroLengthIsNoOp)
{
    std::vector<uint8_t> src(16, 0x11);
    std::vector<uint8_t> dst(16);
    fillPattern(dst.data(), dst.size());
    _TIFFmemcpy(dst.data(), src.data(), 0);
    ASSERT_NO_FATAL_FAILURE(expectPattern(dst.data(), dst.size()));
}

TEST(Memory, MemcpyIntoMallocBuffer)
{
    constexpr tmsize_t n = 333;
    std::vector<uint8_t> src(n);
    fillPattern(src.data(), src.size());
    TiffBuffer buf = tiffAlloc(n);
    ASSERT_NE(buf.get(), nullptr);
    _TIFFmemcpy(buf.get(), src.data(), n);
    ASSERT_NO_FATAL_FAILURE(expectPattern(buf.get(), n));
}

/* ---- _TIFFmemcmp ------------------------------------------------------ */

TEST(Memory, MemcmpEqualBuffersIsZero)
{
    std::vector<uint8_t> a(50), b(50);
    fillPattern(a.data(), a.size());
    fillPattern(b.data(), b.size());
    EXPECT_EQ(_TIFFmemcmp(a.data(), b.data(), 50), 0);
}

TEST(Memory, MemcmpZeroLengthIsZero)
{
    const uint8_t a[] = {1, 2, 3};
    const uint8_t b[] = {9, 8, 7};
    EXPECT_EQ(_TIFFmemcmp(a, b, 0), 0);
}

TEST(Memory, MemcmpOrderingMatchesMemcmp)
{
    const uint8_t lo[] = {1, 2, 3, 4};
    const uint8_t hi[] = {1, 2, 9, 4};
    EXPECT_LT(_TIFFmemcmp(lo, hi, 4), 0);
    EXPECT_GT(_TIFFmemcmp(hi, lo, 4), 0);
    EXPECT_EQ(sign(_TIFFmemcmp(lo, hi, 4)), sign(std::memcmp(lo, hi, 4)));
    EXPECT_EQ(sign(_TIFFmemcmp(hi, lo, 4)), sign(std::memcmp(hi, lo, 4)));
}

TEST(Memory, MemcmpEqualPrefixWithinLengthIsZero)
{
    /* The buffers differ only after the compared length. */
    const uint8_t a[] = {5, 6, 7, 0};
    const uint8_t b[] = {5, 6, 7, 1};
    EXPECT_EQ(_TIFFmemcmp(a, b, 3), 0);
    EXPECT_NE(_TIFFmemcmp(a, b, 4), 0);
}

TEST(Memory, MemcmpComparesBytesAsUnsigned)
{
    /* As memcmp: bytes compare as unsigned char, so 0x80 > 0x7F. */
    const uint8_t a[] = {0x80};
    const uint8_t b[] = {0x7F};
    EXPECT_GT(_TIFFmemcmp(a, b, 1), 0);
    EXPECT_LT(_TIFFmemcmp(b, a, 1), 0);
}

TEST(Memory, MemcmpFirstDifferenceDecides)
{
    /* A smaller byte earlier outweighs a larger byte later. */
    const uint8_t a[] = {1, 0xFF};
    const uint8_t b[] = {2, 0x00};
    EXPECT_LT(_TIFFmemcmp(a, b, 2), 0);
    EXPECT_EQ(sign(_TIFFmemcmp(a, b, 2)), sign(std::memcmp(a, b, 2)));
}

/* ---- Interop with the I/O routines ----------------------------------- */

TEST(Memory, MallocBufferIsValidStripDestination)
{
    constexpr uint32_t width = 16;
    constexpr uint32_t length = 4;
    constexpr tmsize_t size = static_cast<tmsize_t>(width) * length;
    std::vector<uint8_t> pixels(size);
    fillPattern(pixels.data(), pixels.size());

    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif.get(), nullptr);
        TIFF *t = tif.get();
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, width), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, length), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, uint16_t{1}), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC,
                               uint16_t{PHOTOMETRIC_MINISBLACK}),
                  1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PLANARCONFIG,
                               uint16_t{PLANARCONFIG_CONTIG}),
                  1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, length), 1);
        ASSERT_EQ(
            TIFFSetField(t, TIFFTAG_COMPRESSION, uint16_t{COMPRESSION_NONE}),
            1);
        ASSERT_EQ(TIFFWriteEncodedStrip(t, 0, pixels.data(), size), size);
    }

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif.get(), nullptr);
    ASSERT_EQ(TIFFStripSize(tif.get()), size);

    TiffBuffer buf = tiffAlloc(TIFFStripSize(tif.get()));
    ASSERT_NE(buf.get(), nullptr);
    _TIFFmemset(buf.get(), 0, size);
    ASSERT_EQ(TIFFReadEncodedStrip(tif.get(), 0, buf.get(), size), size);
    EXPECT_EQ(_TIFFmemcmp(buf.get(), pixels.data(), size), 0);
    EXPECT_TRUE(cap.errors().empty());
}

/* ===================================================================== */
/* ported from test/test_allocfail_set_field.c                           */
/*                                                                       */
/* Read a directory, and set a tag, under every cumulated memory limit   */
/* up to the one at which it succeeds.  When the value of a tag cannot   */
/* be allocated, the tag must not be reported as set with a NULL value.  */
/* ===================================================================== */

/* Write the test file: a 4x1 image with a 999-byte ImageDescription and
 * an InkSet tag. */
void writeAllocFailFile(MemoryTiff &mem, const std::string &description)
{
    ErrorCapture cap;
    uint8_t row[4] = {0, 1, 2, 3};
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 4), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 1), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(
        TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
        1);
    ASSERT_EQ(
        TIFFSetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, description.c_str()),
        1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_INKSET, INKSET_CMYK), 1);
    ASSERT_EQ(TIFFWriteScanline(tif.get(), row, 0, 0), 1);
}

/* Far above the limit at which the directory is first read in full (under
 * 5000 bytes on a 64-bit build), so that a regression that stops it from
 * ever being read fails instead of looping forever. */
constexpr tmsize_t kAllocFailMaxLimit = 100000;

TEST(Memory, CumulatedAllocLimitNeverLeavesNullTagValue)
{
    const std::string description(999, 'x');
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeAllocFailFile(mem, description));

    /* Open under every cumulated limit until the directory is read in
     * full.  Whenever ImageDescription reports as set, its value must not
     * be NULL. */
    for (tmsize_t limit = 1;; limit++)
    {
        ASSERT_LE(limit, kAllocFailMaxLimit)
            << "directory still not read in full";
        ErrorCapture cap;
        TIFFOpenOptionsSetMaxCumulatedMemAlloc(cap.options(), limit);
        TiffPtr tif = adopt(mem.open("r", cap.options()));
        if (!tif)
        {
            continue;
        }
        int loaded = 0;
        const char *desc = nullptr;
        uint16_t inkset = 0;
        if (TIFFGetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, &desc))
        {
            ASSERT_NE(desc, nullptr)
                << "limit " << limit << ": ImageDescription set to NULL";
            loaded++;
        }
        if (TIFFGetField(tif.get(), TIFFTAG_INKSET, &inkset))
        {
            loaded++;
        }
        if (loaded == 2)
        {
            break;
        }
    }
}

TEST(Memory, FailedSetFieldDoesNotInstallTag)
{
    constexpr tmsize_t limit = 2000;
    const std::string description(static_cast<size_t>(limit), 'x');
    MemoryTiff mem;

    /* TIFFPrintDirectory() needs memory for the InkSet value; its sink is
     * never read.  tmpfile() may legitimately fail (e.g. without the
     * permission to create files), in which case the print is skipped, as
     * in the original program. */
    FilePtr sink(tifftest::openScratchFile());

    /* Set a description of every length with little memory left: once the
     * description no longer fits, a subsequently failing TIFFSetField()
     * must not leave the tag reported as set. */
    bool descriptionRejected = false;
    for (size_t len = 0; len <= description.size() && !descriptionRejected;
         len++)
    {
        ErrorCapture cap;
        TIFFOpenOptionsSetMaxCumulatedMemAlloc(cap.options(), limit);
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        const std::string prefix = description.substr(0, len);
        if (!TIFFSetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, prefix.c_str()))
        {
            descriptionRejected = true;
        }
        else if (!TIFFSetField(tif.get(), TIFFTAG_INKSET, INKSET_CMYK))
        {
            /* TIFFGetField() dereferences the stored value. */
            uint16_t inkset = 0;
            ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_INKSET, &inkset), 0)
                << "InkSet set after a failed TIFFSetField()";
        }
        else if (sink)
        {
            TIFFPrintDirectory(tif.get(), sink.get(), 0);
        }
    }
    EXPECT_TRUE(descriptionRejected)
        << "the description fitted under the limit at every length";
}

} // namespace

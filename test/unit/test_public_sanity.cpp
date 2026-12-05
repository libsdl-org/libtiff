/*
 * Sanity checks for the public API black-box test setup.
 *
 * These tests link the regular libtiff library (not the internals archive)
 * and use only the public tiffio.h interface.
 */

#include <cstdint>
#include <cstring>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_test_support.h"
#include "tiffio.h"

TEST(PublicSanity, GetVersion)
{
    const char *version = TIFFGetVersion();
    ASSERT_NE(version, nullptr);
    EXPECT_NE(std::strstr(version, "LIBTIFF"), nullptr);
}

TEST(PublicSanity, WriteThenReadScanline)
{
    constexpr uint32_t kWidth = 4;
    const std::vector<uint8_t> row = {1, 2, 3, 4};

    tifftest::MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kWidth), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
              1);
    std::vector<uint8_t> buf = row;
    ASSERT_EQ(TIFFWriteScanline(tif, buf.data(), 0, 0), 1);
    TIFFClose(tif);

    tif = mem.open("r");
    ASSERT_NE(tif, nullptr);
    uint32_t width = 0;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &width), 1);
    EXPECT_EQ(width, kWidth);
    std::vector<uint8_t> out(kWidth);
    ASSERT_EQ(TIFFReadScanline(tif, out.data(), 0, 0), 1);
    EXPECT_EQ(out, row);
    TIFFClose(tif);
}

/* ===================================================================== */
/* ported from test/testtypes.c                                          */
/* ===================================================================== */

static_assert(sizeof(int8_t) == 1, "int8_t");
static_assert(sizeof(int16_t) == 2, "int16_t");
static_assert(sizeof(int32_t) == 4, "int32_t");
static_assert(sizeof(int64_t) == 8, "int64_t");
static_assert(sizeof(uint8_t) == 1, "uint8_t");
static_assert(sizeof(uint16_t) == 2, "uint16_t");
static_assert(sizeof(uint32_t) == 4, "uint32_t");
static_assert(sizeof(uint64_t) == 8, "uint64_t");

TEST(PublicSanity, TmsizeMatchesSizeT)
{
    /* tmsize_t is the signed counterpart of size_t. */
    EXPECT_EQ(sizeof(tmsize_t), sizeof(size_t));
}

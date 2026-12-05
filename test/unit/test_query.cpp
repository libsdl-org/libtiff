/*
 * Black-box tests for the handle and version queries (tif_open.c,
 * tif_version.c) and directory printing (tif_print.c): TIFFGetVersion,
 * TIFFIsTiled, TIFFIsByteSwapped, TIFFIsUpSampled, TIFFIsMSB2LSB,
 * TIFFIsBigEndian, TIFFIsBigTIFF and TIFFPrintDirectory.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * All TIFF I/O goes through the in-memory MemoryTiff fixture, and every
 * handle is opened with an ErrorCapture so that no diagnostic reaches
 * stderr.  TIFFPrintDirectory() needs a FILE *, so it prints to a
 * tmpfile() that is read back.
 *
 * The TIFFIsUpSampled() case that returns true needs the JPEG codec, and is
 * skipped when the library was built without it.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <ostream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_test_support.h"
#include "tiffio.h"

namespace
{

using tifftest::ErrorCapture;
using tifftest::MemoryTiff;

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

/* Owns a FILE so that a failed ASSERT cannot leak it.  A deleter type
 * rather than decltype(&std::fclose): taking the address of a standard
 * library function is unspecified, and glibc's attributes on fclose draw
 * -Wignored-attributes when its type is used as a template argument. */
struct FileCloser
{
    void operator()(FILE *fp) const { std::fclose(fp); }
};
using FilePtr = std::unique_ptr<FILE, FileCloser>;

bool hostIsBigEndian()
{
    const uint16_t one = 1;
    uint8_t first;
    std::memcpy(&first, &one, 1);
    return first == 0;
}

/* An 8-bit image of the given size and samples per pixel. */
void setImage(TIFF *tif, uint32_t width, uint32_t length, uint16_t spp,
              uint16_t photometric)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, static_cast<uint16_t>(8)), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, spp), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, photometric), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG,
                           static_cast<uint16_t>(PLANARCONFIG_CONTIG)),
              1);
}

/* A 4x2 8-bit greyscale image in one strip. */
void setGrey(TIFF *tif)
{
    ASSERT_NO_FATAL_FAILURE(
        setImage(tif, 4, 2, 1, static_cast<uint16_t>(PHOTOMETRIC_MINISBLACK)));
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, static_cast<uint32_t>(2)),
              1);
}

/* Write strip 0, filled with zeros, sized by TIFFStripSize(). */
void writeStrip(TIFF *tif)
{
    const tmsize_t size = TIFFStripSize(tif);
    ASSERT_GT(size, 0);
    std::vector<uint8_t> buf(static_cast<size_t>(size), 0);
    ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, buf.data(), size), size);
}

/* Write a 4x2 greyscale stripped image with the given mode. */
void writeGrey(MemoryTiff &mem, ErrorCapture &cap, const char *mode)
{
    TiffPtr tif = adopt(mem.open(mode, cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setGrey(tif.get()));
    ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
}

/* Write a 32x32 greyscale image as four 16x16 tiles. */
void writeTiled(MemoryTiff &mem, ErrorCapture &cap)
{
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(
        tif.get(), 32, 32, 1, static_cast<uint16_t>(PHOTOMETRIC_MINISBLACK)));
    ASSERT_EQ(
        TIFFSetField(tif.get(), TIFFTAG_TILEWIDTH, static_cast<uint32_t>(16)),
        1);
    ASSERT_EQ(
        TIFFSetField(tif.get(), TIFFTAG_TILELENGTH, static_cast<uint32_t>(16)),
        1);
    EXPECT_NE(TIFFIsTiled(tif.get()), 0) << "write handle";
    const tmsize_t size = TIFFTileSize(tif.get());
    ASSERT_GT(size, 0);
    std::vector<uint8_t> buf(static_cast<size_t>(size), 0);
    for (uint32_t t = 0; t < 4; t++)
    {
        ASSERT_EQ(TIFFWriteEncodedTile(tif.get(), t, buf.data(), size), size);
    }
}

/* Print the current directory with the given flags and return the text. */
void printDirectory(TIFF *tif, long flags, std::string &out)
{
    FilePtr fp(std::tmpfile());
    ASSERT_NE(fp, nullptr);
    TIFFPrintDirectory(tif, fp.get(), flags);
    ASSERT_EQ(std::fflush(fp.get()), 0);
    std::rewind(fp.get());
    out.clear();
    char buf[512];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), fp.get())) > 0)
    {
        out.append(buf, n);
    }
    ASSERT_EQ(std::ferror(fp.get()), 0);
}

/* ---------------------------------------------------------------------- */
/* TIFFGetVersion                                                          */
/* ---------------------------------------------------------------------- */

TEST(GetVersion, NonNullStableAndContainsVersion)
{
    const char *v1 = TIFFGetVersion();
    ASSERT_NE(v1, nullptr);
    const char *v2 = TIFFGetVersion();
    /* The same static string is returned each time. */
    EXPECT_EQ(v1, v2);
    EXPECT_STREQ(v1, TIFFLIB_VERSION_STR);
    const std::string s(v1);
    EXPECT_EQ(s.rfind("LIBTIFF, Version ", 0), 0u) << s;
    EXPECT_NE(s.find(TIFFLIB_VERSION_STR_MAJ_MIN_MIC), std::string::npos) << s;
}

/* ---------------------------------------------------------------------- */
/* TIFFIsTiled                                                             */
/* ---------------------------------------------------------------------- */

TEST(IsTiled, FalseForStrippedImage)
{
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setGrey(tif.get()));
        EXPECT_EQ(TIFFIsTiled(tif.get()), 0) << "write handle";
        ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
    }
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFIsTiled(tif.get()), 0) << "read handle";
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST(IsTiled, TrueForTiledImage)
{
    MemoryTiff mem;
    ErrorCapture cap;
    /* writeTiled() checks the write handle once the tile size is set. */
    ASSERT_NO_FATAL_FAILURE(writeTiled(mem, cap));
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_NE(TIFFIsTiled(tif.get()), 0) << "read handle";
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ---------------------------------------------------------------------- */
/* TIFFIsBigEndian, TIFFIsByteSwapped, TIFFIsBigTIFF                       */
/* ---------------------------------------------------------------------- */

struct Variant
{
    const char *name;
    const char *mode;
    bool bigTiff;
    bool bigEndian;
};

const Variant kVariants[] = {
    {"ClassicLE", "wl", false, false},
    {"ClassicBE", "wb", false, true},
    {"BigTiffLE", "w8l", true, false},
    {"BigTiffBE", "w8b", true, true},
};

/* Name the variant in failure messages rather than dumping its bytes. */
void PrintTo(const Variant &v, std::ostream *os) { *os << v.name; }

class FileFormatQuery : public ::testing::TestWithParam<Variant>
{
  protected:
    void checkQueries(TIFF *tif)
    {
        const Variant &v = GetParam();
        EXPECT_EQ(TIFFIsBigEndian(tif) != 0, v.bigEndian);
        EXPECT_EQ(TIFFIsBigTIFF(tif) != 0, v.bigTiff);
        EXPECT_EQ(TIFFIsByteSwapped(tif) != 0,
                  v.bigEndian != hostIsBigEndian());
        /* 'l' and 'b' select the byte order only, not the bit fill order. */
        EXPECT_NE(TIFFIsMSB2LSB(tif), 0);
    }

    MemoryTiff mem_;
    ErrorCapture cap_;
};

TEST_P(FileFormatQuery, MatchesWriteMode)
{
    {
        TiffPtr tif = adopt(mem_.open(GetParam().mode, cap_.options()));
        ASSERT_NE(tif, nullptr);
        {
            SCOPED_TRACE("write handle");
            checkQueries(tif.get());
        }
        ASSERT_NO_FATAL_FAILURE(setGrey(tif.get()));
        ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
    }
    /* Anchor the fixture: the header really has the expected byte order. */
    ASSERT_GE(mem_.data().size(), 2u);
    EXPECT_EQ(mem_.data()[0],
              static_cast<uint8_t>(GetParam().bigEndian ? 'M' : 'I'));
    {
        TiffPtr tif = adopt(mem_.open("r", cap_.options()));
        ASSERT_NE(tif, nullptr);
        SCOPED_TRACE("read handle");
        checkQueries(tif.get());
    }
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

INSTANTIATE_TEST_SUITE_P(Variants, FileFormatQuery,
                         ::testing::ValuesIn(kVariants),
                         [](const ::testing::TestParamInfo<Variant> &info)
                         { return std::string(info.param.name); });

TEST(FileFormatQueryDefault, NativeByteOrderClassicWhenUnspecified)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFIsBigEndian(tif.get()) != 0, hostIsBigEndian());
    EXPECT_EQ(TIFFIsByteSwapped(tif.get()), 0);
    EXPECT_EQ(TIFFIsBigTIFF(tif.get()), 0);
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ---------------------------------------------------------------------- */
/* TIFFIsMSB2LSB                                                           */
/* ---------------------------------------------------------------------- */

TEST(IsMSB2LSB, TrueByDefault)
{
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_NE(TIFFIsMSB2LSB(tif.get()), 0) << "write handle";
        ASSERT_NO_FATAL_FAILURE(setGrey(tif.get()));
        ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
    }
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_NE(TIFFIsMSB2LSB(tif.get()), 0) << "read handle";
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* The 'L' and 'B' mode letters select the bit fill order of the handle. */
TEST(IsMSB2LSB, FollowsFillOrderModeLetter)
{
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("wL", cap.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFIsMSB2LSB(tif.get()), 0) << "wL";
        ASSERT_NO_FATAL_FAILURE(setGrey(tif.get()));
        ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
    }
    {
        TiffPtr tif = adopt(mem.open("rL", cap.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFIsMSB2LSB(tif.get()), 0) << "rL";
    }
    {
        TiffPtr tif = adopt(mem.open("rB", cap.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_NE(TIFFIsMSB2LSB(tif.get()), 0) << "rB";
    }
    {
        /* The last fill-order letter wins. */
        TiffPtr tif = adopt(mem.open("rLB", cap.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_NE(TIFFIsMSB2LSB(tif.get()), 0) << "rLB";
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * Surprise: TIFFIsMSB2LSB() reports the handle's fill order, chosen by the
 * open mode, and not the FillOrder tag of the directory.  A file written
 * with FillOrder = LSB2MSB still reports MSB2LSB, on both the write handle
 * and a default read handle, although the tag reads back as LSB2MSB.
 */
TEST(IsMSB2LSB, IndependentOfFillOrderTag)
{
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setGrey(tif.get()));
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_FILLORDER,
                               static_cast<uint16_t>(FILLORDER_LSB2MSB)),
                  1);
        EXPECT_NE(TIFFIsMSB2LSB(tif.get()), 0) << "write handle";
        ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
    }
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    uint16_t fillOrder = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_FILLORDER, &fillOrder), 1);
    EXPECT_EQ(fillOrder, FILLORDER_LSB2MSB);
    EXPECT_NE(TIFFIsMSB2LSB(tif.get()), 0) << "read handle";
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ---------------------------------------------------------------------- */
/* TIFFIsUpSampled                                                         */
/* ---------------------------------------------------------------------- */

TEST(IsUpSampled, FalseForPlainRGB)
{
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(
            tif.get(), 4, 2, 3, static_cast<uint16_t>(PHOTOMETRIC_RGB)));
        EXPECT_EQ(TIFFIsUpSampled(tif.get()), 0) << "write handle";
        ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
    }
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFIsUpSampled(tif.get()), 0) << "read handle";
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* Uncompressed subsampled YCbCr is returned as stored, not up-sampled. */
TEST(IsUpSampled, FalseForUncompressedSubsampledYCbCr)
{
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(
            tif.get(), 16, 16, 3, static_cast<uint16_t>(PHOTOMETRIC_YCBCR)));
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_YCBCRSUBSAMPLING,
                               static_cast<uint16_t>(2),
                               static_cast<uint16_t>(2)),
                  1);
        EXPECT_EQ(TIFFIsUpSampled(tif.get()), 0) << "write handle";
        ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
    }
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFIsUpSampled(tif.get()), 0) << "read handle";
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * Subsampled YCbCr JPEG is up-sampled exactly while the JPEGCOLORMODE
 * pseudo-tag is JPEGCOLORMODE_RGB (the library converts to RGB).  The
 * default, JPEGCOLORMODE_RAW, returns the subsampled data as stored.  The
 * strip size reflects the up-sampling, as tif_jpeg.c documents.
 */
TEST(IsUpSampled, TrueForYCbCrJpegWithRGBColorMode)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_JPEG))
    {
        GTEST_SKIP() << "JPEG codec not configured";
    }

    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION,
                               static_cast<uint16_t>(COMPRESSION_JPEG)),
                  1);
        ASSERT_NO_FATAL_FAILURE(setImage(
            tif.get(), 16, 16, 3, static_cast<uint16_t>(PHOTOMETRIC_YCBCR)));
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_YCBCRSUBSAMPLING,
                               static_cast<uint16_t>(2),
                               static_cast<uint16_t>(2)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ROWSPERSTRIP,
                               static_cast<uint32_t>(16)),
                  1);
        EXPECT_EQ(TIFFIsUpSampled(tif.get()), 0) << "write handle, raw";
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_JPEGCOLORMODE,
                               static_cast<int>(JPEGCOLORMODE_RGB)),
                  1);
        EXPECT_NE(TIFFIsUpSampled(tif.get()), 0) << "write handle, RGB";
        /* writeStrip() sizes its RGB input by the up-sampled strip size. */
        EXPECT_EQ(TIFFStripSize(tif.get()), 16 * 16 * 3);
        ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
    }
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    /* The colour mode is a pseudo-tag: a read handle starts raw. */
    EXPECT_EQ(TIFFIsUpSampled(tif.get()), 0) << "read handle, raw";
    const tmsize_t rawSize = TIFFStripSize(tif.get());
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_JPEGCOLORMODE,
                           static_cast<int>(JPEGCOLORMODE_RGB)),
              1);
    EXPECT_NE(TIFFIsUpSampled(tif.get()), 0) << "read handle, RGB";
    EXPECT_EQ(TIFFStripSize(tif.get()), 16 * 16 * 3);
    EXPECT_LT(rawSize, TIFFStripSize(tif.get()));
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_JPEGCOLORMODE,
                           static_cast<int>(JPEGCOLORMODE_RAW)),
              1);
    EXPECT_EQ(TIFFIsUpSampled(tif.get()), 0) << "read handle, raw again";
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ---------------------------------------------------------------------- */
/* TIFFPrintDirectory                                                      */
/* ---------------------------------------------------------------------- */

TEST(PrintDirectory, DefaultFlagsPrintsDimensions)
{
    MemoryTiff mem;
    ErrorCapture cap;
    ASSERT_NO_FATAL_FAILURE(writeGrey(mem, cap, "w"));
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::string out;
    ASSERT_NO_FATAL_FAILURE(printDirectory(tif.get(), TIFFPRINT_NONE, out));
    EXPECT_FALSE(out.empty());
    EXPECT_NE(out.find("Image Width: 4 Image Length: 2"), std::string::npos)
        << out;
    /* Without TIFFPRINT_STRIPS the strip table is not listed. */
    EXPECT_EQ(out.find("Strips:"), std::string::npos) << out;
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST(PrintDirectory, StripsFlagListsStrips)
{
    MemoryTiff mem;
    ErrorCapture cap;
    ASSERT_NO_FATAL_FAILURE(writeGrey(mem, cap, "w"));
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::string out;
    ASSERT_NO_FATAL_FAILURE(printDirectory(tif.get(), TIFFPRINT_STRIPS, out));
    EXPECT_NE(out.find("Image Width: 4 Image Length: 2"), std::string::npos)
        << out;
    EXPECT_NE(out.find("1 Strips:"), std::string::npos) << out;
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST(PrintDirectory, StripsFlagListsTilesForTiledImage)
{
    MemoryTiff mem;
    ErrorCapture cap;
    ASSERT_NO_FATAL_FAILURE(writeTiled(mem, cap));
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::string out;
    ASSERT_NO_FATAL_FAILURE(printDirectory(tif.get(), TIFFPRINT_STRIPS, out));
    EXPECT_NE(out.find("Image Width: 32 Image Length: 32"), std::string::npos)
        << out;
    EXPECT_NE(out.find("4 Tiles:"), std::string::npos) << out;
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

} // namespace

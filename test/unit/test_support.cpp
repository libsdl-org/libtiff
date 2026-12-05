/*
 * Unit tests for the shared test support library (tiff_test_support).
 */

#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tiff_test_support.h"
#include "tiffio.h"

namespace
{

constexpr uint32_t kWidth = 8;
constexpr uint32_t kLength = 4;

// Write a minimal 8x4 8-bit greyscale single-strip image.
void writeImage(TIFF *tif, const std::vector<uint8_t> &pixels)
{
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kWidth), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kLength), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kLength), 1);
    ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0,
                                    const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
}

std::vector<uint8_t> makePixels()
{
    std::vector<uint8_t> pixels(kWidth * kLength);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>(i * 7 + 3);
    }
    return pixels;
}

void expectReadBack(TIFF *tif, const std::vector<uint8_t> &pixels)
{
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(pixels.size());
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, pixels);
}

// Set the fields of a minimal 8x4 8-bit greyscale single-strip image
// without writing any data.
void setImageFields(TIFF *tif)
{
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kWidth), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kLength), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kLength), 1);
}

/* A recognisable global handler that ignores its message. */
void sentinelHandler(const char *, const char *, va_list) {}

} // namespace

TEST(MemoryTiff, WriteReadRoundTrip)
{
    tifftest::MemoryTiff mem;
    const std::vector<uint8_t> pixels = makePixels();

    TIFF *w = mem.open("w");
    writeImage(w, pixels);
    TIFFClose(w);
    EXPECT_FALSE(mem.data().empty());

    TIFF *r = mem.open("r");
    expectReadBack(r, pixels);
    if (r)
    {
        TIFFClose(r);
    }
}

TEST(MemoryTiff, ReadsBigEndian)
{
    tifftest::MemoryTiff mem;
    const std::vector<uint8_t> pixels = makePixels();

    TIFF *w = mem.open("wb");
    writeImage(w, pixels);
    TIFFClose(w);

    ASSERT_GE(mem.data().size(), 4u);
    EXPECT_EQ(mem.data()[0], 'M');
    EXPECT_EQ(mem.data()[1], 'M');

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    const uint16_t one = 1;
    const bool hostBigEndian = *reinterpret_cast<const uint8_t *>(&one) == 0;
    EXPECT_EQ(TIFFIsByteSwapped(r) != 0, !hostBigEndian);
    expectReadBack(r, pixels);
    TIFFClose(r);
}

TEST(MemoryTiffFaults, WriteFaultFailsTheWriteAndResetClears)
{
    tifftest::MemoryTiff mem;
    const std::vector<uint8_t> pixels = makePixels();
    tifftest::ErrorCapture capture;

    TIFF *w = mem.open("w", capture.options());
    setImageFields(w);

    mem.failWritesAfter(0);
    EXPECT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_FALSE(capture.errors().empty());

    mem.resetFaults();
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);

    TIFF *r = mem.open("r");
    expectReadBack(r, pixels);
    if (r)
    {
        TIFFClose(r);
    }
}

TEST(MemoryTiffFaults, ReadFaultFailsTheRead)
{
    tifftest::MemoryTiff mem;
    const std::vector<uint8_t> pixels = makePixels();

    TIFF *w = mem.open("w");
    writeImage(w, pixels);
    TIFFClose(w);

    tifftest::ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    mem.failReadsAfter(0);
    std::vector<uint8_t> out(pixels.size());
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_FALSE(capture.errors().empty());
    TIFFClose(r);

    /* The file itself is intact once the fault is cleared. */
    mem.resetFaults();
    TIFF *again = mem.open("r");
    expectReadBack(again, pixels);
    if (again)
    {
        TIFFClose(again);
    }
}

TEST(MemoryTiffFaults, SeekFaultFailsTheRead)
{
    tifftest::MemoryTiff mem;
    const std::vector<uint8_t> pixels = makePixels();

    TIFF *w = mem.open("w");
    writeImage(w, pixels);
    TIFFClose(w);

    tifftest::ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    mem.failSeeksAfter(0);
    std::vector<uint8_t> out(pixels.size());
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    mem.resetFaults();
    TIFFClose(r);
}

TEST(MemoryTiffFaults, FaultsAllowTheConfiguredNumberOfCalls)
{
    tifftest::MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);

    /* Drive the client procedures directly for call-exact checks. */
    thandle_t h = TIFFClientdata(tif);
    TIFFReadWriteProc writeProc = TIFFGetWriteProc(tif);
    TIFFReadWriteProc readProc = TIFFGetReadProc(tif);
    TIFFSeekProc seekProc = TIFFGetSeekProc(tif);
    uint8_t buf[4] = {1, 2, 3, 4};

    mem.failWritesAfter(2);
    EXPECT_EQ(writeProc(h, buf, 4), 4);
    EXPECT_EQ(writeProc(h, buf, 4), 4);
    EXPECT_EQ(writeProc(h, buf, 4), -1);
    EXPECT_EQ(writeProc(h, buf, 4), -1); /* stays failed */
    mem.resetFaults();
    EXPECT_EQ(writeProc(h, buf, 4), 4);

    mem.failSeeksAfter(1);
    EXPECT_NE(seekProc(h, 0, SEEK_SET), static_cast<toff_t>(-1));
    EXPECT_EQ(seekProc(h, 0, SEEK_SET), static_cast<toff_t>(-1));

    mem.failReadsAfter(0);
    EXPECT_EQ(readProc(h, buf, 4), -1);

    mem.resetFaults();
    TIFFClose(tif);
}

TEST(MemoryTiffFaults, CallCountersObserveTraffic)
{
    tifftest::MemoryTiff mem;
    EXPECT_EQ(mem.readCalls(), 0u);
    EXPECT_EQ(mem.writeCalls(), 0u);
    EXPECT_EQ(mem.seekCalls(), 0u);

    const std::vector<uint8_t> pixels = makePixels();
    TIFF *w = mem.open("w");
    writeImage(w, pixels);
    TIFFClose(w);
    EXPECT_GT(mem.writeCalls(), 0u);
    EXPECT_GT(mem.seekCalls(), 0u);

    const uint64_t readsBefore = mem.readCalls();
    TIFF *r = mem.open("r");
    expectReadBack(r, pixels);
    if (r)
    {
        TIFFClose(r);
    }
    EXPECT_GT(mem.readCalls(), readsBefore);
}

TEST(MemoryTiffMap, MappedOpenUsesTheMapping)
{
    tifftest::MemoryTiff mem;
    const std::vector<uint8_t> pixels = makePixels();

    TIFF *w = mem.open("w");
    writeImage(w, pixels);
    TIFFClose(w);

    mem.enableMap(true);
    TIFF *r = mem.open("rM");
    ASSERT_NE(r, nullptr);
    EXPECT_GT(mem.mapCalls(), 0u);
    expectReadBack(r, pixels);
    TIFFClose(r);
    EXPECT_EQ(mem.unmapCalls(), mem.mapCalls());
}

TEST(MemoryTiffMap, NotMappedUnlessEnabled)
{
    tifftest::MemoryTiff mem;
    const std::vector<uint8_t> pixels = makePixels();

    TIFF *w = mem.open("w");
    writeImage(w, pixels);
    TIFFClose(w);

    TIFF *r = mem.open("rM");
    expectReadBack(r, pixels);
    if (r)
    {
        TIFFClose(r);
    }
    EXPECT_EQ(mem.mapCalls(), 0u);
    EXPECT_EQ(mem.unmapCalls(), 0u);
}

TEST(ErrorCapture, CapturesError)
{
    tifftest::MemoryTiff mem;
    const char junk[] = "this is definitely not a TIFF file";
    mem.data().assign(junk, junk + sizeof(junk));

    tifftest::ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    EXPECT_TRUE(capture.errorsContain("Not a TIFF"));
    EXPECT_FALSE(capture.errorsContain("no such message"));
    EXPECT_TRUE(capture.warnings().empty());
}

TEST(IsDiag, ChecksModuleAndPhrases)
{
    using tifftest::isDiag;
    EXPECT_TRUE(isDiag("Mod: alpha beta", "Mod", {}));
    EXPECT_TRUE(isDiag("Mod: alpha beta", "Mod", {"alpha", "beta"}));
    /* The reporting module must prefix the message... */
    EXPECT_FALSE(isDiag("Other: alpha", "Mod", {"alpha"}));
    EXPECT_FALSE(isDiag("prefix Mod: alpha", "Mod", {"alpha"}));
    /* ...and every phrase must appear. */
    EXPECT_FALSE(isDiag("Mod: alpha beta", "Mod", {"alpha", "gamma"}));
}

TEST(GlobalDiagnostics, RecordsErrorsAndWarnings)
{
    tifftest::GlobalDiagnostics guard;
    TIFFError("Mod", "an %s", "error");
    TIFFWarning("Mod", "a %s", "warning");
    ASSERT_EQ(guard.errors().size(), 1u);
    EXPECT_EQ(guard.errors()[0], "Mod: an error");
    ASSERT_EQ(guard.warnings().size(), 1u);
    EXPECT_EQ(guard.warnings()[0], "Mod: a warning");
    EXPECT_TRUE(tifftest::GlobalDiagnostics::errorsContain("an error"));
    EXPECT_FALSE(tifftest::GlobalDiagnostics::errorsContain("a warning"));
}

TEST(GlobalDiagnostics, RestoresTheHandlersItReplaced)
{
    const TIFFErrorHandler prevError = TIFFSetErrorHandler(sentinelHandler);
    const TIFFErrorHandler prevWarning = TIFFSetWarningHandler(sentinelHandler);
    {
        tifftest::GlobalDiagnostics guard;
        TIFFError("Mod", "captured, not passed to the sentinel");
        EXPECT_EQ(guard.errors().size(), 1u);
    }
    /* Destruction put the sentinel handlers back. */
    EXPECT_EQ(TIFFSetErrorHandler(prevError), sentinelHandler);
    EXPECT_EQ(TIFFSetWarningHandler(prevWarning), sentinelHandler);
}

/* ---- tiff_image_compare.h: decoding and comparing whole images ---- */

TEST(ImageCompare, DecodeRgbaReadsDistributedImage)
{
    std::string error;
    std::optional<tifftest::DecodedImage> image =
        tifftest::decodeRGBA(tifftest::imagePath("rgb-3c-8b.tiff"), 0, &error);
    ASSERT_TRUE(image.has_value()) << error;
    EXPECT_TRUE(error.empty());
    EXPECT_GT(image->width, 0u);
    EXPECT_GT(image->height, 0u);
    EXPECT_EQ(image->pixels.size(),
              static_cast<size_t>(image->width) * image->height);
}

TEST(ImageCompare, DecodeRgbaFailsOnMissingFile)
{
    std::string error;
    std::optional<tifftest::DecodedImage> image =
        tifftest::decodeRGBA("image_compare_no_such_file.tiff", 0, &error);
    EXPECT_FALSE(image.has_value());
    EXPECT_FALSE(error.empty());
}

TEST(ImageCompare, IdenticalImagesCompareEqual)
{
    tifftest::DecodedImage a{2, 2, {1u, 2u, 3u, 4u}};
    tifftest::DecodedImage b{2, 2, {1u, 2u, 3u, 4u}};
    EXPECT_TRUE(tifftest::imagesIdentical(a, b));
}

TEST(ImageCompare, DifferingPixelFailsWithCoordinates)
{
    tifftest::DecodedImage a{2, 2, {1u, 2u, 3u, 4u}};
    tifftest::DecodedImage b{2, 2, {1u, 2u, 99u, 4u}};
    testing::AssertionResult result = tifftest::imagesIdentical(a, b);
    EXPECT_FALSE(result);
    /* The failure names the first differing pixel's coordinates: (0, 1)
     * in row-major order. */
    EXPECT_NE(std::string(result.message()).find("(0, 1)"), std::string::npos)
        << result.message();
}

TEST(ImageCompare, CloseToleranceBounds)
{
    /* Channel difference of exactly 5 in the red channel. */
    tifftest::DecodedImage a{1, 1, {0x01020304u}};
    tifftest::DecodedImage b{1, 1, {0x01020309u}};
    EXPECT_TRUE(tifftest::imagesClose(a, b, 5));
    EXPECT_FALSE(tifftest::imagesClose(a, b, 4));
}

TEST(ImageCompare, CloseRejectsDifferingGeometry)
{
    tifftest::DecodedImage a{2, 1, {1u, 2u}};
    tifftest::DecodedImage b{1, 2, {1u, 2u}};
    EXPECT_FALSE(tifftest::imagesClose(a, b, 255));
    EXPECT_FALSE(tifftest::imagesIdentical(a, b));
}

TEST(ImageCompare, StructurallySoundAcceptsDistributedImage)
{
    EXPECT_TRUE(
        tifftest::structurallySound(tifftest::imagePath("rgb-3c-8b.tiff")));
}

TEST(ImageCompare, StructurallySoundRejectsMissingFile)
{
    EXPECT_FALSE(
        tifftest::structurallySound("image_compare_no_such_file.tiff"));
}

TEST(ImageCompare, DirectoryCountOnMultiPageFile)
{
    const char *path = "support_image_compare_two_pages.tiff";
    TIFF *tif = TIFFOpen(path, "w");
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> pixels = makePixels();
    for (int page = 0; page < 2; page++)
    {
        writeImage(tif, pixels);
        ASSERT_EQ(TIFFWriteDirectory(tif), 1);
    }
    TIFFClose(tif);

    EXPECT_EQ(tifftest::directoryCount(path), 2u);
    EXPECT_TRUE(tifftest::structurallySound(path));

    std::string error;
    std::optional<tifftest::DecodedImage> page1 =
        tifftest::decodeRGBA(path, 1, &error);
    ASSERT_TRUE(page1.has_value()) << error;
    EXPECT_EQ(page1->width, kWidth);
    EXPECT_EQ(page1->height, kLength);

    std::remove(path);
}

/*
 * Unit tests for the shared test support library (tiff_test_support).
 */

#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <vector>

#include <gtest/gtest.h>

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
        pixels[i] = static_cast<uint8_t>(i * 7 + 3);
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
        TIFFClose(r);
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

TEST(ErrorCapture, CapturesError)
{
    tifftest::MemoryTiff mem;
    const char junk[] = "this is definitely not a TIFF file";
    mem.data().assign(junk, junk + sizeof(junk));

    tifftest::ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    EXPECT_EQ(tif, nullptr);
    if (tif)
        TIFFClose(tif);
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

/*
 * Black-box tests of the CCITT fax codecs (tif_fax3.c) through the
 * public API: Group 3 (COMPRESSION_CCITTFAX3), Group 4
 * (COMPRESSION_CCITTFAX4) and the modified-Huffman RLE variants
 * (COMPRESSION_CCITTRLE and COMPRESSION_CCITTRLEW).
 *
 * These tests characterise the current behaviour before any internal
 * refactoring.  Where behaviour is surprising, or a known defect is
 * involved, it is pinned with a comment rather than asserting what might be
 * preferable.
 *
 * Decoder robustness is tested with hand-assembled strips (RawTiff),
 * which the library's writer could not produce.
 */

#include <algorithm>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiff_test_support.h"
#include "tiffio.h"
#include <iomanip>

using tifftest::ErrorCapture;
using tifftest::isDiag;
using tifftest::MemoryTiff;
using tifftest::RawTiff;

namespace
{

/* The signature required of a TIFFTAG_FAXFILLFUNC value (tiff.h
 * documents the tag; the typedef lives in the non-installed
 * tif_fax3.h, so it is restated here). */
using FaxFillFunc = void (*)(unsigned char *, uint32_t *, uint32_t *, uint32_t);

constexpr uint16_t kAllSchemes[] = {
    COMPRESSION_CCITTRLE,
    COMPRESSION_CCITTFAX3,
    COMPRESSION_CCITTFAX4,
    COMPRESSION_CCITTRLEW,
};

/* All four schemes are provided by tif_fax3.c behind the single CCITT
 * build option, but each fixture checks its own scheme regardless. */
class Fax : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        for (uint16_t scheme : kAllSchemes)
        {
            if (!TIFFIsCODECConfigured(scheme))
            {
                GTEST_SKIP() << "CCITT codec " << scheme << " not configured";
            }
        }
    }
};

class Fax3 : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_CCITTFAX3))
        {
            GTEST_SKIP() << "CCITT Group 3 codec not configured";
        }
    }
};

class Fax4 : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_CCITTFAX4))
        {
            GTEST_SKIP() << "CCITT Group 4 codec not configured";
        }
    }
};

class FaxRle : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_CCITTRLE))
        {
            GTEST_SKIP() << "CCITT RLE codec not configured";
        }
    }
};

class FaxRlew : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_CCITTRLEW))
        {
            GTEST_SKIP() << "CCITT RLE/W codec not configured";
        }
    }
};

size_t rowBytes(uint32_t width) { return (width + 7) / 8; }

/* Mask for the pixel bits of a row's final byte; the remaining bits
 * are padding that the decoder leaves untouched (see
 * DecoderLeavesRowPaddingBitsUntouched). */
uint8_t lastByteMask(uint32_t width)
{
    return width % 8 ? static_cast<uint8_t>(0xFF << (8 - width % 8)) : 0xFF;
}

/* Set the fields of a width x length bilevel fax image. */
void setFaxFields(TIFF *tif, uint16_t compression, uint32_t width,
                  uint32_t length, uint32_t rowsPerStrip)
{
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISWHITE),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, compression), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip), 1);
}

/* A recognisable pattern of alternating black/white runs (3 black,
 * 4 white) shifted one pixel per row: it exercises horizontal,
 * vertical and pass coding modes and never degenerates to all-white. */
bool patternPixel(uint32_t x, uint32_t y) { return (x + y) % 7 < 3; }

/* The pattern as packed MSB-first rows, padding bits zero. */
std::vector<uint8_t> patternRows(uint32_t width, uint32_t length)
{
    const size_t stride = rowBytes(width);
    std::vector<uint8_t> pixels(stride * length, 0);
    for (uint32_t y = 0; y < length; y++)
    {
        for (uint32_t x = 0; x < width; x++)
        {
            if (patternPixel(x, y))
            {
                pixels[y * stride + x / 8] |=
                    static_cast<uint8_t>(0x80 >> (x % 8));
            }
        }
    }
    return pixels;
}

/* Write `pixels` (packed rows) as a fax image of the given scheme. */
void writeFaxImage(MemoryTiff &mem, uint16_t compression, uint32_t width,
                   uint32_t length, uint32_t rowsPerStrip,
                   const uint8_t *pixels, uint32_t group3options = 0)
{
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFaxFields(w, compression, width, length, rowsPerStrip);
    if (group3options != 0)
    {
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_GROUP3OPTIONS, group3options), 1);
    }
    const size_t stride = rowBytes(width);
    for (uint32_t y = 0; y < length; y++)
    {
        ASSERT_EQ(TIFFWriteScanline(
                      w, const_cast<uint8_t *>(&pixels[y * stride]), y, 0),
                  1)
            << "row " << y;
    }
    TIFFClose(w);
}

void writeFaxImage(MemoryTiff &mem, uint16_t compression, uint32_t width,
                   uint32_t length, uint32_t rowsPerStrip,
                   const std::vector<uint8_t> &pixels,
                   uint32_t group3options = 0)
{
    writeFaxImage(mem, compression, width, length, rowsPerStrip, pixels.data(),
                  group3options);
}

/* Read the image back row by row and compare with `pixels`, masking
 * the padding bits of each row's final byte, which do not round-trip
 * (the decoder leaves them as they were in the caller's buffer). */
void expectImage(MemoryTiff &mem, uint32_t width, uint32_t length,
                 const std::vector<uint8_t> &pixels)
{
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    const size_t stride = rowBytes(width);
    const uint8_t mask = lastByteMask(width);
    for (uint32_t y = 0; y < length; y++)
    {
        std::vector<uint8_t> row(stride, 0xAA);
        ASSERT_EQ(TIFFReadScanline(r, row.data(), y, 0), 1) << "row " << y;
        row.back() &= mask;
        std::vector<uint8_t> want(
            pixels.begin() + static_cast<std::ptrdiff_t>(y * stride),
            pixels.begin() + static_cast<std::ptrdiff_t>((y + 1) * stride));
        want.back() &= mask;
        EXPECT_EQ(row, want) << "row " << y;
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

/* Write and read back the pattern at non-byte-multiple and wide row
 * widths; multi-row strips unless rowsPerStrip says otherwise. */
void roundTripPattern(uint16_t compression, uint32_t rowsPerStrip,
                      uint32_t group3options = 0)
{
    constexpr uint32_t kLength = 8;
    for (uint32_t width : {5u, 13u, 31u, 133u})
    {
        SCOPED_TRACE("width " + std::to_string(width));
        const std::vector<uint8_t> pixels = patternRows(width, kLength);
        MemoryTiff mem;
        writeFaxImage(mem, compression, width, kLength, rowsPerStrip, pixels,
                      group3options);
        expectImage(mem, width, kLength, pixels);
    }
}

/* Build a one-IFD fax file around a hand-assembled strip. */
void buildFaxFile(MemoryTiff &mem, uint16_t compression,
                  const std::vector<uint8_t> &strip, uint32_t width,
                  uint32_t length, uint32_t rowsPerStrip,
                  uint32_t group3options = 0)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t data = raw.addData(strip.data(), strip.size());
    std::vector<RawTiff::Entry> entries = {
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {width}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {length}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {1}),
        raw.entryShort(TIFFTAG_COMPRESSION, {compression}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISWHITE}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {rowsPerStrip}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS,
                      {static_cast<uint32_t>(strip.size())}),
    };
    if (group3options != 0)
    {
        entries.push_back(
            raw.entryLong(TIFFTAG_GROUP3OPTIONS, {group3options}));
    }
    raw.addIfd(entries);
    mem.data() = raw.bytes();
}

/* Assemble a strip from code words, most significant bit first. */
class FaxBits
{
  public:
    void put(uint32_t code, int length)
    {
        for (int i = length - 1; i >= 0; i--)
        {
            if (nbits_ % 8 == 0)
            {
                bytes_.push_back(0);
            }
            if ((code >> i) & 1)
            {
                bytes_.back() |= static_cast<uint8_t>(0x80 >> (nbits_ % 8));
            }
            nbits_++;
        }
    }
    void repeat(uint32_t code, int length, size_t count)
    {
        for (size_t i = 0; i < count; i++)
        {
            put(code, length);
        }
    }
    /* The strip, with some zero bytes after the last code. */
    std::vector<uint8_t> bytes() const
    {
        std::vector<uint8_t> out = bytes_;
        out.resize(out.size() + 16, 0);
        return out;
    }

  private:
    std::vector<uint8_t> bytes_;
    size_t nbits_ = 0;
};

/* Code words used by the hand-assembled strips below (T.4 and T.6). */
constexpr uint32_t kMakeup2560 = 0x01F; /* 12 bits, white and black */
constexpr uint32_t kWhite0 = 0x35;      /* 8 bits */
constexpr uint32_t kBlack0 = 0x37;      /* 10 bits */
constexpr uint32_t kHorizontal = 0x1;   /* 3 bits */
constexpr uint32_t kVL1 = 0x2;          /* 3 bits */
constexpr uint32_t kEol = 0x001;        /* 12 bits */

/* Long rows of makeup codes need a wide image, and enough rows that the
 * strip is not rejected as larger than the image could need. */
constexpr uint32_t kMakeupWidth = 64000; /* a multiple of 2560 */
constexpr uint32_t kMakeupLength = 40;

/* 838861 makeup codes of 2560 add up to 2^31 + 512, which no longer fits
 * in the decoder's int run position. */
constexpr size_t kWrapMakeups = 838861;

/* A two-dimensional strip (#1128) whose row 0 is all black, so that row
 * 1's reference line starts with a zero-length white run.  Row 1 is a
 * horizontal-mode white run of kWrapMakeups makeup codes, followed by two
 * VL1 codes.  If the run position wraps negative, each VL1 code moves the
 * reference cursor back one entry without advancing it again, and the
 * second reads before the start of the run array.  With group3, each row
 * starts with an EOL code and the tag bit for 2-D coding. */
std::vector<uint8_t> makeupWrapStrip(bool group3)
{
    FaxBits b;
    if (group3)
    {
        b.put(kEol, 12);
        b.put(0, 1);
    }
    b.put(kHorizontal, 3);
    b.put(kWhite0, 8);
    b.repeat(kMakeup2560, 12, kMakeupWidth / 2560);
    b.put(kBlack0, 10);
    if (group3)
    {
        b.put(kEol, 12);
        b.put(0, 1);
    }
    b.put(kHorizontal, 3);
    b.repeat(kMakeup2560, 12, kWrapMakeups);
    b.put(kWhite0, 8);
    b.put(kBlack0, 10);
    b.put(kVL1, 3);
    b.put(kVL1, 3);
    return b.bytes();
}

/* Decode the strip of a makeupWrapStrip() file, which fails because the
 * strip ends long before the last row.  Row 0 is all black and row 1,
 * whose white run is far longer than the row, is all white. */
void expectMakeupWrapRejected(uint16_t compression, uint32_t group3options,
                              bool group3)
{
    MemoryTiff mem;
    buildFaxFile(mem, compression, makeupWrapStrip(group3), kMakeupWidth,
                 kMakeupLength, kMakeupLength, group3options);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    const size_t stride = rowBytes(kMakeupWidth);
    std::vector<uint8_t> out(stride * kMakeupLength, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_EQ(std::count(out.begin(), out.begin() + stride, 0xFF),
              static_cast<std::ptrdiff_t>(stride));
    EXPECT_EQ(std::count(out.begin() + stride, out.begin() + 2 * stride, 0),
              static_cast<std::ptrdiff_t>(stride));
    TIFFClose(r);
}

/* The encoded bytes of strip `strip` of the file held by `mem`. */
std::vector<uint8_t> rawStripBytes(MemoryTiff &mem, uint32_t strip)
{
    TIFF *r = mem.open("r");
    EXPECT_NE(r, nullptr);
    if (r == nullptr)
    {
        return {};
    }
    const tmsize_t rawSize = TIFFRawStripSize(r, strip);
    EXPECT_GT(rawSize, 0);
    std::vector<uint8_t> raw(static_cast<size_t>(rawSize));
    EXPECT_EQ(TIFFReadRawStrip(r, strip, raw.data(), rawSize), rawSize);
    TIFFClose(r);
    return raw;
}

} // namespace

TEST_F(Fax, AllSchemesAreRegistered)
{
    struct Scheme
    {
        uint16_t compression;
        const char *name;
    };
    const Scheme schemes[] = {
        {COMPRESSION_CCITTRLE, "CCITT RLE"},
        {COMPRESSION_CCITTRLEW, "CCITT RLE/W"},
        {COMPRESSION_CCITTFAX3, "CCITT Group 3"},
        {COMPRESSION_CCITTFAX4, "CCITT Group 4"},
    };
    for (const Scheme &s : schemes)
    {
        SCOPED_TRACE(s.name);
        const TIFFCodec *codec = TIFFFindCODEC(s.compression);
        ASSERT_NE(codec, nullptr);
        EXPECT_STREQ(codec->name, s.name);
    }
}

TEST_F(Fax, FaxModeDefaultsArePinned)
{
    /* The FAXMODE pseudo-tag default installed by each init routine:
     * Class F (no RTC) for Group 3 (TIFFInitCCITTFax3), no RTC for
     * Group 4 (TIFFInitCCITTFax4), and no RTC/EOL plus byte or word
     * alignment for the RLE schemes (TIFFInitCCITTRLE[W]). */
    struct Mode
    {
        uint16_t compression;
        int faxmode;
    };
    const Mode modes[] = {
        {COMPRESSION_CCITTFAX3, FAXMODE_CLASSF},
        {COMPRESSION_CCITTFAX4, FAXMODE_NORTC},
        {COMPRESSION_CCITTRLE,
         FAXMODE_NORTC | FAXMODE_NOEOL | FAXMODE_BYTEALIGN},
        {COMPRESSION_CCITTRLEW,
         FAXMODE_NORTC | FAXMODE_NOEOL | FAXMODE_WORDALIGN},
    };
    for (const Mode &m : modes)
    {
        SCOPED_TRACE(m.compression);
        MemoryTiff mem;
        TIFF *w = mem.open("w");
        ASSERT_NE(w, nullptr);
        setFaxFields(w, m.compression, 8, 1, 1);
        int mode = -1;
        ASSERT_EQ(TIFFGetField(w, TIFFTAG_FAXMODE, &mode), 1);
        EXPECT_EQ(mode, m.faxmode);
        /* The pseudo-tag is settable and reads back. */
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_FAXMODE, FAXMODE_CLASSIC), 1);
        ASSERT_EQ(TIFFGetField(w, TIFFTAG_FAXMODE, &mode), 1);
        EXPECT_EQ(mode, FAXMODE_CLASSIC);
        TIFFClose(w);
    }
}

TEST_F(Fax3, FaxFillFuncDefaultIsSet)
{
    /* InitCCITTFax3 installs _TIFFFax3fillruns as the default fill
     * routine; the pseudo-tag reads back non-null. */
    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFaxFields(w, COMPRESSION_CCITTFAX3, 8, 1, 1);
    FaxFillFunc fill = nullptr;
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_FAXFILLFUNC, &fill), 1);
    EXPECT_NE(fill, nullptr);
    TIFFClose(w);
}

TEST_F(Fax3, Group3OptionsRoundTripThroughFile)
{
    constexpr uint32_t kOptions = GROUP3OPT_2DENCODING | GROUP3OPT_FILLBITS;
    constexpr uint32_t kWidth = 13;
    constexpr uint32_t kLength = 4;
    const std::vector<uint8_t> pixels = patternRows(kWidth, kLength);
    MemoryTiff mem;
    writeFaxImage(mem, COMPRESSION_CCITTFAX3, kWidth, kLength, kLength, pixels,
                  kOptions);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    uint32_t options = 0;
    ASSERT_EQ(TIFFGetField(r, TIFFTAG_GROUP3OPTIONS, &options), 1);
    EXPECT_EQ(options, kOptions);
    EXPECT_TRUE(capture.errors().empty());
    TIFFClose(r);
}

TEST_F(Fax4, Group4OptionsRoundTripThroughFile)
{
    /* The only defined GROUP4OPT flag is UNCOMPRESSED, which the codec
     * does not implement; a zero options word still persists. */
    constexpr uint32_t kWidth = 13;
    constexpr uint32_t kLength = 4;
    const std::vector<uint8_t> pixels = patternRows(kWidth, kLength);
    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFaxFields(w, COMPRESSION_CCITTFAX4, kWidth, kLength, kLength);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_GROUP4OPTIONS, 0u), 1);
    const size_t stride = rowBytes(kWidth);
    for (uint32_t y = 0; y < kLength; y++)
    {
        ASSERT_EQ(TIFFWriteScanline(
                      w, const_cast<uint8_t *>(&pixels[y * stride]), y, 0),
                  1);
    }
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    uint32_t options = 1;
    ASSERT_EQ(TIFFGetField(r, TIFFTAG_GROUP4OPTIONS, &options), 1);
    EXPECT_EQ(options, 0u);
    EXPECT_TRUE(capture.errors().empty());
    TIFFClose(r);
}

TEST_F(Fax3, FaxReceivingParameterTagsPersist)
{
    /* BADFAXLINES, CLEANFAXDATA and CONSECUTIVEBADFAXLINES are real
     * directory tags handled by Fax3VSetField/Fax3VGetField. */
    constexpr uint32_t kWidth = 13;
    constexpr uint32_t kLength = 4;
    const std::vector<uint8_t> pixels = patternRows(kWidth, kLength);
    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFaxFields(w, COMPRESSION_CCITTFAX3, kWidth, kLength, kLength);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_BADFAXLINES, 7u), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_CLEANFAXDATA, CLEANFAXDATA_REGENERATED),
              1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_CONSECUTIVEBADFAXLINES, 3u), 1);

    /* Set/get agree before the directory is written. */
    uint32_t badlines = 0;
    uint16_t clean = 0;
    uint32_t badrun = 0;
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_BADFAXLINES, &badlines), 1);
    EXPECT_EQ(badlines, 7u);
    const size_t stride = rowBytes(kWidth);
    for (uint32_t y = 0; y < kLength; y++)
    {
        ASSERT_EQ(TIFFWriteScanline(
                      w, const_cast<uint8_t *>(&pixels[y * stride]), y, 0),
                  1);
    }
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(TIFFGetField(r, TIFFTAG_BADFAXLINES, &badlines), 1);
    EXPECT_EQ(badlines, 7u);
    ASSERT_EQ(TIFFGetField(r, TIFFTAG_CLEANFAXDATA, &clean), 1);
    EXPECT_EQ(clean, CLEANFAXDATA_REGENERATED);
    ASSERT_EQ(TIFFGetField(r, TIFFTAG_CONSECUTIVEBADFAXLINES, &badrun), 1);
    EXPECT_EQ(badrun, 3u);
    EXPECT_TRUE(capture.errors().empty());
    TIFFClose(r);
}

TEST_F(Fax3, OneDimensionalRoundTrip)
{
    /* Group 3 1D (the default: no GROUP3OPT_2DENCODING). */
    roundTripPattern(COMPRESSION_CCITTFAX3, 4);
}

TEST_F(Fax3, TwoDimensionalRoundTrip)
{
    /* Group 3 2D, selected through GROUP3OPTIONS. */
    roundTripPattern(COMPRESSION_CCITTFAX3, 4, GROUP3OPT_2DENCODING);
}

TEST_F(Fax4, RoundTrip) { roundTripPattern(COMPRESSION_CCITTFAX4, 4); }

TEST_F(FaxRle, RoundTrip) { roundTripPattern(COMPRESSION_CCITTRLE, 4); }

TEST_F(FaxRlew, RoundTripOneRowPerStrip)
{
    roundTripPattern(COMPRESSION_CCITTRLEW, 1);
}

TEST_F(FaxRlew, RoundTripMultiRowStrip)
{
    /* Regression test for #989: the decoder misaligned rows that start
     * at an odd byte of the strip, so multi-row strips that the library
     * itself wrote did not read back. */
    roundTripPattern(COMPRESSION_CCITTRLEW, 4);
}

TEST_F(FaxRlew, RoundTripAllWidths)
{
    /* Regression test for #989: every width from 1 to 64 pixels, with
     * all-white, all-black and patterned rows, so that encoded rows of
     * every byte length and both word alignments occur within a strip. */
    constexpr uint32_t kLength = 4;
    for (uint32_t width = 1; width <= 64; width++)
    {
        SCOPED_TRACE("width " + std::to_string(width));
        const size_t stride = rowBytes(width);
        for (int kind = 0; kind < 3; kind++)
        {
            SCOPED_TRACE("kind " + std::to_string(kind));
            std::vector<uint8_t> pixels =
                kind == 2 ? patternRows(width, kLength)
                          : std::vector<uint8_t>(stride * kLength,
                                                 kind == 1 ? 0xFF : 0x00);
            for (uint32_t y = 0; y < kLength; y++)
            {
                pixels[y * stride + stride - 1] &= lastByteMask(width);
            }
            MemoryTiff mem;
            writeFaxImage(mem, COMPRESSION_CCITTRLEW, width, kLength, kLength,
                          pixels);
            expectImage(mem, width, kLength, pixels);
        }
    }
}

TEST_F(FaxRlew, MultiRowStripReadsBackAsOneStrip)
{
    /* Regression test for #989: a multi-row RLE/W strip written by the
     * library reads back whole through TIFFReadEncodedStrip.  The
     * decoder used to lose sync at row 3, report a "Bad code word"
     * error for it, leave it white and still return the full size. */
    constexpr uint32_t kWidth = 13;
    constexpr uint32_t kLength = 4;
    const size_t stride = rowBytes(kWidth);
    const uint8_t mask = lastByteMask(kWidth);
    const std::vector<uint8_t> pixels = patternRows(kWidth, kLength);
    MemoryTiff mem;
    writeFaxImage(mem, COMPRESSION_CCITTRLEW, kWidth, kLength, kLength, pixels);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(stride * kLength, 0xAA);
    const tmsize_t size = static_cast<tmsize_t>(out.size());
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(), size), size);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    for (uint32_t y = 0; y < kLength; y++)
    {
        EXPECT_EQ(out[y * stride], pixels[y * stride]) << "row " << y;
        EXPECT_EQ(out[y * stride + 1] & mask, pixels[y * stride + 1] & mask)
            << "row " << y;
    }
    TIFFClose(r);
}

TEST_F(FaxRlew, PaddingBitsBeforeOddByteAreDiscarded)
{
    /* Coverity CID 1712617: when a row ended before an odd byte, the
     * decoder discarded its padding bits without clearing them from the
     * bit accumulator, so set padding bits corrupted the next row.
     * Each row is white 0 (00110101) and black 16 (0000010111): 18 bits,
     * which the decoder reads as three bytes, so it ends before byte 3.
     * The remaining 6 bits of byte 2 are set, and byte 3 pads the row to
     * a word. */
    constexpr uint32_t kWidth = 16;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> strip = {0x35, 0x05, 0xFF, 0xFF,
                                        0x35, 0x05, 0xFF, 0xFF};
    MemoryTiff mem;
    buildFaxFile(mem, COMPRESSION_CCITTRLEW, strip, kWidth, kLength, kLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(rowBytes(kWidth) * kLength, 0xAA);
    const tmsize_t size = static_cast<tmsize_t>(out.size());
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(), size), size);
    EXPECT_TRUE(capture.errors().empty());
    for (size_t i = 0; i < out.size(); i++)
    {
        EXPECT_EQ(out[i], 0xFF) << "byte " << i; /* all black */
    }
    TIFFClose(r);
}

TEST_F(FaxRle, BadCodeWordFailsTheStrip)
{
    /* Part of #989: a bad code word used to be reported as an error and
     * the row replaced by white, yet TIFFReadEncodedStrip returned the
     * full size.  Modified Huffman has no EOL codes to resynchronise on,
     * so the decode now fails and the rows from the bad one on are
     * zero-filled. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 3;
    /* Row 0: white 0 (00110101) black 8 (000101), padded to a byte.
     * Row 1: ten zero bits and 10, which match no white code. */
    const std::vector<uint8_t> strip = {0x35, 0x14, 0x00, 0x20, 0x00};
    MemoryTiff mem;
    buildFaxFile(mem, COMPRESSION_CCITTRLE, strip, kWidth, kLength, kLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(rowBytes(kWidth) * kLength, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(
        isDiag(capture.errors()[0], "Fax3DecodeRLE", {"Bad code word"}));
    EXPECT_EQ(out[0], 0xFF); /* row 0 decoded: all black */
    for (size_t i = 1; i < out.size(); i++)
    {
        EXPECT_EQ(out[i], 0) << "byte " << i;
    }
    TIFFClose(r);
}

TEST_F(Fax3, DecoderZeroesRowPaddingBits)
{
    /* The decoder zero-fills the padding bits of each row's final
     * partial byte (upstream !990, commit 5d35bedf1), so the padding
     * no longer keeps whatever the caller's buffer held. */
    constexpr uint32_t kWidth = 5;              /* 3 padding bits per row */
    const std::vector<uint8_t> pixels = {0xB0}; /* pixels 1,0,1,1,0 */
    MemoryTiff mem;
    writeFaxImage(mem, COMPRESSION_CCITTFAX3, kWidth, 1, 1, pixels);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    uint8_t out = 0xFF;
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, &out, 1), 1);
    EXPECT_EQ(out, 0xB0); /* pixel bits decoded, padding zeroed */
    EXPECT_TRUE(capture.errors().empty());
    TIFFClose(r);
}

TEST_F(Fax3, GarbageStripDecodesWithWarningsOnly)
{
    /* Random bytes as a Group 3 1D strip.
     *
     * Surprise: the 1D decoder's row-length recovery absorbs the
     * garbage completely.  TIFFReadEncodedStrip reports a fully
     * successful decode of the requested size, and the only trace of
     * the damage is the warnings: the missing EOL is diagnosed first,
     * then a per-row length mismatch. */
    constexpr uint32_t kWidth = 31;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> garbage = {0xC5, 0x3A, 0x96, 0x5F, 0xE2, 0x1B,
                                          0x77, 0x04, 0xD9, 0x6E, 0x31, 0x88};
    MemoryTiff mem;
    buildFaxFile(mem, COMPRESSION_CCITTFAX3, garbage, kWidth, kLength, kLength);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(rowBytes(kWidth) * kLength, 0xAA);
    const tmsize_t size = static_cast<tmsize_t>(out.size());
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(), size), size);
    EXPECT_TRUE(capture.errors().empty());
    ASSERT_GE(capture.warnings().size(), 2u);
    EXPECT_TRUE(isDiag(capture.warnings()[0], "Fax3Decode1D", {"without EOL"}));
    EXPECT_TRUE(isDiag(capture.warnings()[1], "Fax3Decode1D",
                       {"Line length mismatch"}));
    TIFFClose(r);
}

TEST_F(Fax4, TruncatedStripFails)
{
    /* Regression test for #1012: once at least one row of a G4 strip
     * had been decoded, Fax4Decode reported a truncated strip as fully
     * decoded, and TIFFReadEncodedStrip returned the full size.  Now
     * the read fails; the rows decoded before the truncation point are
     * kept and the rest are zero-filled. */
    constexpr uint32_t kWidth = 31;
    constexpr uint32_t kLength = 6;
    const size_t stride = rowBytes(kWidth);
    const std::vector<uint8_t> pixels = patternRows(kWidth, kLength);
    MemoryTiff mem;
    writeFaxImage(mem, COMPRESSION_CCITTFAX4, kWidth, kLength, kLength, pixels);
    std::vector<uint8_t> wire = rawStripBytes(mem, 0);
    ASSERT_GT(wire.size(), 4u);
    wire.resize(wire.size() / 2); /* truncate mid-strip */

    MemoryTiff cut;
    buildFaxFile(cut, COMPRESSION_CCITTFAX4, wire, kWidth, kLength, kLength);
    ErrorCapture capture;
    TIFF *r = cut.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(stride * kLength, 0xAA);
    const tmsize_t size = static_cast<tmsize_t>(out.size());
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(), size),
              static_cast<tmsize_t>(-1));
    EXPECT_TRUE(capture.errors().empty());
    ASSERT_FALSE(capture.warnings().empty());
    EXPECT_TRUE(isDiag(capture.warnings()[0], "Fax4Decode", {"Premature EOF"}));
    /* The rows decoded before the truncation are intact... */
    const uint8_t mask = lastByteMask(kWidth);
    EXPECT_EQ(out[0], pixels[0]);
    EXPECT_EQ(out[stride - 1] & mask, pixels[stride - 1] & mask);
    /* ...and the final row was never decoded and is zero-filled. */
    for (size_t i = stride * (kLength - 1); i < out.size(); i++)
    {
        EXPECT_EQ(out[i], 0) << "byte " << i;
    }
    TIFFClose(r);
}

TEST_F(Fax4, StripWithoutEofbDecodes)
{
    /* A G4 strip that ends after its last row, without the EOFB code,
     * still decodes successfully (#1012 keeps this leniency): decoding
     * stops once every requested row is decoded. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    /* Each all-white row is a single V0 code (1) against the all-white
     * reference row. */
    const std::vector<uint8_t> strip = {0xC0};
    MemoryTiff mem;
    buildFaxFile(mem, COMPRESSION_CCITTFAX4, strip, kWidth, kLength, kLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(rowBytes(kWidth) * kLength, 0xAA);
    const tmsize_t size = static_cast<tmsize_t>(out.size());
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(), size), size);
    EXPECT_EQ(out, std::vector<uint8_t>(out.size(), 0x00));
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Fax4, EofbBeforeLastRowFails)
{
    /* An EOFB code before every requested row is decoded fails the read
     * (#1012), with the missing rows zero-filled. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 3;
    /* Row 0: white 0 (00110101) black 8 (000101) after the horizontal
     * mode code (001), then EOFB (000000000001 000000000001). */
    const std::vector<uint8_t> strip = {0x26, 0xA2, 0x80, 0x08, 0x00, 0x80};
    MemoryTiff mem;
    buildFaxFile(mem, COMPRESSION_CCITTFAX4, strip, kWidth, kLength, kLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(rowBytes(kWidth) * kLength, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_EQ(out, (std::vector<uint8_t>{0xFF, 0x00, 0x00}));
    TIFFClose(r);
}

TEST_F(Fax3, EmptyStripFailsAndOneByteStripDecodesWhite)
{
    constexpr uint32_t kWidth = 13;
    const tmsize_t size = static_cast<tmsize_t>(rowBytes(kWidth));

    {
        /* A zero-length strip is rejected before the codec runs. */
        MemoryTiff mem;
        buildFaxFile(mem, COMPRESSION_CCITTFAX3, {}, kWidth, 1, 1);
        ErrorCapture capture;
        TIFF *r = mem.open("r", capture.options());
        ASSERT_NE(r, nullptr);
        std::vector<uint8_t> out(static_cast<size_t>(size), 0xAA);
        EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(), size), -1);
        ASSERT_FALSE(capture.errors().empty());
        EXPECT_TRUE(isDiag(capture.errors()[0], "TIFFFillStrip",
                           {"Invalid strip byte count"}));
        TIFFClose(r);
    }

    {
        /* Surprise: a single zero byte is not an error.  The decoder
         * gives up hunting for the first EOL, retries in the
         * no-EOL mode, decodes an all-white row from the zero-length
         * run it finds, and reports a fully successful read; the
         * truncation surfaces only as warnings. */
        MemoryTiff mem;
        buildFaxFile(mem, COMPRESSION_CCITTFAX3, {0x00}, kWidth, 1, 1);
        ErrorCapture capture;
        TIFF *r = mem.open("r", capture.options());
        ASSERT_NE(r, nullptr);
        std::vector<uint8_t> out(static_cast<size_t>(size), 0xAA);
        EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(), size), size);
        EXPECT_EQ(out[0], 0x00); /* all-white row */
        EXPECT_EQ(out[1] & lastByteMask(kWidth), 0x00);
        EXPECT_TRUE(capture.errors().empty());
        ASSERT_GE(capture.warnings().size(), 2u);
        EXPECT_TRUE(
            isDiag(capture.warnings()[0], "Fax3Decode1D", {"without EOL"}));
        EXPECT_TRUE(
            isDiag(capture.warnings()[1], "Fax3Decode1D", {"Premature EOL"}));
        TIFFClose(r);
    }
}

TEST_F(Fax3, WriteFaultFailsEncodedStrip)
{
    constexpr uint32_t kWidth = 64;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> pixels = patternRows(kWidth, kLength);

    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("w", capture.options());
    ASSERT_NE(w, nullptr);
    setFaxFields(w, COMPRESSION_CCITTFAX3, kWidth, kLength, kLength);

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

    expectImage(mem, kWidth, kLength, pixels);
}

TEST_F(Fax3, RunArrayOverflowFailsAndZeroFills)
{
    /* A row whose codes produce more runs than the decoder's run array
     * holds.  For width 64 the 1D array has roundup(65, 32) = 96
     * entries; each (white 0, black 1) pair adds two runs but advances
     * only one pixel (zero-length pairs alone would be cancelled), so
     * the 49th pair overflows the array long before the row is full.
     * The decoder reports the overflow and fails the read, and the
     * caller's buffer is zeroed from the failing row onwards (cec6e4160)
     * rather than left holding its previous contents. */
    constexpr uint32_t kWidth = 64;
    constexpr uint32_t kLength = 2;
    std::string bits = "000000000001"; /* EOL */
    for (int i = 0; i < 64; i++)
    {
        bits += "00110101" /* white run 0 */ "010" /* black run 1 */;
    }
    std::vector<uint8_t> strip((bits.size() + 7) / 8, 0);
    for (size_t i = 0; i < bits.size(); i++)
    {
        if (bits[i] == '1')
        {
            strip[i / 8] |= static_cast<uint8_t>(0x80 >> (i % 8));
        }
    }

    MemoryTiff mem;
    buildFaxFile(mem, COMPRESSION_CCITTFAX3, strip, kWidth, kLength, kLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(rowBytes(kWidth) * kLength, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "Fax3Decode1D",
                       {"Buffer overflow at line"}));
    for (size_t i = 0; i < out.size(); i++)
    {
        EXPECT_EQ(out[i], 0) << "byte " << i;
    }
    TIFFClose(r);
}

TEST_F(Fax4, MakeupCodesDoNotMoveBeforeTheReferenceRuns)
{
    /* Regression test for #1128: enough horizontal-mode makeup codes
     * wrapped the run position negative, after which VL codes read
     * before the start of the run array. */
    expectMakeupWrapRejected(COMPRESSION_CCITTFAX4, 0, false);
}

TEST_F(Fax3, MakeupCodesDoNotMoveBeforeTheReferenceRuns)
{
    /* Regression test for #1128, as above, through the Group 3 2-D
     * decoder. */
    expectMakeupWrapRejected(COMPRESSION_CCITTFAX3, GROUP3OPT_2DENCODING, true);
}

TEST_F(FaxRle, RowTooWideForTheDecoderIsRejected)
{
    /* After ADD_MAKEUP() stops a run one pixel past the end of the row, a
     * terminating code can add up to 63 more to the decoder's int row
     * position.  The one-dimensional run array is small enough for rows
     * up to 2147483615 pixels, so setup now rejects rows wider than
     * INT_MAX - 64, before allocating anything for the row.  The strip
     * is long enough to pass TIFFFillStrip()'s compression ratio check
     * for a row of this size. */
    constexpr uint32_t kWidth = static_cast<uint32_t>(INT_MAX) - 63;
    const std::vector<uint8_t> strip(1200000, 0);
    MemoryTiff mem;
    buildFaxFile(mem, COMPRESSION_CCITTRLE, strip, kWidth, 1, 1);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(16, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "Fax3SetupState",
                       {"too wide for fax coding"}));
    TIFFClose(r);
}

TEST_F(FaxRle, LongBlackRunDoesNotOverflow)
{
    /* Regression test for #1138: a black run of 900000 makeup codes of
     * 2560 overflowed the signed run length in the one-dimensional
     * decoder.  Its length now stops growing once it passes the end of
     * the row.  As for any run that is too long, the decoder warns about
     * the line length and drops the run, so the row is all white.  The
     * read fails because the strip ends before the last row. */
    FaxBits b;
    b.put(kWhite0, 8);
    b.repeat(kMakeup2560, 12, 900000);
    b.put(kBlack0, 10);
    MemoryTiff mem;
    buildFaxFile(mem, COMPRESSION_CCITTRLE, b.bytes(), kMakeupWidth,
                 kMakeupLength, kMakeupLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    const size_t stride = rowBytes(kMakeupWidth);
    std::vector<uint8_t> out(stride * kMakeupLength, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_EQ(std::count(out.begin(), out.begin() + stride, 0),
              static_cast<std::ptrdiff_t>(stride));
    ASSERT_FALSE(capture.warnings().empty());
    EXPECT_TRUE(isDiag(capture.warnings()[0], "Fax3DecodeRLE",
                       {"Line length mismatch"}));
    TIFFClose(r);
}

namespace
{

/* Decode `iterations` pseudo-random, mostly-zero corrupt strips twice
 * each on one read handle, and return how many decoded differently the
 * second time.  The decoder may only depend on the strip being decoded,
 * not on what was decoded before on the same handle (#981). */
size_t countRedecodeDifferences(uint16_t compression, uint32_t g3opts,
                                int iterations)
{
    constexpr uint32_t kWidth = 64;
    constexpr uint32_t kLength = 32;
    const size_t size = rowBytes(kWidth) * kLength;
    MemoryTiff mem;
    writeFaxImage(mem, compression, kWidth, kLength, kLength,
                  std::vector<uint8_t>(size, 0), g3opts);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    EXPECT_NE(r, nullptr);
    if (r == nullptr)
    {
        return 0;
    }
    if (compression == COMPRESSION_CCITTFAX3)
    {
        /* Once a Group 3 strip turns out to have no EOL codes, the
         * decoder sets FAXMODE_NOEOL on the handle and keeps it for later
         * strips.  That is deliberate, so start in that mode rather than
         * count the first decode that switches to it. */
        int mode = 0;
        EXPECT_EQ(TIFFGetField(r, TIFFTAG_FAXMODE, &mode), 1);
        EXPECT_EQ(TIFFSetField(r, TIFFTAG_FAXMODE, mode | FAXMODE_NOEOL), 1);
    }
    uint32_t seed = 12345;
    auto rnd = [&seed]
    {
        seed = static_cast<uint32_t>(uint64_t{seed} * 1103515245u + 12345u);
        return seed;
    };
    size_t differ = 0;
    std::vector<uint8_t> in(64);
    std::vector<uint8_t> a(size);
    std::vector<uint8_t> b(size);
    for (int i = 0; i < iterations; i++)
    {
        const size_t n = 1 + rnd() % in.size();
        for (size_t j = 0; j < n; j++)
        {
            const uint32_t v = rnd() >> 8;
            in[j] = static_cast<uint8_t>(v & (v >> 8)); /* mostly zero bits */
        }
        /* Same initial contents, so that bytes the decoder does not
         * write cannot count as differences.  TIFFReadFromUserBuffer
         * may reverse the input bits in place, so each decode gets its
         * own copy. */
        std::fill(a.begin(), a.end(), 0xAA);
        std::fill(b.begin(), b.end(), 0xAA);
        std::vector<uint8_t> inA(in.begin(),
                                 in.begin() + static_cast<std::ptrdiff_t>(n));
        std::vector<uint8_t> inB(inA);
        TIFFReadFromUserBuffer(r, 0, inA.data(), static_cast<tmsize_t>(n),
                               a.data(), static_cast<tmsize_t>(size));
        TIFFReadFromUserBuffer(r, 0, inB.data(), static_cast<tmsize_t>(n),
                               b.data(), static_cast<tmsize_t>(size));
        if (a != b)
        {
            differ++;
        }
    }
    TIFFClose(r);
    return differ;
}

} // namespace

TEST_F(Fax3, RedecodingACorruptStripIsReproducible)
{
    /* Regression test for #981: Fax3PreDecode reset only the first two
     * entries of the reference run array, so a corrupt strip decoded
     * differently after an earlier decode on the same handle. */
    EXPECT_EQ(countRedecodeDifferences(COMPRESSION_CCITTFAX3, 0, 2000), 0u);
    EXPECT_EQ(countRedecodeDifferences(COMPRESSION_CCITTFAX3,
                                       GROUP3OPT_2DENCODING, 2000),
              0u);
}

TEST_F(Fax4, RedecodingACorruptStripIsReproducible)
{
    /* Regression test for #981, as above, for Group 4. */
    EXPECT_EQ(countRedecodeDifferences(COMPRESSION_CCITTFAX4, 0, 2000), 0u);
}

/* ported from test/test_fax3_padding_bits.c
 *
 * The CCITT decoders zero the unused low bits of the last byte of each
 * row when the image width is not a multiple of eight.  A small bilevel
 * image is written with each of CCITT RLE, Group 3 1D, Group 3 2D and
 * Group 4 compression, and its strip is decoded into buffers prefilled
 * with 0x00 and 0xFF.  Both results must equal the source image, whose
 * padding bits are zero. */

namespace
{

constexpr uint32_t kPadHeight = 4;
constexpr size_t kPadMaxRow = 8; /* bytes per row for the widest image */

void padCheck(uint16_t compression, uint32_t g3opts, uint32_t width)
{
    unsigned char src[kPadHeight * kPadMaxRow];
    unsigned char out[kPadHeight * kPadMaxRow];
    const size_t rowbytes = (width + 7) / 8;
    const tmsize_t size =
        static_cast<tmsize_t>(kPadHeight) * static_cast<tmsize_t>(rowbytes);

    /* A pattern that changes from row to row; padding bits stay zero. */
    memset(src, 0, sizeof(src));
    for (uint32_t y = 0; y < kPadHeight; y++)
    {
        for (uint32_t x = 0; x < width; x++)
        {
            if ((x * 7 + y * 3) % 11 < 5)
            {
                src[y * rowbytes + x / 8] |= (unsigned char)(0x80U >> (x & 7));
            }
        }
    }

    MemoryTiff mem;
    ErrorCapture cap;
    {
        TIFF *tif = mem.open("w", cap.options());
        ASSERT_NE(tif, nullptr);
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kPadHeight);
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 1);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISWHITE);
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kPadHeight);
        TIFFSetField(tif, TIFFTAG_COMPRESSION, compression);
        if (compression == COMPRESSION_CCITTFAX3)
        {
            TIFFSetField(tif, TIFFTAG_GROUP3OPTIONS, g3opts);
        }
        ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, src, size), size)
            << "compression " << compression << " width " << width;
        TIFFClose(tif);
    }

    TIFF *tif = mem.open("r", cap.options());
    ASSERT_NE(tif, nullptr);
    for (int fill = 0x00; fill <= 0xFF; fill += 0xFF)
    {
        memset(out, fill, sizeof(out));
        ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, out, size), size)
            << "compression " << compression << " width " << width;
        ASSERT_EQ(memcmp(out, src, (size_t)size), 0)
            << "compression " << compression << ", group3options " << g3opts
            << ", width " << width
            << ": decoded strip differs with buffer prefilled with 0x"
            << std::hex << fill;
    }
    TIFFClose(tif);
}

} // namespace

TEST_F(Fax, DecodersZeroThePaddingBitsOfEachRow)
{
    static const struct
    {
        uint16_t compression;
        uint32_t g3opts;
    } kCodecs[] = {
        {COMPRESSION_CCITTRLE, 0},
        {COMPRESSION_CCITTRLEW, 0},
        {COMPRESSION_CCITTFAX3, 0},
        {COMPRESSION_CCITTFAX3, GROUP3OPT_2DENCODING},
        {COMPRESSION_CCITTFAX4, 0},
    };
    static const uint32_t kWidths[] = {1, 13, 37, 63};

    for (const auto &codec : kCodecs)
    {
        for (uint32_t width : kWidths)
        {
            ASSERT_NO_FATAL_FAILURE(
                padCheck(codec.compression, codec.g3opts, width))
                << codec.compression << "/" << codec.g3opts << " width "
                << width;
        }
    }
}

TEST_F(Fax, EncodersIgnoreRowPaddingBits)
{
    /* The encoders' output does not depend on the padding bits of each
     * row's final byte, which callers need not initialise.  The run
     * finders now clear them before each table lookup (#49), so that not
     * even the path taken depends on them.  The padding bits are set, and
     * then left uninitialised, which MemorySanitizer builds check. */
    static const struct
    {
        uint16_t compression;
        uint32_t g3opts;
    } kCodecs[] = {
        {COMPRESSION_CCITTRLE, 0},
        {COMPRESSION_CCITTRLEW, 0},
        {COMPRESSION_CCITTFAX3, 0},
        {COMPRESSION_CCITTFAX3, GROUP3OPT_2DENCODING},
        {COMPRESSION_CCITTFAX4, 0},
    };
    constexpr uint32_t kLength = 8;

    for (const auto &codec : kCodecs)
    {
        for (uint32_t width : {1u, 5u, 13u, 37u, 133u})
        {
            SCOPED_TRACE(std::to_string(codec.compression) + "/" +
                         std::to_string(codec.g3opts) + " width " +
                         std::to_string(width));
            const std::vector<uint8_t> clean = patternRows(width, kLength);
            std::vector<uint8_t> padded = clean;
            const size_t stride = rowBytes(width);
            const uint8_t mask = lastByteMask(width);
            for (uint32_t y = 0; y < kLength; y++)
            {
                padded[y * stride + stride - 1] |= static_cast<uint8_t>(~mask);
            }
            MemoryTiff a;
            MemoryTiff b;
            ASSERT_NO_FATAL_FAILURE(writeFaxImage(a, codec.compression, width,
                                                  kLength, kLength, clean,
                                                  codec.g3opts));
            ASSERT_NO_FATAL_FAILURE(writeFaxImage(b, codec.compression, width,
                                                  kLength, kLength, padded,
                                                  codec.g3opts));
            /* Rows whose padding bits are never written: only the pixel
             * bits of each final byte are set. */
            std::unique_ptr<uint8_t[]> uninitialised(new uint8_t[clean.size()]);
            for (size_t i = 0; i < clean.size(); i++)
            {
                if (i % stride == stride - 1)
                {
                    uninitialised[i] = static_cast<uint8_t>(
                        (uninitialised[i] & ~mask) | (clean[i] & mask));
                }
                else
                {
                    uninitialised[i] = clean[i];
                }
            }
            MemoryTiff c;
            ASSERT_NO_FATAL_FAILURE(
                writeFaxImage(c, codec.compression, width, kLength, kLength,
                              uninitialised.get(), codec.g3opts));
            const std::vector<uint8_t> want = rawStripBytes(a, 0);
            EXPECT_EQ(rawStripBytes(b, 0), want);
            EXPECT_EQ(rawStripBytes(c, 0), want);
        }
    }
}

namespace
{

/* Rows seen by recordingFill(): each row rebuilt from its runs as packed
 * MSB-first bits, black (the odd runs) set, padding bits zero. */
std::vector<std::vector<uint8_t>> g_filledRows;
bool g_fillSawBuffer = false;

void recordingFill(unsigned char *buf, uint32_t *runs, uint32_t *erun,
                   uint32_t lastx)
{
    if (buf != nullptr)
    {
        g_fillSawBuffer = true;
    }
    std::vector<uint8_t> row(rowBytes(lastx), 0);
    uint32_t x = 0;
    bool black = false;
    for (uint32_t *run = runs; run < erun && x < lastx; run++)
    {
        const uint32_t end = std::min(lastx, x + *run);
        for (; x < end; x++)
        {
            if (black)
            {
                row[x / 8] |= static_cast<uint8_t>(0x80 >> (x % 8));
            }
        }
        black = !black;
    }
    g_filledRows.push_back(row);
}

} // namespace

/*
 * TIFFReadEncodedStrip() accepts a NULL buffer when TIFFTAG_FAXFILLFUNC
 * supplies a fill function that does not write to it, as fax2ps does. The
 * decoders must then pass NULL for every row without advancing it, which
 * is undefined behaviour (issue #900); the sanitizer builds detect that.
 */
TEST_F(Fax, FillFuncWithNullBufferSeesEveryRow)
{
    static const struct
    {
        uint16_t compression;
        uint32_t g3opts;
    } kCodecs[] = {
        {COMPRESSION_CCITTRLE, 0},
        {COMPRESSION_CCITTRLEW, 0},
        {COMPRESSION_CCITTFAX3, 0},
        {COMPRESSION_CCITTFAX3, GROUP3OPT_2DENCODING},
        {COMPRESSION_CCITTFAX4, 0},
    };
    constexpr uint32_t kWidth = 31;
    constexpr uint32_t kLength = 8;
    const std::vector<uint8_t> pixels = patternRows(kWidth, kLength);
    const size_t stride = rowBytes(kWidth);

    for (const auto &codec : kCodecs)
    {
        SCOPED_TRACE(::testing::Message() << "compression " << codec.compression
                                          << ", options " << codec.g3opts);
        MemoryTiff mem;
        ASSERT_NO_FATAL_FAILURE(writeFaxImage(mem, codec.compression, kWidth,
                                              kLength, kLength, pixels,
                                              codec.g3opts));
        ErrorCapture cap;
        TIFF *r = mem.open("r", cap.options());
        ASSERT_NE(r, nullptr);
        ASSERT_EQ(TIFFSetField(r, TIFFTAG_FAXFILLFUNC, recordingFill), 1);
        g_filledRows.clear();
        g_fillSawBuffer = false;
        EXPECT_EQ(TIFFReadEncodedStrip(r, 0, nullptr, -1),
                  static_cast<tmsize_t>(stride * kLength));
        TIFFClose(r);

        EXPECT_FALSE(g_fillSawBuffer);
        ASSERT_EQ(g_filledRows.size(), kLength);
        for (uint32_t y = 0; y < kLength; y++)
        {
            const uint8_t *row = pixels.data() + y * stride;
            const std::vector<uint8_t> want(row, row + stride);
            EXPECT_EQ(g_filledRows[y], want) << "row " << y;
        }
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
}

/*
 * Black-box tests for tag get and set (tif_dir.c, tif_aux.c): TIFFGetField,
 * TIFFVGetField, TIFFGetFieldDefaulted, TIFFVGetFieldDefaulted,
 * TIFFSetField, TIFFVSetField and TIFFUnsetField.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * All I/O goes through the in-memory MemoryTiff fixture, and every handle is
 * opened with an ErrorCapture so that no diagnostic reaches stderr.
 *
 * Values are passed to the variadic setters with the types documented in
 * doc/functions/TIFFSetField.rst, written as typed literals or casts.  Tags
 * documented as taking a float are passed a double: a float argument is
 * promoted to double by the variadic call anyway, and the library reads it
 * back with va_arg(ap, double).
 *
 * Not tested, because neither tiffio.h nor the manual pages document the
 * behaviour: TIFFUnsetField() on an unknown tag, TIFFUnsetField() after
 * writing has started, and setting non-pseudo tags on a read-only handle.
 */

#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <functional>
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

bool anyContains(const std::vector<std::string> &v, const char *substr)
{
    for (const auto &s : v)
        if (s.find(substr) != std::string::npos)
            return true;
    return false;
}

/* va_list wrappers, so that the V* entry points are called as documented. */
int vSetField(TIFF *tif, uint32_t tag, ...)
{
    va_list ap;
    va_start(ap, tag);
    int ret = TIFFVSetField(tif, tag, ap);
    va_end(ap);
    return ret;
}

int vGetField(TIFF *tif, uint32_t tag, ...)
{
    va_list ap;
    va_start(ap, tag);
    int ret = TIFFVGetField(tif, tag, ap);
    va_end(ap);
    return ret;
}

int vGetFieldDefaulted(TIFF *tif, uint32_t tag, ...)
{
    va_list ap;
    va_start(ap, tag);
    int ret = TIFFVGetFieldDefaulted(tif, tag, ap);
    va_end(ap);
    return ret;
}

/*
 * A tag id that libtiff does not know.  It lies in the reusable range
 * (65000-65535) but is not among libtiff's pseudo-tags (65536 and above) or
 * its registered private tags; the tests assert that with TIFFFindField().
 */
constexpr uint32_t kUnknownTag = 65111;

/* Sentinels used to show that a getter left its output untouched. */
constexpr uint16_t kPoison16 = 0xBEEF;
constexpr uint32_t kPoison32 = 0xDEADBEEF;
constexpr float kPoisonFloat = -12345.0f;
constexpr double kPoisonDouble = -98765.0;
const char *const kPoisonString = "poison";

/* Image layout for the directory under test. */
struct Layout
{
    uint32_t width;
    uint32_t length;
    uint16_t bitsPerSample;
    uint16_t samplesPerPixel;
    uint16_t photometric;
    uint16_t sampleFormat;
};

constexpr Layout kGrey8 = {
    4, 2, 8, 1, PHOTOMETRIC_MINISBLACK, SAMPLEFORMAT_UINT};

/* Set the layout tags for an image in the current directory. */
void setImage(TIFF *tif, const Layout &l)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, l.width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, l.length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, l.bitsPerSample), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, l.samplesPerPixel), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, l.photometric), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, l.sampleFormat), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG,
                           static_cast<uint16_t>(PLANARCONFIG_CONTIG)),
              1);
}

/* Write the whole image as strip 0, filled with zeros. */
void writeStrip(TIFF *tif, const Layout &l)
{
    const size_t rowBytes =
        (static_cast<size_t>(l.width) * l.samplesPerPixel * l.bitsPerSample +
         7) /
        8;
    std::vector<uint8_t> buf(rowBytes * l.length, 0);
    ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, buf.data(),
                                    static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(buf.size()));
}

/*
 * Round-trip fixture, parameterised over the write mode: classic and
 * BigTIFF, little- and big-endian.
 */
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

class GetSetRoundTrip : public ::testing::TestWithParam<Variant>
{
  protected:
    using Step = std::function<void(TIFF *)>;

    /*
     * Write an image with the given layout, applying `set` after the
     * layout tags and checking with `check` on the write handle before the
     * strip is written; then reopen for reading and run `check` again.
     * Each test calls it as its last statement, so a fatal failure inside
     * it ends the test without an ASSERT_NO_FATAL_FAILURE wrapper (which
     * the lambda arguments' top-level commas would break).
     */
    void roundTrip(const Layout &l, const Step &set, const Step &check)
    {
        {
            TiffPtr tif = adopt(mem_.open(GetParam().mode, cap_.options()));
            ASSERT_NE(tif, nullptr);
            ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), l));
            ASSERT_NO_FATAL_FAILURE(set(tif.get()));
            {
                SCOPED_TRACE("write handle");
                ASSERT_NO_FATAL_FAILURE(check(tif.get()));
            }
            ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get(), l));
        }
        {
            TiffPtr tif = adopt(mem_.open("r", cap_.options()));
            ASSERT_NE(tif, nullptr);
            SCOPED_TRACE("read handle");
            ASSERT_NO_FATAL_FAILURE(check(tif.get()));
        }
        EXPECT_TRUE(cap_.errors().empty());
        EXPECT_TRUE(cap_.warnings().empty());
    }

    MemoryTiff mem_;
    ErrorCapture cap_;
};

TEST_P(GetSetRoundTrip, ModeSelectsFormatAndByteOrder)
{
    ASSERT_NO_FATAL_FAILURE(roundTrip(kGrey8, [](TIFF *) {}, [](TIFF *) {}));
    ASSERT_GE(mem_.data().size(), 4u);
    EXPECT_EQ(mem_.data()[0], GetParam().bigEndian ? 'M' : 'I');
    TiffPtr tif = adopt(mem_.open("r", cap_.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFIsBigTIFF(tif.get()) != 0, GetParam().bigTiff);
}

TEST_P(GetSetRoundTrip, Uint16Compression)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_PACKBITS))
        GTEST_SKIP() << "PackBits codec not configured";
    roundTrip(
        kGrey8,
        [](TIFF *tif)
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION,
                                   static_cast<uint16_t>(COMPRESSION_PACKBITS)),
                      1);
        },
        [](TIFF *tif)
        {
            uint16_t v = kPoison16;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_COMPRESSION, &v), 1);
            EXPECT_EQ(v, COMPRESSION_PACKBITS);
        });
}

TEST_P(GetSetRoundTrip, Uint32ImageWidth)
{
    /* A width above 65535 needs the full uint32 range. */
    const Layout wide = {
        70000, 2, 8, 1, PHOTOMETRIC_MINISBLACK, SAMPLEFORMAT_UINT};
    roundTrip(
        wide, [](TIFF *) {},
        [](TIFF *tif)
        {
            uint32_t w = kPoison32;
            uint32_t h = kPoison32;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h), 1);
            EXPECT_EQ(w, 70000u);
            EXPECT_EQ(h, 2u);
        });
}

TEST_P(GetSetRoundTrip, FloatResolution)
{
    roundTrip(
        kGrey8,
        [](TIFF *tif)
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_XRESOLUTION, 300.0), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_YRESOLUTION, 150.5), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_RESOLUTIONUNIT,
                                   static_cast<uint16_t>(RESUNIT_CENTIMETER)),
                      1);
        },
        [](TIFF *tif)
        {
            float x = kPoisonFloat;
            float y = kPoisonFloat;
            uint16_t unit = kPoison16;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_XRESOLUTION, &x), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_YRESOLUTION, &y), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_RESOLUTIONUNIT, &unit), 1);
            EXPECT_EQ(x, 300.0f);
            EXPECT_EQ(y, 150.5f);
            EXPECT_EQ(unit, RESUNIT_CENTIMETER);
        });
}

TEST_P(GetSetRoundTrip, RationalAsFloatPosition)
{
    /*
     * XPosition is a RATIONAL tag presented as a float.  0.1 is not exactly
     * representable: the write handle returns the double narrowed to float,
     * and the rational written to the file reads back as the same float.
     */
    roundTrip(
        kGrey8,
        [](TIFF *tif)
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_XPOSITION, 1.25), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_YPOSITION, 0.1), 1);
        },
        [](TIFF *tif)
        {
            float x = kPoisonFloat;
            float y = kPoisonFloat;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_XPOSITION, &x), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_YPOSITION, &y), 1);
            EXPECT_EQ(x, 1.25f);
            EXPECT_EQ(y, 0.1f);
        });
}

TEST_P(GetSetRoundTrip, AsciiStrings)
{
    roundTrip(
        kGrey8,
        [](TIFF *tif)
        {
            /* The library copies the strings: the sources are temporaries. */
            std::string desc = "an image description";
            std::string artist = "an artist";
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEDESCRIPTION, desc.c_str()),
                      1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ARTIST, artist.c_str()), 1);
            desc.assign(desc.size(), 'x');
            artist.assign(artist.size(), 'x');
        },
        [](TIFF *tif)
        {
            const char *desc = kPoisonString;
            const char *artist = kPoisonString;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_IMAGEDESCRIPTION, &desc), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ARTIST, &artist), 1);
            ASSERT_NE(desc, nullptr);
            ASSERT_NE(artist, nullptr);
            EXPECT_STREQ(desc, "an image description");
            EXPECT_STREQ(artist, "an artist");
        });
}

TEST_P(GetSetRoundTrip, Uint16PairPageNumber)
{
    roundTrip(
        kGrey8,
        [](TIFF *tif)
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PAGENUMBER, uint16_t{3},
                                   uint16_t{10}),
                      1);
        },
        [](TIFF *tif)
        {
            uint16_t page = kPoison16;
            uint16_t pages = kPoison16;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_PAGENUMBER, &page, &pages), 1);
            EXPECT_EQ(page, 3u);
            EXPECT_EQ(pages, 10u);
        });
}

TEST_P(GetSetRoundTrip, ColorMapArrays)
{
    /* 4 bits per sample: three arrays of 1 << 4 = 16 entries. */
    const Layout palette = {4, 2, 4, 1, PHOTOMETRIC_PALETTE, SAMPLEFORMAT_UINT};
    constexpr size_t kEntries = 16;
    auto expected = [](int channel, size_t i)
    { return static_cast<uint16_t>(channel * 0x1000 + i * 0x0101); };
    roundTrip(
        palette,
        [&](TIFF *tif)
        {
            /* The library copies the arrays: the sources are temporaries. */
            std::vector<uint16_t> r(kEntries), g(kEntries), b(kEntries);
            for (size_t i = 0; i < kEntries; i++)
            {
                r[i] = expected(0, i);
                g[i] = expected(1, i);
                b[i] = expected(2, i);
            }
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COLORMAP, r.data(), g.data(),
                                   b.data()),
                      1);
        },
        [&](TIFF *tif)
        {
            const uint16_t *r = nullptr;
            const uint16_t *g = nullptr;
            const uint16_t *b = nullptr;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_COLORMAP, &r, &g, &b), 1);
            ASSERT_NE(r, nullptr);
            ASSERT_NE(g, nullptr);
            ASSERT_NE(b, nullptr);
            for (size_t i = 0; i < kEntries; i++)
            {
                EXPECT_EQ(r[i], expected(0, i)) << "index " << i;
                EXPECT_EQ(g[i], expected(1, i)) << "index " << i;
                EXPECT_EQ(b[i], expected(2, i)) << "index " << i;
            }
        });
}

TEST_P(GetSetRoundTrip, PerSampleBitsPerSample)
{
    /*
     * BitsPerSample is stored once per sample in the file but is set and
     * returned as a single uint16 value.
     */
    const Layout rgb16 = {4, 2, 16, 3, PHOTOMETRIC_RGB, SAMPLEFORMAT_UINT};
    roundTrip(
        rgb16, [](TIFF *) {},
        [](TIFF *tif)
        {
            uint16_t bps = kPoison16;
            uint16_t spp = kPoison16;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &bps), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_SAMPLESPERPIXEL, &spp), 1);
            EXPECT_EQ(bps, 16u);
            EXPECT_EQ(spp, 3u);
        });
}

TEST_P(GetSetRoundTrip, DoubleSampleValueRange)
{
    const Layout float32 = {
        4, 2, 32, 1, PHOTOMETRIC_MINISBLACK, SAMPLEFORMAT_IEEEFP};
    roundTrip(
        float32,
        [](TIFF *tif)
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SMINSAMPLEVALUE, -1.5), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SMAXSAMPLEVALUE, 2.25), 1);
        },
        [](TIFF *tif)
        {
            uint16_t format = kPoison16;
            double lo = kPoisonDouble;
            double hi = kPoisonDouble;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_SAMPLEFORMAT, &format), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_SMINSAMPLEVALUE, &lo), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_SMAXSAMPLEVALUE, &hi), 1);
            EXPECT_EQ(format, SAMPLEFORMAT_IEEEFP);
            EXPECT_EQ(lo, -1.5);
            EXPECT_EQ(hi, 2.25);
        });
}

TEST_P(GetSetRoundTrip, VaListSetAndGet)
{
    /* The V* entry points behave as the variadic ones for each shape. */
    roundTrip(
        kGrey8,
        [](TIFF *tif)
        {
            ASSERT_EQ(vSetField(tif, TIFFTAG_ORIENTATION,
                                static_cast<uint16_t>(ORIENTATION_BOTRIGHT)),
                      1);
            ASSERT_EQ(vSetField(tif, TIFFTAG_ARTIST, "via va_list"), 1);
            ASSERT_EQ(
                vSetField(tif, TIFFTAG_PAGENUMBER, uint16_t{1}, uint16_t{2}),
                1);
            ASSERT_EQ(vSetField(tif, TIFFTAG_XRESOLUTION, 72.0), 1);
        },
        [](TIFF *tif)
        {
            uint16_t orient = kPoison16;
            uint16_t orientDefaulted = kPoison16;
            const char *artist = kPoisonString;
            uint16_t page = kPoison16;
            uint16_t pages = kPoison16;
            float xres = kPoisonFloat;
            ASSERT_EQ(vGetField(tif, TIFFTAG_ORIENTATION, &orient), 1);
            ASSERT_EQ(
                vGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &orientDefaulted),
                1);
            ASSERT_EQ(vGetField(tif, TIFFTAG_ARTIST, &artist), 1);
            ASSERT_EQ(vGetField(tif, TIFFTAG_PAGENUMBER, &page, &pages), 1);
            ASSERT_EQ(vGetField(tif, TIFFTAG_XRESOLUTION, &xres), 1);
            EXPECT_EQ(orient, ORIENTATION_BOTRIGHT);
            EXPECT_EQ(orientDefaulted, ORIENTATION_BOTRIGHT);
            ASSERT_NE(artist, nullptr);
            EXPECT_STREQ(artist, "via va_list");
            EXPECT_EQ(page, 1u);
            EXPECT_EQ(pages, 2u);
            EXPECT_EQ(xres, 72.0f);

            /* And agree with the variadic getters. */
            uint16_t orient2 = kPoison16;
            const char *artist2 = kPoisonString;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ORIENTATION, &orient2), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ARTIST, &artist2), 1);
            EXPECT_EQ(orient2, orient);
            EXPECT_EQ(artist2, artist);
        });
}

TEST_P(GetSetRoundTrip, UnsetTagIsNotWritten)
{
    roundTrip(
        kGrey8,
        [](TIFF *tif)
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ARTIST, "removed"), 1);
            ASSERT_EQ(
                TIFFSetField(tif, TIFFTAG_PAGENUMBER, uint16_t{1}, uint16_t{1}),
                1);
            ASSERT_EQ(TIFFUnsetField(tif, TIFFTAG_ARTIST), 1);
            ASSERT_EQ(TIFFUnsetField(tif, TIFFTAG_PAGENUMBER), 1);
        },
        [](TIFF *tif)
        {
            const char *artist = kPoisonString;
            uint16_t page = kPoison16;
            uint16_t pages = kPoison16;
            EXPECT_EQ(TIFFGetField(tif, TIFFTAG_ARTIST, &artist), 0);
            EXPECT_EQ(TIFFGetField(tif, TIFFTAG_PAGENUMBER, &page, &pages), 0);
            EXPECT_EQ(artist, kPoisonString);
            EXPECT_EQ(page, kPoison16);
            EXPECT_EQ(pages, kPoison16);
        });
}

TEST_P(GetSetRoundTrip, DefaultsForTagsNotWritten)
{
    /*
     * A file written without Orientation, ResolutionUnit, FillOrder or the
     * YCbCr tags: GetField reports them absent (on the write handle and
     * after reopening), while GetFieldDefaulted supplies the defaults.
     */
    roundTrip(
        kGrey8, [](TIFF *) {},
        [](TIFF *tif)
        {
            uint16_t v = kPoison16;
            EXPECT_EQ(TIFFGetField(tif, TIFFTAG_ORIENTATION, &v), 0);
            EXPECT_EQ(TIFFGetField(tif, TIFFTAG_RESOLUTIONUNIT, &v), 0);
            EXPECT_EQ(TIFFGetField(tif, TIFFTAG_FILLORDER, &v), 0);
            EXPECT_EQ(TIFFGetField(tif, TIFFTAG_YCBCRPOSITIONING, &v), 0);
            EXPECT_EQ(v, kPoison16);

            uint16_t orient = kPoison16;
            uint16_t unit = kPoison16;
            uint16_t fill = kPoison16;
            uint16_t pos = kPoison16;
            uint16_t sub0 = kPoison16;
            uint16_t sub1 = kPoison16;
            EXPECT_EQ(TIFFGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &orient),
                      1);
            EXPECT_EQ(TIFFGetFieldDefaulted(tif, TIFFTAG_RESOLUTIONUNIT, &unit),
                      1);
            EXPECT_EQ(TIFFGetFieldDefaulted(tif, TIFFTAG_FILLORDER, &fill), 1);
            EXPECT_EQ(
                TIFFGetFieldDefaulted(tif, TIFFTAG_YCBCRPOSITIONING, &pos), 1);
            EXPECT_EQ(TIFFGetFieldDefaulted(tif, TIFFTAG_YCBCRSUBSAMPLING,
                                            &sub0, &sub1),
                      1);
            EXPECT_EQ(orient, ORIENTATION_TOPLEFT);
            EXPECT_EQ(unit, RESUNIT_INCH);
            EXPECT_EQ(fill, FILLORDER_MSB2LSB);
            EXPECT_EQ(pos, YCBCRPOSITION_CENTERED);
            EXPECT_EQ(sub0, 2u);
            EXPECT_EQ(sub1, 2u);
        });
}

INSTANTIATE_TEST_SUITE_P(Variants, GetSetRoundTrip,
                         ::testing::ValuesIn(kVariants),
                         [](const ::testing::TestParamInfo<Variant> &info)
                         { return std::string(info.param.name); });

/*
 * Single-handle tests on a fresh write directory.  Every handle is opened
 * with an ErrorCapture, so these never print.
 */
class GetSetField : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        tif_.reset(mem_.open("w", cap_.options()));
        ASSERT_NE(tif_, nullptr);
    }

    TIFF *tif() { return tif_.get(); }

    MemoryTiff mem_;
    ErrorCapture cap_;
    TiffPtr tif_{nullptr, &TIFFClose};
};

TEST_F(GetSetField, CompressionIsSetOnAFreshDirectory)
{
    /*
     * Unlike the other defaulted tags, Compression reads as set on a fresh
     * directory: the library sets it to NONE when creating the directory.
     */
    uint16_t v = kPoison16;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_COMPRESSION, &v), 1);
    EXPECT_EQ(v, COMPRESSION_NONE);
    v = kPoison16;
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_COMPRESSION, &v), 1);
    EXPECT_EQ(v, COMPRESSION_NONE);
    EXPECT_TRUE(cap_.errors().empty());
}

TEST_F(GetSetField, GetOfUnsetTagLeavesOutputUntouched)
{
    uint32_t width = kPoison32;
    uint16_t page = kPoison16;
    uint16_t pages = kPoison16;
    float xres = kPoisonFloat;
    double smin = kPoisonDouble;
    const char *artist = kPoisonString;
    const uint16_t *cmap[3] = {&kPoison16, &kPoison16, &kPoison16};

    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_IMAGEWIDTH, &width), 0);
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_PAGENUMBER, &page, &pages), 0);
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_XRESOLUTION, &xres), 0);
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_SMINSAMPLEVALUE, &smin), 0);
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_ARTIST, &artist), 0);
    EXPECT_EQ(
        TIFFGetField(tif(), TIFFTAG_COLORMAP, &cmap[0], &cmap[1], &cmap[2]), 0);
    EXPECT_EQ(vGetField(tif(), TIFFTAG_IMAGEWIDTH, &width), 0);

    EXPECT_EQ(width, kPoison32);
    EXPECT_EQ(page, kPoison16);
    EXPECT_EQ(pages, kPoison16);
    EXPECT_EQ(xres, kPoisonFloat);
    EXPECT_EQ(smin, kPoisonDouble);
    EXPECT_EQ(artist, kPoisonString);
    for (const uint16_t *p : cmap)
        EXPECT_EQ(p, &kPoison16);
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_F(GetSetField, GetDefaultedOfTagWithoutDefaultLeavesOutputUntouched)
{
    const char *artist = kPoisonString;
    uint16_t page = kPoison16;
    uint16_t pages = kPoison16;
    uint32_t width = kPoison32;
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_ARTIST, &artist), 0);
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_PAGENUMBER, &page, &pages),
              0);
    EXPECT_EQ(vGetFieldDefaulted(tif(), TIFFTAG_IMAGEWIDTH, &width), 0);
    EXPECT_EQ(artist, kPoisonString);
    EXPECT_EQ(page, kPoison16);
    EXPECT_EQ(pages, kPoison16);
    EXPECT_EQ(width, kPoison32);
    EXPECT_TRUE(cap_.errors().empty());
}

TEST_F(GetSetField, GetDefaultedSuppliesDefaults)
{
    struct U16Default
    {
        uint32_t tag;
        const char *name;
        uint16_t expected;
    };
    const U16Default u16[] = {
        {TIFFTAG_BITSPERSAMPLE, "BitsPerSample", 1},
        {TIFFTAG_SAMPLEFORMAT, "SampleFormat", SAMPLEFORMAT_UINT},
        {TIFFTAG_ORIENTATION, "Orientation", ORIENTATION_TOPLEFT},
        {TIFFTAG_SAMPLESPERPIXEL, "SamplesPerPixel", 1},
        {TIFFTAG_RESOLUTIONUNIT, "ResolutionUnit", RESUNIT_INCH},
        {TIFFTAG_YCBCRPOSITIONING, "YCbCrPositioning", YCBCRPOSITION_CENTERED},
        {TIFFTAG_FILLORDER, "FillOrder", FILLORDER_MSB2LSB},
        {TIFFTAG_PLANARCONFIG, "PlanarConfiguration", PLANARCONFIG_CONTIG},
        {TIFFTAG_THRESHHOLDING, "Threshholding", THRESHHOLD_BILEVEL},
        {TIFFTAG_MINSAMPLEVALUE, "MinSampleValue", 0},
        /* 2**BitsPerSample - 1 for the default BitsPerSample of 1. */
        {TIFFTAG_MAXSAMPLEVALUE, "MaxSampleValue", 1},
        {TIFFTAG_INKSET, "InkSet", INKSET_CMYK},
        {TIFFTAG_NUMBEROFINKS, "NumberOfInks", 4},
    };
    for (const auto &d : u16)
    {
        SCOPED_TRACE(d.name);
        uint16_t v = kPoison16;
        EXPECT_EQ(TIFFGetField(tif(), d.tag, &v), 0);
        EXPECT_EQ(v, kPoison16);
        EXPECT_EQ(TIFFGetFieldDefaulted(tif(), d.tag, &v), 1);
        EXPECT_EQ(v, d.expected);
        v = kPoison16;
        EXPECT_EQ(vGetFieldDefaulted(tif(), d.tag, &v), 1);
        EXPECT_EQ(v, d.expected);
    }

    uint32_t rows = kPoison32;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_ROWSPERSTRIP, &rows), 0);
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_ROWSPERSTRIP, &rows), 1);
    /* 2**32 - 1: the whole image in one strip. */
    EXPECT_EQ(rows, UINT32_C(0xFFFFFFFF));

    uint32_t subfile = kPoison32;
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_SUBFILETYPE, &subfile), 1);
    EXPECT_EQ(subfile, 0u);

    uint16_t sub0 = kPoison16;
    uint16_t sub1 = kPoison16;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_YCBCRSUBSAMPLING, &sub0, &sub1), 0);
    EXPECT_EQ(sub0, kPoison16);
    EXPECT_EQ(sub1, kPoison16);
    EXPECT_EQ(
        TIFFGetFieldDefaulted(tif(), TIFFTAG_YCBCRSUBSAMPLING, &sub0, &sub1),
        1);
    EXPECT_EQ(sub0, 2u);
    EXPECT_EQ(sub1, 2u);

    /* CCIR Recommendation 601-1 luma coefficients. */
    const float *coeffs = nullptr;
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_YCBCRCOEFFICIENTS, &coeffs),
              1);
    ASSERT_NE(coeffs, nullptr);
    EXPECT_FLOAT_EQ(coeffs[0], 0.299f);
    EXPECT_FLOAT_EQ(coeffs[1], 0.587f);
    EXPECT_FLOAT_EQ(coeffs[2], 0.114f);

    /* ExtraSamples defaults to no extra samples. */
    uint16_t extra = kPoison16;
    const uint16_t *info = &kPoison16;
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_EXTRASAMPLES, &extra, &info),
              1);
    EXPECT_EQ(extra, 0u);

    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_F(GetSetField, MaxSampleValueDefaultFollowsBitsPerSample)
{
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    uint16_t v = kPoison16;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_MAXSAMPLEVALUE, &v), 0);
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_MAXSAMPLEVALUE, &v), 1);
    EXPECT_EQ(v, 255u);
}

TEST_F(GetSetField, GetDefaultedPrefersTheSetValue)
{
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_ORIENTATION,
                           static_cast<uint16_t>(ORIENTATION_LEFTBOT)),
              1);
    uint16_t v = kPoison16;
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_ORIENTATION, &v), 1);
    EXPECT_EQ(v, ORIENTATION_LEFTBOT);
}

TEST_F(GetSetField, SetUnknownTagFails)
{
    ASSERT_EQ(TIFFFindField(tif(), kUnknownTag, TIFF_ANY), nullptr);
    EXPECT_EQ(TIFFSetField(tif(), kUnknownTag, uint32_t{1}), 0);
    EXPECT_TRUE(cap_.errorsContain("Unknown tag 65111"));
    EXPECT_EQ(cap_.errors().size(), 1u);

    /* The write path does not register the tag. */
    EXPECT_EQ(TIFFFindField(tif(), kUnknownTag, TIFF_ANY), nullptr);

    EXPECT_EQ(vSetField(tif(), kUnknownTag, uint32_t{1}), 0);
    EXPECT_EQ(cap_.errors().size(), 2u);
}

TEST_F(GetSetField, GetUnknownTagFailsSilently)
{
    /*
     * doc/functions/TIFFGetField.rst lists an "Unknown field, tag 0x%x"
     * diagnostic, but currently no error or warning is emitted: the getter
     * just returns 0 and leaves the output untouched.
     */
    uint32_t v = kPoison32;
    EXPECT_EQ(TIFFGetField(tif(), kUnknownTag, &v), 0);
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), kUnknownTag, &v), 0);
    EXPECT_EQ(v, kPoison32);
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_F(GetSetField, SetBadValueFailsAndKeepsOldValue)
{
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_ORIENTATION,
                           static_cast<uint16_t>(ORIENTATION_BOTRIGHT)),
              1);
    /* Orientation values run from 1 (TOPLEFT) to 8 (LEFTBOT). */
    EXPECT_EQ(TIFFSetField(tif(), TIFFTAG_ORIENTATION, uint16_t{0}), 0);
    /*
     * The manual documents "%d: Bad value for "%s""; the message actually
     * reads "<name>: Bad value 0 for "Orientation" tag".
     */
    EXPECT_TRUE(cap_.errorsContain("Bad value 0 for \"Orientation\" tag"));
    uint16_t v = kPoison16;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_ORIENTATION, &v), 1);
    EXPECT_EQ(v, ORIENTATION_BOTRIGHT);

    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_XRESOLUTION, 72.0), 1);
    EXPECT_EQ(TIFFSetField(tif(), TIFFTAG_XRESOLUTION, -1.0), 0);
    EXPECT_TRUE(cap_.errorsContain("for \"XResolution\" tag"));
    float x = kPoisonFloat;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_XRESOLUTION, &x), 1);
    EXPECT_EQ(x, 72.0f);
    EXPECT_EQ(cap_.errors().size(), 2u);
}

TEST_F(GetSetField, SetReplacesPreviousValue)
{
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_ARTIST, "first"), 1);
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_ARTIST, "second"), 1);
    const char *artist = kPoisonString;
    ASSERT_EQ(TIFFGetField(tif(), TIFFTAG_ARTIST, &artist), 1);
    EXPECT_STREQ(artist, "second");

    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_IMAGEWIDTH, uint32_t{5}), 1);
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_IMAGEWIDTH, uint32_t{6}), 1);
    uint32_t w = kPoison32;
    ASSERT_EQ(TIFFGetField(tif(), TIFFTAG_IMAGEWIDTH, &w), 1);
    EXPECT_EQ(w, 6u);
}

TEST_F(GetSetField, TagsSharingStorageReadAsSetTogether)
{
    /*
     * ImageWidth and ImageLength, and XResolution and YResolution, share a
     * "set" flag: setting one makes the other read as set, with its
     * default value of 0.
     */
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_IMAGELENGTH, uint32_t{7}), 1);
    uint32_t w = kPoison32;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_IMAGEWIDTH, &w), 1);
    EXPECT_EQ(w, 0u);

    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_XRESOLUTION, 96.0), 1);
    float y = kPoisonFloat;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_YRESOLUTION, &y), 1);
    EXPECT_EQ(y, 0.0f);
}

TEST_F(GetSetField, UnsetRemovesTag)
{
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_ARTIST, "someone"), 1);
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_IMAGEWIDTH, uint32_t{9}), 1);

    EXPECT_EQ(TIFFUnsetField(tif(), TIFFTAG_ARTIST), 1);
    EXPECT_EQ(TIFFUnsetField(tif(), TIFFTAG_IMAGEWIDTH), 1);

    const char *artist = kPoisonString;
    uint32_t w = kPoison32;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_ARTIST, &artist), 0);
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_IMAGEWIDTH, &w), 0);
    EXPECT_EQ(artist, kPoisonString);
    EXPECT_EQ(w, kPoison32);

    /* The tag can be set again afterwards. */
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_ARTIST, "again"), 1);
    ASSERT_EQ(TIFFGetField(tif(), TIFFTAG_ARTIST, &artist), 1);
    EXPECT_STREQ(artist, "again");
    EXPECT_TRUE(cap_.errors().empty());
}

TEST_F(GetSetField, UnsetOfNeverSetKnownTagSucceeds)
{
    EXPECT_EQ(TIFFUnsetField(tif(), TIFFTAG_ARTIST), 1);
    EXPECT_EQ(TIFFUnsetField(tif(), TIFFTAG_PAGENUMBER), 1);
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_F(GetSetField, UnsetThenGetDefaultedReturnsLastSetValue)
{
    /*
     * Surprising: TIFFUnsetField() only marks the tag as absent, so
     * TIFFGetFieldDefaulted() afterwards returns the value last set rather
     * than the default (TOPLEFT).  The task brief expected the default.
     */
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_ORIENTATION,
                           static_cast<uint16_t>(ORIENTATION_BOTRIGHT)),
              1);
    ASSERT_EQ(TIFFUnsetField(tif(), TIFFTAG_ORIENTATION), 1);
    uint16_t v = kPoison16;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_ORIENTATION, &v), 0);
    EXPECT_EQ(v, kPoison16);
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_ORIENTATION, &v), 1);
    EXPECT_EQ(v, ORIENTATION_BOTRIGHT);

    /* The same holds for ResolutionUnit. */
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_RESOLUTIONUNIT,
                           static_cast<uint16_t>(RESUNIT_CENTIMETER)),
              1);
    ASSERT_EQ(TIFFUnsetField(tif(), TIFFTAG_RESOLUTIONUNIT), 1);
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_RESOLUTIONUNIT, &v), 1);
    EXPECT_EQ(v, RESUNIT_CENTIMETER);
}

TEST_F(GetSetField, UnsetClearsTagsSharingStorage)
{
    /* Unsetting XResolution also hides YResolution (see above). */
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_XRESOLUTION, 72.0), 1);
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_YRESOLUTION, 72.0), 1);
    ASSERT_EQ(TIFFUnsetField(tif(), TIFFTAG_XRESOLUTION), 1);
    float y = kPoisonFloat;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_YRESOLUTION, &y), 0);
    EXPECT_EQ(y, kPoisonFloat);
}

TEST_F(GetSetField, SetAfterWritingStarted)
{
    ASSERT_NO_FATAL_FAILURE(setImage(tif(), kGrey8));
    ASSERT_NO_FATAL_FAILURE(writeStrip(tif(), kGrey8));
    ASSERT_TRUE(cap_.errors().empty());

    /* A tag that affects the data layout can no longer be changed. */
    EXPECT_EQ(TIFFSetField(tif(), TIFFTAG_IMAGEWIDTH, uint32_t{8}), 0);
    EXPECT_TRUE(
        cap_.errorsContain("Cannot modify tag \"ImageWidth\" while writing"));
    ASSERT_EQ(cap_.errors().size(), 1u);
    EXPECT_EQ(vSetField(tif(), TIFFTAG_BITSPERSAMPLE, uint16_t{16}), 0);
    EXPECT_TRUE(cap_.errorsContain(
        "Cannot modify tag \"BitsPerSample\" while writing"));
    ASSERT_EQ(cap_.errors().size(), 2u);
    uint32_t w = kPoison32;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_IMAGEWIDTH, &w), 1);
    EXPECT_EQ(w, kGrey8.width);

    /* ImageLength is exempt, as are tags that do not affect the data. */
    EXPECT_EQ(TIFFSetField(tif(), TIFFTAG_IMAGELENGTH, uint32_t{2}), 1);
    EXPECT_EQ(TIFFSetField(tif(), TIFFTAG_ARTIST, "late"), 1);
    EXPECT_EQ(cap_.errors().size(), 2u);

    tif_.reset();
    TiffPtr rd = adopt(mem_.open("r", cap_.options()));
    ASSERT_NE(rd, nullptr);
    w = kPoison32;
    const char *artist = kPoisonString;
    EXPECT_EQ(TIFFGetField(rd.get(), TIFFTAG_IMAGEWIDTH, &w), 1);
    EXPECT_EQ(w, kGrey8.width);
    EXPECT_EQ(TIFFGetField(rd.get(), TIFFTAG_ARTIST, &artist), 1);
    EXPECT_STREQ(artist, "late");
    EXPECT_EQ(cap_.errors().size(), 2u);
    EXPECT_TRUE(cap_.warnings().empty());
}

} // namespace

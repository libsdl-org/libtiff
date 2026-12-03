/*
 * EXIF copying through the tiffcp command-line interface.  The regression
 * suite also covers multi-page files and -o SubIFD chains; these tests add
 * typed values, byte order/BigTIFF variants and precise warning checks.
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiffio.h"
#include "tool_runner.h"

namespace
{
using tifftest::RawTiff;
using Handle = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

struct Layout
{
    RawTiff::ByteOrder order;
    RawTiff::Variant variant;
};

class TiffcpExif : public ::testing::TestWithParam<Layout>
{
  protected:
    std::string input;
    std::string output;

    void SetUp() override
    {
        input = tifftest::internal::captureName("exif-input");
        output = tifftest::internal::captureName("exif-output");
    }

    void TearDown() override
    {
        std::remove(input.c_str());
        std::remove(output.c_str());
    }

    RawTiff raw() const
    {
        return RawTiff(GetParam().order, GetParam().variant);
    }

    void writeImage(RawTiff &file, uint64_t exifOffset)
    {
        const uint8_t pixel = 42;
        const uint64_t offset = file.addData(&pixel, 1);
        std::vector<RawTiff::Entry> fields{
            file.entryLong(TIFFTAG_IMAGEWIDTH, {1}),
            file.entryLong(TIFFTAG_IMAGELENGTH, {1}),
            file.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
            file.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
            file.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_NONE}),
            file.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
            file.entryLong(TIFFTAG_STRIPOFFSETS,
                           {static_cast<uint32_t>(offset)}),
            file.entryLong(TIFFTAG_STRIPBYTECOUNTS, {1}),
            file.entryLong(TIFFTAG_ROWSPERSTRIP, {1})};
        if (exifOffset)
        {
            auto link = file.entryLong8(TIFFTAG_EXIFIFD, {exifOffset});
            if (GetParam().variant == RawTiff::Variant::classic)
            {
                link = file.entryLong(TIFFTAG_EXIFIFD,
                                      {static_cast<uint32_t>(exifOffset)});
                link.type = TIFF_IFD;
            }
            else
            {
                link.type = TIFF_IFD8;
            }
            fields.push_back(link);
        }
        file.addIfd(fields);
        std::ofstream stream(input, std::ios::binary);
        ASSERT_TRUE(stream);
        const auto &bytes = file.bytes();
        stream.write(reinterpret_cast<const char *>(bytes.data()),
                     static_cast<std::streamsize>(bytes.size()));
        stream.close();
        ASSERT_TRUE(stream);
    }

    void writeExif(RawTiff &file, std::vector<RawTiff::Entry> fields)
    {
        RawTiff::IfdOptions opts;
        opts.linkFromPrevious = false;
        const uint64_t offset = file.addIfd(fields, opts);
        writeImage(file, offset);
    }

    tifftest::ToolResult copy()
    {
        return tifftest::runTool(tifftest::toolPath("tiffcp"),
                                 {"-c", "none", input, output});
    }

    void checkImage(TIFF *tif)
    {
        ASSERT_EQ(TIFFNumberOfDirectories(tif), 1u);
        ASSERT_EQ(TIFFSetDirectory(tif, 0), 1);
        uint8_t pixel = 0;
        ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, &pixel, 1), 1);
        EXPECT_EQ(pixel, 42);
    }

    static RawTiff::Entry version()
    {
        return RawTiff::entryRaw(EXIFTAG_EXIFVERSION, TIFF_UNDEFINED, 4,
                                 {'0', '2', '3', '1'});
    }
};

TEST_P(TiffcpExif, CopiesTypedValuesAndRewritesMainDirectoryInPlace)
{
    auto file = raw();
    auto shutter = file.entryRational(EXIFTAG_SHUTTERSPEEDVALUE,
                                      static_cast<uint32_t>(-3), 2);
    shutter.type = TIFF_SRATIONAL;
    writeExif(file,
              {version(),
               file.entryAscii(EXIFTAG_DATETIMEORIGINAL, "2026:12:02 12:34:56"),
               file.entryShort(EXIFTAG_ISOSPEEDRATINGS, {100, 200}),
               file.entryShort(EXIFTAG_EXPOSUREPROGRAM, {3}),
               file.entryLong(EXIFTAG_PIXELXDIMENSION, {1234}),
               file.entryRational(EXIFTAG_FNUMBER, 28, 10),
               file.entryRational(EXIFTAG_SUBJECTDISTANCE, 3, 2), shutter});
    ASSERT_FALSE(HasFatalFailure());
    const auto result = copy();
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    Handle tif(TIFFOpen(output.c_str(), "r"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    checkImage(tif.get());
    uint64_t exif = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exif), 1);
    EXPECT_LT(TIFFCurrentDirOffset(tif.get()), exif);
    ASSERT_EQ(TIFFReadEXIFDirectory(tif.get(), exif), 1);
    const char *text = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_DATETIMEORIGINAL, &text), 1);
    EXPECT_STREQ(text, "2026:12:02 12:34:56");
    const uint8_t *bytes = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_EXIFVERSION, &bytes), 1);
    EXPECT_EQ(std::vector<uint8_t>(bytes, bytes + 4),
              (std::vector<uint8_t>{'0', '2', '3', '1'}));
    uint16_t count = 0;
    const uint16_t *iso = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_ISOSPEEDRATINGS, &count, &iso),
              1);
    ASSERT_EQ(count, 2);
    EXPECT_EQ(iso[0], 100);
    EXPECT_EQ(iso[1], 200);
    uint16_t program = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_EXPOSUREPROGRAM, &program), 1);
    EXPECT_EQ(program, 3);
    uint32_t width = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_PIXELXDIMENSION, &width), 1);
    EXPECT_EQ(width, 1234u);
    float fnumber = 0, speed = 0;
    float distance = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_FNUMBER, &fnumber), 1);
    EXPECT_FLOAT_EQ(fnumber, 2.8f);
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_SHUTTERSPEEDVALUE, &speed), 1);
    EXPECT_FLOAT_EQ(speed, -1.5f);
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_SUBJECTDISTANCE, &distance), 1);
    EXPECT_FLOAT_EQ(distance, 1.5f);
}

TEST_P(TiffcpExif, EscapesAndBoundsMakerNoteWarningWithoutDroppingOtherTags)
{
    auto file = raw();
    const std::vector<uint8_t> prefix{'A',  '\t', '\b', '\r', '\n', '\v',
                                      '\f', '\\', '"',  0,    31,   255};
    std::vector<uint8_t> note(140, 'A');
    std::copy(prefix.begin(), prefix.end(), note.begin());
    std::fill(note.begin() + 128, note.end(), 'Z');
    writeExif(file,
              {version(), RawTiff::entryRaw(EXIFTAG_MAKERNOTE, TIFF_UNDEFINED,
                                            note.size(), note)});
    ASSERT_FALSE(HasFatalFailure());
    const auto result = copy();
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    const std::string encoded = "\"A\\t\\b\\r\\n\\v\\f\\\\\\\"\\000\\037\\377" +
                                std::string(128 - prefix.size(), 'A') + "\"";
    EXPECT_NE(
        result.errors.find("Encoded value (128 of 140 bytes): " + encoded),
        std::string::npos)
        << result.errors;
    EXPECT_EQ(result.errors.find("ZZZZ"), std::string::npos);
    Handle tif(TIFFOpen(output.c_str(), "r"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    checkImage(tif.get());
    uint64_t exif = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exif), 1);
    ASSERT_EQ(TIFFReadEXIFDirectory(tif.get(), exif), 1);
    ASSERT_EQ(TIFFGetTagListCount(tif.get()), 1);
    EXPECT_EQ(TIFFGetTagListEntry(tif.get(), 0), EXIFTAG_EXIFVERSION);
}

TEST_P(TiffcpExif, WarnsAboutPrivateAndIfdTagsAndKeepsSupportedTags)
{
    auto file = raw();
    auto link = file.entryLong(40965, {123456});
    link.type = TIFF_IFD;
    writeExif(file, {version(), file.entryShort(65000, {77}), link});
    ASSERT_FALSE(HasFatalFailure());
    const auto result = copy();
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_NE(result.errors.find("Not copying unknown EXIF tag 65000"),
              std::string::npos)
        << result.errors;
    EXPECT_NE(result.errors.find("40965"), std::string::npos);
    Handle tif(TIFFOpen(output.c_str(), "r"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    checkImage(tif.get());
    uint64_t exif = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exif), 1);
    ASSERT_EQ(TIFFReadEXIFDirectory(tif.get(), exif), 1);
    ASSERT_EQ(TIFFGetTagListCount(tif.get()), 1);
    EXPECT_EQ(TIFFGetTagListEntry(tif.get(), 0), EXIFTAG_EXIFVERSION);
}

TEST_P(TiffcpExif, CopiesImageWithoutExif)
{
    auto file = raw();
    writeImage(file, 0);
    ASSERT_FALSE(HasFatalFailure());
    const auto result = copy();
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_TRUE(result.errors.empty()) << result.errors;
    Handle tif(TIFFOpen(output.c_str(), "r"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    checkImage(tif.get());
    uint64_t exif = 0;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exif), 0);
}

TEST_P(TiffcpExif, UnreadableExifDoesNotPreventImageCopy)
{
    auto file = raw();
    writeImage(file, 100000);
    ASSERT_FALSE(HasFatalFailure());
    const auto result = copy();
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_NE(result.errors.find("Ignoring unreadable EXIF directory"),
              std::string::npos)
        << result.errors;
    Handle tif(TIFFOpen(output.c_str(), "r"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    checkImage(tif.get());
    uint64_t exif = 0;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exif), 0);
}

TEST_P(TiffcpExif, MakerNoteOnlyDoesNotLeaveEmptyExifOrExtraImage)
{
    auto file = raw();
    writeExif(file, {RawTiff::entryRaw(EXIFTAG_MAKERNOTE, TIFF_UNDEFINED, 4,
                                       {'A', 'B', 'C', 'D'})});
    ASSERT_FALSE(HasFatalFailure());
    const auto result = copy();
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_NE(result.errors.find("Encoded value (4 of 4 bytes): \"ABCD\""),
              std::string::npos)
        << result.errors;
    EXPECT_NE(result.errors.find("it has no copyable tags"), std::string::npos);
    Handle tif(TIFFOpen(output.c_str(), "r"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    checkImage(tif.get());
    uint64_t exif = 0;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exif), 0);
}

INSTANTIATE_TEST_SUITE_P(FileLayouts, TiffcpExif,
                         ::testing::Values(Layout{RawTiff::ByteOrder::little,
                                                  RawTiff::Variant::classic},
                                           Layout{RawTiff::ByteOrder::big,
                                                  RawTiff::Variant::classic},
                                           Layout{RawTiff::ByteOrder::little,
                                                  RawTiff::Variant::bigtiff}));
} // namespace

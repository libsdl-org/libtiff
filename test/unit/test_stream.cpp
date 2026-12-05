/*
 * Black-box tests for the C++ stream interface (tif_stream.cxx): the two
 * TIFFStreamOpen() overloads declared in tiffio.hxx, which adapt a
 * std::ostream (write) or std::istream (read) as a TIFF file.
 *
 * These tests characterise the current behaviour of the interface.
 * TIFFStreamOpen() has no TIFFOpenOptions variant, so diagnostics are
 * captured with the global handlers (GlobalDiagnostics, which saves and
 * restores them) rather than ErrorCapture.  The streams themselves are the
 * I/O layer, so MemoryTiff is not used here; the handles' client
 * procedures are observed through the public TIFFGet*Proc() accessors.
 *
 * TIFFStreamOpen() hard-codes its mode string: "wm" for an ostream and
 * "rm" for an istream.  Consequently BigTIFF output ("w8"), an explicit
 * byte order ("wb"/"wl"), append mode and memory mapping are unreachable
 * through this API: every file written is a ClassicTIFF in host byte
 * order, and nothing is ever mapped.
 *
 * The overflow guards in the stream procedures (the tmsize_t to
 * std::streamsize casts in the read and write procedures and the uint64_t
 * to std::ios::off_type casts in the seek procedures) only trip for
 * requests or offsets above the 63-bit range on LP64 platforms, so they
 * cannot be reached with plausibly sized streams and are not covered here.
 */

#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_test_support.h"
#include "tiffio.h"
#include "tiffio.hxx"

namespace
{

using tifftest::GlobalDiagnostics;
using tifftest::isDiag;
using tifftest::MemoryTiff;

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

constexpr uint32_t kWidth = 4;

/* The size of the classic TIFF header written when a file is opened. */
constexpr size_t kHeaderSize = 8;

/* The length of the prefix used by the non-zero start position tests. */
constexpr size_t kPrefix = 64;

/* Write a single-row 8-bit greyscale image to the current directory. */
void writeImage(TIFF *tif, uint8_t value)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kWidth), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t{1}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t{1}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           static_cast<uint16_t>(PHOTOMETRIC_MINISBLACK)),
              1);
    std::vector<uint8_t> row(kWidth, value);
    ASSERT_EQ(TIFFWriteScanline(tif, row.data(), 0, 0), 1);
}

/* Read back the single row written by writeImage(). */
std::vector<uint8_t> readRow(TIFF *tif)
{
    std::vector<uint8_t> row(kWidth);
    if (TIFFReadScanline(tif, row.data(), 0, 0) != 1)
    {
        row.clear();
    }
    return row;
}

/* A complete one-image TIFF file written through the stream interface. */
std::string writeTiffToString(uint8_t value)
{
    std::ostringstream os;
    TIFF *tif = TIFFStreamOpen("stream-write.tif", &os);
    EXPECT_NE(tif, nullptr);
    if (tif != nullptr)
    {
        writeImage(tif, value);
        TIFFClose(tif);
    }
    return os.str();
}

/* Whether a classic TIFF header in either byte order starts at base. */
bool hasClassicHeader(const std::string &bytes, size_t base = 0)
{
    if (bytes.size() < base + kHeaderSize)
    {
        return false;
    }
    const auto b = [&](size_t i)
    { return static_cast<unsigned>(static_cast<uint8_t>(bytes[base + i])); };
    if (b(0) == 'I' && b(1) == 'I')
    {
        return (b(2) | (b(3) << 8)) == 42u;
    }
    if (b(0) == 'M' && b(1) == 'M')
    {
        return ((b(2) << 8) | b(3)) == 42u;
    }
    return false;
}

/* The IFD offset stored in the classic TIFF header at base. */
uint32_t headerIfdOffset(const std::string &bytes, size_t base = 0)
{
    if (bytes.size() < base + kHeaderSize)
    {
        return 0;
    }
    const auto b = [&](size_t i)
    { return static_cast<uint32_t>(static_cast<uint8_t>(bytes[base + i])); };
    if (bytes[base] == 'I')
    {
        return b(4) | (b(5) << 8) | (b(6) << 16) | (b(7) << 24);
    }
    return (b(4) << 24) | (b(5) << 16) | (b(6) << 8) | b(7);
}

/* ===================================================================
 * TIFFStreamOpen(const char *, std::ostream *)
 * =================================================================== */

TEST(StreamWrite, RoundTripThroughStringStreams)
{
    GlobalDiagnostics diag;
    const std::string bytes = writeTiffToString(0x5A);
    ASSERT_TRUE(hasClassicHeader(bytes));

    std::istringstream is(bytes);
    TiffPtr tif = adopt(TIFFStreamOpen("stream-read.tif", &is));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(readRow(tif.get()), std::vector<uint8_t>(kWidth, 0x5A));
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(StreamWrite, HandleReportsNameModeAndClassicFormat)
{
    GlobalDiagnostics diag;
    std::ostringstream os;
    TiffPtr tif = adopt(TIFFStreamOpen("ostream.tif", &os));
    ASSERT_NE(tif, nullptr);
    EXPECT_STREQ(TIFFFileName(tif.get()), "ostream.tif");
    /* The hard-coded "wm" mode opens for reading and writing... */
    EXPECT_EQ(TIFFGetMode(tif.get()), O_RDWR);
    /* ...but BigTIFF ("w8") cannot be requested through this API. */
    EXPECT_FALSE(TIFFIsBigTIFF(tif.get()));
    writeImage(tif.get(), 1);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(StreamWrite, OpenWritesHeaderImmediately)
{
    GlobalDiagnostics diag;
    std::ostringstream os;
    TIFF *tif = TIFFStreamOpen("header.tif", &os);
    ASSERT_NE(tif, nullptr);
    /* The classic header is written at open, at the start of the stream.
     * (The dummy NUL that TIFFStreamOpen writes when tellp() is negative
     * on an unwritten stream is overwritten by the header, so it is not
     * observable with a std::ostringstream.) */
    EXPECT_EQ(os.str().size(), kHeaderSize);
    EXPECT_TRUE(hasClassicHeader(os.str()));
    /* No directory yet: the header IFD offset is zero. */
    EXPECT_EQ(headerIfdOffset(os.str()), 0u);
    writeImage(tif, 2);
    TIFFClose(tif);
    EXPECT_NE(headerIfdOffset(os.str()), 0u);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(StreamWrite, CloseLeavesStreamUsable)
{
    GlobalDiagnostics diag;
    std::ostringstream os;
    TIFF *tif = TIFFStreamOpen("keepalive.tif", &os);
    ASSERT_NE(tif, nullptr);
    writeImage(tif, 0x21);
    TIFFClose(tif);

    /* The close procedure frees only the adapter: the caller's stream is
     * neither destroyed nor put into a failed state.  The put position is
     * at the end, where the directory write finished. */
    ASSERT_TRUE(os.good());
    const std::string tiffBytes = os.str();
    EXPECT_EQ(static_cast<std::streamoff>(os.tellp()),
              static_cast<std::streamoff>(tiffBytes.size()));

    os.seekp(0, std::ios::end);
    os << "trailer";
    ASSERT_TRUE(os.good());
    EXPECT_EQ(os.str(), tiffBytes + "trailer");

    /* Trailing junk does not disturb reading the TIFF back. */
    std::istringstream is(os.str());
    TiffPtr rd = adopt(TIFFStreamOpen("keepalive-read.tif", &is));
    ASSERT_NE(rd, nullptr);
    EXPECT_EQ(readRow(rd.get()), std::vector<uint8_t>(kWidth, 0x21));
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(StreamWrite, FailedStreamFailsToOpen)
{
    GlobalDiagnostics diag;
    std::ostringstream os;
    os.setstate(std::ios::failbit);
    TIFF *tif = TIFFStreamOpen("failed-w.tif", &os);
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    /* The header cannot be written, and the open reports it under the
     * stream name given to TIFFStreamOpen(). */
    ASSERT_FALSE(GlobalDiagnostics::errors().empty());
    EXPECT_TRUE(isDiag(GlobalDiagnostics::errors().front(), "failed-w.tif",
                       {"Error writing TIFF header"}));
}

TEST(StreamWrite, ReadProcReturnsZero)
{
    GlobalDiagnostics diag;
    std::ostringstream os;
    TiffPtr tif = adopt(TIFFStreamOpen("wproc.tif", &os));
    ASSERT_NE(tif, nullptr);
    /* An ostream cannot be read: the read procedure is a stub returning
     * zero bytes, so nothing written can be read back through the same
     * handle despite its O_RDWR mode. */
    TIFFReadWriteProc readProc = TIFFGetReadProc(tif.get());
    ASSERT_NE(readProc, nullptr);
    char buf[kHeaderSize];
    EXPECT_EQ(readProc(TIFFClientdata(tif.get()), buf, sizeof(buf)), 0);
    writeImage(tif.get(), 3);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(StreamWrite, SeekPastEndNulPadsGap)
{
    GlobalDiagnostics diag;
    std::ostringstream os;
    TIFF *tif = TIFFStreamOpen("padded.tif", &os);
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(os.str().size(), kHeaderSize);

    /* Seek the put position past the end of the stream through the
     * handle's seek procedure.  std::ostringstream refuses to seek past
     * its end, which exercises the workaround in _tiffosSeekProc(): the
     * gap is filled with NUL bytes and the seek is retried. */
    TIFFSeekProc seek = TIFFGetSeekProc(tif);
    ASSERT_NE(seek, nullptr);
    EXPECT_EQ(seek(TIFFClientdata(tif), 100, SEEK_SET), 100u);
    EXPECT_EQ(os.str().size(), 100u);

    /* The strip data of the image written next lands at the end of the
     * extended stream, beyond the hole. */
    writeImage(tif, 0x7E);
    TIFFClose(tif);

    const std::string bytes = os.str();
    ASSERT_GT(bytes.size(), 100u + kWidth);
    /* Everything between the header and the strip data is NUL fill. */
    EXPECT_EQ(bytes.find_first_not_of('\0', kHeaderSize), 100u);
    EXPECT_EQ(bytes.substr(100, kWidth), std::string(kWidth, '\x7E'));

    /* The file with the hole remains readable. */
    std::istringstream is(bytes);
    TiffPtr rd = adopt(TIFFStreamOpen("padded-read.tif", &is));
    ASSERT_NE(rd, nullptr);
    EXPECT_EQ(readRow(rd.get()), std::vector<uint8_t>(kWidth, 0x7E));
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(StreamWrite, NonZeroStartPreservesPrefix)
{
    GlobalDiagnostics diag;
    std::ostringstream os;
    os << std::string(kPrefix, 'X');
    TIFF *tif = TIFFStreamOpen("offset.tif", &os);
    ASSERT_NE(tif, nullptr);
    writeImage(tif, 0x33);
    TIFFClose(tif);

    /* The initial put position becomes the base of the TIFF file: the
     * prefix is untouched and the header starts at the base. */
    const std::string bytes = os.str();
    ASSERT_GT(bytes.size(), kPrefix + kHeaderSize + kWidth);
    EXPECT_EQ(bytes.substr(0, kPrefix), std::string(kPrefix, 'X'));
    EXPECT_TRUE(hasClassicHeader(bytes, kPrefix));
    /* The strip data follows the header, at base-relative offset 8. */
    EXPECT_EQ(bytes.substr(kPrefix + kHeaderSize, kWidth),
              std::string(kWidth, '\x33'));
    /* Surprise: closing the handle fails to write the directory (see
     * NonZeroStartFailsToWriteDirectory), so writing at a non-zero base
     * is not usable even though the header and strip data land at the
     * right place. */
    EXPECT_TRUE(GlobalDiagnostics::errorsContain(
        "IO error writing directory at seek to offset"));
}

TEST(StreamWrite, NonZeroStartFailsToWriteDirectory)
{
    GlobalDiagnostics diag;
    const std::string plain = writeTiffToString(0x33);
    const uint32_t plainDir = headerIfdOffset(plain);
    ASSERT_NE(plainDir, 0u);

    std::ostringstream os;
    os << std::string(kPrefix, 'X');
    TIFF *tif = TIFFStreamOpen("offset.tif", &os);
    ASSERT_NE(tif, nullptr);
    writeImage(tif, 0x33);
    TIFFClose(tif);
    const std::string bytes = os.str();

    /* Surprise: the ostream seek procedure interprets SEEK_SET offsets
     * relative to the initial stream position, but reports the resulting
     * position absolutely.  Offsets which libtiff obtains from a seek
     * (strip offsets and the directory offset, found via SEEK_END)
     * therefore include the 64-byte base: the IFD offset stored in the
     * header is the base-relative value plus the base... */
    EXPECT_EQ(headerIfdOffset(bytes, kPrefix), plainDir + kPrefix);

    /* ...and seeking to that offset to write the directory body fails,
     * because the absolute position the seek procedure returns does not
     * match the offset requested.  The close reports the failure and the
     * directory is never written: the stream beyond the strip data holds
     * only the NUL padding of the failed seek-past-end. */
    EXPECT_TRUE(GlobalDiagnostics::errorsContain(
        "IO error writing directory at seek to offset"));
    EXPECT_EQ(bytes.find_first_not_of('\0', kPrefix + plainDir),
              std::string::npos);

    /* A file written at a non-zero base therefore cannot be read back
     * through TIFFStreamOpen() positioned at that base. */
    std::istringstream is(bytes);
    is.seekg(kPrefix);
    TIFF *rd = TIFFStreamOpen("offset-read.tif", &is);
    EXPECT_EQ(rd, nullptr);
    if (rd)
    {
        TIFFClose(rd);
    }
}

TEST(StreamWrite, SeekProcReturnsAbsolutePositions)
{
    GlobalDiagnostics diag;
    std::ostringstream os;
    os << std::string(kPrefix, 'X');
    TiffPtr tif = adopt(TIFFStreamOpen("seek-w.tif", &os));
    ASSERT_NE(tif, nullptr);

    TIFFSeekProc seek = TIFFGetSeekProc(tif.get());
    ASSERT_NE(seek, nullptr);
    thandle_t fd = TIFFClientdata(tif.get());

    /* Surprise: a SEEK_SET offset is taken relative to the base, but the
     * returned position is absolute (base included), unlike the istream
     * seek procedure, which returns base-relative positions.  This is
     * what makes the offsets recorded by a non-zero-base write absolute
     * (see NonZeroStartFailsToWriteDirectory). */
    EXPECT_EQ(seek(fd, 0, SEEK_SET), kPrefix);
    EXPECT_EQ(seek(fd, 8, SEEK_SET), kPrefix + 8);
    /* Only the header has been written: the absolute end is at 72. */
    EXPECT_EQ(seek(fd, 0, SEEK_END), kPrefix + kHeaderSize);
    EXPECT_EQ(seek(fd, 0, SEEK_CUR), kPrefix + kHeaderSize);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(StreamWrite, SizeProcReportsAbsoluteSize)
{
    GlobalDiagnostics diag;
    std::ostringstream os;
    os << std::string(kPrefix, 'X');
    TiffPtr tif = adopt(TIFFStreamOpen("size-w.tif", &os));
    ASSERT_NE(tif, nullptr);

    /* Surprise: the size procedure reports the absolute stream length,
     * prefix included, not the length relative to the base, although file
     * offsets are base-relative.  Size-derived bounds checks therefore
     * overestimate the file size by the base. */
    TIFFSizeProc size = TIFFGetSizeProc(tif.get());
    ASSERT_NE(size, nullptr);
    EXPECT_EQ(size(TIFFClientdata(tif.get())), kPrefix + kHeaderSize);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

/* ===================================================================
 * TIFFStreamOpen(const char *, std::istream *)
 * =================================================================== */

TEST(StreamRead, HandleReportsNameModeAndDirOffset)
{
    GlobalDiagnostics diag;
    const std::string bytes = writeTiffToString(0x44);
    std::istringstream is(bytes);
    TiffPtr tif = adopt(TIFFStreamOpen("istream.tif", &is));
    ASSERT_NE(tif, nullptr);
    EXPECT_STREQ(TIFFFileName(tif.get()), "istream.tif");
    /* The hard-coded "rm" mode opens read-only and unmapped. */
    EXPECT_EQ(TIFFGetMode(tif.get()), O_RDONLY);
    EXPECT_FALSE(TIFFIsBigTIFF(tif.get()));
    EXPECT_EQ(TIFFCurrentDirOffset(tif.get()), headerIfdOffset(bytes));
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(StreamRead, CloseLeavesStreamUsable)
{
    GlobalDiagnostics diag;
    const std::string bytes = writeTiffToString(0x55);
    std::istringstream is(bytes);
    TIFF *tif = TIFFStreamOpen("keepalive-r.tif", &is);
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(readRow(tif), std::vector<uint8_t>(kWidth, 0x55));
    TIFFClose(tif);

    /* The close procedure frees only the adapter: the caller's stream
     * remains readable. */
    is.clear();
    is.seekg(0);
    char magic[2] = {0, 0};
    is.read(magic, sizeof(magic));
    ASSERT_TRUE(is.good());
    EXPECT_EQ(magic[0], bytes[0]);
    EXPECT_EQ(magic[1], bytes[1]);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(StreamRead, NonZeroStartReadsEmbeddedTiff)
{
    GlobalDiagnostics diag;
    const std::string plain = writeTiffToString(0x66);
    std::istringstream is(std::string(kPrefix, 'X') + plain);

    /* The initial get position becomes the base: the caller positions the
     * stream at the embedded file before opening. */
    is.seekg(kPrefix);
    TiffPtr tif = adopt(TIFFStreamOpen("embedded.tif", &is));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(readRow(tif.get()), std::vector<uint8_t>(kWidth, 0x66));

    /* Offsets reported by the handle are relative to the base: the
     * current directory offset is the value stored in the embedded
     * header, not an absolute stream position. */
    EXPECT_EQ(TIFFCurrentDirOffset(tif.get()), headerIfdOffset(plain));
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(StreamRead, OpenAtWrongPositionFails)
{
    GlobalDiagnostics diag;
    const std::string plain = writeTiffToString(0x66);
    /* The same embedded file, but with the get position left at the
     * prefix: the base is wrong and the prefix is not a TIFF header. */
    std::istringstream is(std::string(kPrefix, 'X') + plain);
    TIFF *tif = TIFFStreamOpen("misplaced.tif", &is);
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    ASSERT_FALSE(GlobalDiagnostics::errors().empty());
    EXPECT_TRUE(isDiag(GlobalDiagnostics::errors().front(), "misplaced.tif",
                       {"Not a TIFF"}));
}

TEST(StreamRead, EmptyStreamFailsToOpen)
{
    GlobalDiagnostics diag;
    std::istringstream is;
    TIFF *tif = TIFFStreamOpen("empty.tif", &is);
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    ASSERT_FALSE(GlobalDiagnostics::errors().empty());
    EXPECT_TRUE(isDiag(GlobalDiagnostics::errors().front(), "empty.tif",
                       {"Cannot read TIFF header"}));
}

TEST(StreamRead, GarbageStreamFailsToOpen)
{
    GlobalDiagnostics diag;
    std::istringstream is("GIF89a, which is not a TIFF header");
    TIFF *tif = TIFFStreamOpen("garbage.tif", &is);
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    ASSERT_FALSE(GlobalDiagnostics::errors().empty());
    EXPECT_TRUE(isDiag(GlobalDiagnostics::errors().front(), "garbage.tif",
                       {"Not a TIFF"}));
}

TEST(StreamRead, FailedStreamFailsToOpen)
{
    GlobalDiagnostics diag;
    const std::string bytes = writeTiffToString(1);
    std::istringstream is(bytes);
    /* tellg() on a failed stream returns -1, which becomes the handle's
     * base position; the stream cannot be read and the open fails. */
    is.setstate(std::ios::failbit);
    TIFF *tif = TIFFStreamOpen("failed-r.tif", &is);
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    ASSERT_FALSE(GlobalDiagnostics::errors().empty());
    EXPECT_TRUE(isDiag(GlobalDiagnostics::errors().front(), "failed-r.tif",
                       {"Cannot read TIFF header"}));
}

TEST(StreamRead, WriteScanlineFails)
{
    GlobalDiagnostics diag;
    const std::string bytes = writeTiffToString(0x11);
    std::istringstream is(bytes);
    TiffPtr tif = adopt(TIFFStreamOpen("readonly.tif", &is));
    ASSERT_NE(tif, nullptr);

    /* A read-mode handle writes nothing: TIFFWriteScanline() fails... */
    std::vector<uint8_t> row(kWidth, 0xEE);
    EXPECT_EQ(TIFFWriteScanline(tif.get(), row.data(), 0, 0), -1);
    EXPECT_TRUE(GlobalDiagnostics::errorsContain("File not open for writing"));

    /* ...the write procedure itself is a stub returning zero bytes... */
    TIFFReadWriteProc writeProc = TIFFGetWriteProc(tif.get());
    ASSERT_NE(writeProc, nullptr);
    EXPECT_EQ(writeProc(TIFFClientdata(tif.get()), row.data(), kWidth), 0);

    /* ...and the stream contents are untouched. */
    EXPECT_EQ(is.str(), bytes);
}

TEST(StreamRead, TransientFailureIsRecoverableAfterClear)
{
    GlobalDiagnostics diag;
    const std::string bytes = writeTiffToString(0x2A);
    std::istringstream is(bytes);
    TiffPtr tif = adopt(TIFFStreamOpen("transient.tif", &is));
    ASSERT_NE(tif, nullptr);

    /* TIFFReadRawStrip() seeks and reads the stream on every call, so it
     * observes the stream state directly. */
    std::vector<uint8_t> buf(kWidth, 0);
    ASSERT_EQ(TIFFReadRawStrip(tif.get(), 0, buf.data(), kWidth),
              static_cast<tmsize_t>(kWidth));
    EXPECT_EQ(buf, std::vector<uint8_t>(kWidth, 0x2A));

    /* While the stream is failed, seeks and reads surface as errors. */
    is.setstate(std::ios::failbit);
    std::fill(buf.begin(), buf.end(), 0);
    EXPECT_EQ(TIFFReadRawStrip(tif.get(), 0, buf.data(), kWidth),
              static_cast<tmsize_t>(-1));
    EXPECT_FALSE(GlobalDiagnostics::errors().empty());

    /* The stream procedures do not clear a failure set by the caller (the
     * read procedure only clears the eofbit and failbit set by its own
     * short read, see ShortReadLeavesHandleUsable), so recovery is the
     * caller's: after clearing the state externally, the same handle works
     * again. */
    is.clear();
    EXPECT_EQ(TIFFReadRawStrip(tif.get(), 0, buf.data(), kWidth),
              static_cast<tmsize_t>(kWidth));
    EXPECT_EQ(buf, std::vector<uint8_t>(kWidth, 0x2A));
}

/* Regression test for issue #1000: a short read at the end of the stream set
 * eofbit and failbit and left them set, so every later seek failed and the
 * handle became unusable.  A failed EXIF directory read at the last byte of
 * the file must leave the main IFDs reachable, as with TIFFOpen(). */
TEST(StreamRead, ShortReadLeavesHandleUsable)
{
    GlobalDiagnostics diag;
    /* The ostream adapter cannot read back the first directory to link
     * the second one, so write the two-directory file in memory. */
    MemoryTiff mem;
    {
        TiffPtr wr = adopt(mem.open("w"));
        ASSERT_NE(wr, nullptr);
        writeImage(wr.get(), 0x10);
        ASSERT_EQ(TIFFWriteDirectory(wr.get()), 1);
        writeImage(wr.get(), 0x20);
    }
    const std::string bytes(mem.data().begin(), mem.data().end());
    ASSERT_TRUE(GlobalDiagnostics::errors().empty());

    std::istringstream is(bytes);
    TiffPtr tif = adopt(TIFFStreamOpen("short-read.tif", &is));
    ASSERT_NE(tif, nullptr);

    /* The directory count at the last byte cannot be read in full. */
    EXPECT_EQ(TIFFReadEXIFDirectory(tif.get(), bytes.size() - 1), 0);
    EXPECT_TRUE(
        GlobalDiagnostics::errorsContain("Can not read TIFF directory count"));
    /* The short read is reported to libtiff, not left in the stream. */
    EXPECT_TRUE(is.good());

    GlobalDiagnostics::errors().clear();
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    EXPECT_EQ(readRow(tif.get()), std::vector<uint8_t>(kWidth, 0x10));
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 1), 1);
    EXPECT_EQ(readRow(tif.get()), std::vector<uint8_t>(kWidth, 0x20));
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(StreamRead, ReadProcReportsShortCountAtEnd)
{
    GlobalDiagnostics diag;
    const std::string bytes = writeTiffToString(0x30);
    std::istringstream is(bytes);
    TiffPtr tif = adopt(TIFFStreamOpen("short-count.tif", &is));
    ASSERT_NE(tif, nullptr);

    TIFFReadWriteProc readProc = TIFFGetReadProc(tif.get());
    TIFFSeekProc seek = TIFFGetSeekProc(tif.get());
    thandle_t fd = TIFFClientdata(tif.get());

    /* Like read(2): the short count is returned, the stream stays usable,
     * and a read at the end returns zero. */
    char buf[16];
    ASSERT_EQ(seek(fd, bytes.size() - 2, SEEK_SET), bytes.size() - 2);
    EXPECT_EQ(readProc(fd, buf, sizeof(buf)), 2);
    EXPECT_TRUE(is.good());
    EXPECT_EQ(readProc(fd, buf, sizeof(buf)), 0);
    EXPECT_TRUE(is.good());
    EXPECT_EQ(seek(fd, 0, SEEK_SET), 0u);
    EXPECT_EQ(readProc(fd, buf, 2), 2);
    EXPECT_EQ(std::string(buf, 2), bytes.substr(0, 2));
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(StreamRead, ReadProcKeepsCallerFailure)
{
    GlobalDiagnostics diag;
    const std::string bytes = writeTiffToString(0x31);
    std::istringstream is(bytes);
    TiffPtr tif = adopt(TIFFStreamOpen("caller-fail.tif", &is));
    ASSERT_NE(tif, nullptr);

    /* A failure set by the caller before the read is not cleared by it. */
    TIFFReadWriteProc readProc = TIFFGetReadProc(tif.get());
    is.setstate(std::ios::failbit);
    char buf[4];
    EXPECT_EQ(readProc(TIFFClientdata(tif.get()), buf, sizeof(buf)), 0);
    EXPECT_TRUE(is.fail());
    EXPECT_FALSE(is.bad());
}

/* A read-only stream buffer over a string that reports an I/O error, by
 * throwing, instead of end-of-file once its data is exhausted.  istream
 * catches the exception and sets badbit. */
class FailingBuf : public std::streambuf
{
  public:
    explicit FailingBuf(std::string data) : data_(std::move(data))
    {
        setg(&data_[0], &data_[0], &data_[0] + data_.size());
    }

  protected:
    int_type underflow() override { throw std::runtime_error("I/O error"); }

    pos_type seekoff(off_type off, std::ios_base::seekdir dir,
                     std::ios_base::openmode) override
    {
        off_type base = 0;
        if (dir == std::ios_base::cur)
        {
            base = gptr() - eback();
        }
        else if (dir == std::ios_base::end)
        {
            base = static_cast<off_type>(data_.size());
        }
        return seekpos(pos_type(base + off), std::ios_base::in);
    }

    pos_type seekpos(pos_type pos, std::ios_base::openmode) override
    {
        const off_type p = pos;
        if (p < 0 || p > static_cast<off_type>(data_.size()))
        {
            return pos_type(off_type(-1));
        }
        setg(eback(), eback() + p, egptr());
        return pos;
    }

  private:
    std::string data_;
};

TEST(StreamRead, ReadProcKeepsBadBit)
{
    GlobalDiagnostics diag;
    const std::string bytes = writeTiffToString(0x32);
    FailingBuf buf(bytes);
    std::istream is(&buf);
    TiffPtr tif = adopt(TIFFStreamOpen("bad.tif", &is));
    ASSERT_NE(tif, nullptr);

    TIFFReadWriteProc readProc = TIFFGetReadProc(tif.get());
    TIFFSeekProc seek = TIFFGetSeekProc(tif.get());
    thandle_t fd = TIFFClientdata(tif.get());

    /* A read that runs into an I/O error sets badbit, which the read
     * procedure keeps: unlike a short read at end-of-file, the handle
     * stays failed. */
    char out[16];
    ASSERT_EQ(seek(fd, bytes.size() - 2, SEEK_SET), bytes.size() - 2);
    /* How much of the data before the error is counted depends on the
     * standard library. */
    const tmsize_t n = readProc(fd, out, sizeof(out));
    EXPECT_GE(n, 0);
    EXPECT_LE(n, 2);
    EXPECT_TRUE(is.bad());
    EXPECT_EQ(seek(fd, 0, SEEK_SET), static_cast<uint64_t>(-1));
}

TEST(StreamRead, SeekProcReturnsBaseRelativePositions)
{
    GlobalDiagnostics diag;
    const std::string plain = writeTiffToString(0x13);
    std::istringstream is(std::string(kPrefix, 'X') + plain);
    is.seekg(kPrefix);
    TiffPtr tif = adopt(TIFFStreamOpen("seek-r.tif", &is));
    ASSERT_NE(tif, nullptr);

    TIFFSeekProc seek = TIFFGetSeekProc(tif.get());
    ASSERT_NE(seek, nullptr);
    thandle_t fd = TIFFClientdata(tif.get());

    /* The istream seek procedure is consistently base-relative: SEEK_SET
     * offsets are taken relative to the base and the returned positions
     * are relative to it too (contrast with the ostream procedure, which
     * returns absolute positions). */
    EXPECT_EQ(seek(fd, 0, SEEK_SET), 0u);
    EXPECT_EQ(seek(fd, 8, SEEK_SET), 8u);
    EXPECT_EQ(seek(fd, 0, SEEK_END), plain.size());
    EXPECT_EQ(seek(fd, 0, SEEK_CUR), plain.size());
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(StreamRead, SizeProcReportsAbsoluteSize)
{
    GlobalDiagnostics diag;
    const std::string plain = writeTiffToString(0x13);
    std::istringstream is(std::string(kPrefix, 'X') + plain);
    is.seekg(kPrefix);
    TiffPtr tif = adopt(TIFFStreamOpen("size-r.tif", &is));
    ASSERT_NE(tif, nullptr);

    /* Surprise: as on the write side, the size procedure reports the
     * absolute stream length, prefix included, although every file
     * offset on this handle is base-relative.  Size-derived bounds
     * checks therefore overestimate the file size by the base. */
    TIFFSizeProc size = TIFFGetSizeProc(tif.get());
    ASSERT_NE(size, nullptr);
    const std::streamoff before = static_cast<std::streamoff>(is.tellg());
    EXPECT_EQ(size(TIFFClientdata(tif.get())), kPrefix + plain.size());
    /* The size query restores the read position. */
    EXPECT_EQ(static_cast<std::streamoff>(is.tellg()), before);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(StreamRead, MapProcIsDummy)
{
    GlobalDiagnostics diag;
    const std::string bytes = writeTiffToString(0x4D);
    std::istringstream is(bytes);
    TiffPtr tif = adopt(TIFFStreamOpen("map.tif", &is));
    ASSERT_NE(tif, nullptr);

    /* Streams cannot be mapped: the registered map procedure declines
     * every request and the unmap procedure is a no-op. */
    TIFFMapFileProc map = TIFFGetMapFileProc(tif.get());
    ASSERT_NE(map, nullptr);
    void *base = nullptr;
    toff_t size = 0;
    EXPECT_EQ(map(TIFFClientdata(tif.get()), &base, &size), 0);
    TIFFUnmapFileProc unmap = TIFFGetUnmapFileProc(tif.get());
    ASSERT_NE(unmap, nullptr);
    unmap(TIFFClientdata(tif.get()), nullptr, 0);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

} // namespace

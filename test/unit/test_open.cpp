/*
 * Black-box tests for opening and closing TIFF handles and for the handle
 * accessors (tif_open.c, tif_close.c, tif_flush.c, tif_unix.c and
 * TIFFSetWriteOffset in tif_write.c).
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * TIFFOpen()/TIFFFdOpen() need real files, so this suite (alone) creates
 * temporary files under $TMPDIR.  Everything else goes through the in-memory
 * MemoryTiff fixture or a small counting client stream local to this file.
 *
 * TIFFOpenW() and TIFFOpenWExt() exist only on Windows; their signatures are
 * pinned in test_api_signatures.cpp and they have no behavioural test here.
 */

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#endif

#include <gtest/gtest.h>

#include "tiff_test_support.h"
#include "tiffio.h"

#ifdef _WIN32
/* For USE_WIN32_FILEIO, which tells which I/O backend the library uses.
 * Include it after tiffio.h: defined before it, it makes thandle_t a Win32
 * handle type instead of void *, as the client procedures here expect. */
#include "tif_config.h"
#endif

namespace
{

using tifftest::ErrorCapture;
using tifftest::GlobalDiagnostics;
using tifftest::MemoryTiff;

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

constexpr uint32_t kWidth = 4;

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

/*
 * Client stream with call counters, for observing which client procedures
 * the library calls.  Like MemoryTiff, it must outlive the TIFF handle.
 */
struct CountingStream
{
    std::vector<uint8_t> data;
    uint64_t pos = 0;
    int closeCalls = 0;
    int mapCalls = 0;
    int unmapCalls = 0;

    /* What mapProc does; by default it declines. */
    enum class Map
    {
        decline,  /* returns 0 */
        whole,    /* maps the data */
        nullBase, /* returns 1 with no address */
        tooLarge, /* maps the data, reporting a size beyond tmsize_t */
        prefix    /* maps a separate copy of the first mapPrefix bytes */
    };
    Map map = Map::decline;
    size_t mapPrefix = 0;
    std::unique_ptr<uint8_t[]> prefixCopy;

    static tmsize_t readProc(thandle_t h, void *buf, tmsize_t size)
    {
        auto *s = static_cast<CountingStream *>(h);
        if (size <= 0 || s->pos >= s->data.size())
        {
            return 0;
        }
        uint64_t avail = s->data.size() - s->pos;
        uint64_t n = static_cast<uint64_t>(size) < avail
                         ? static_cast<uint64_t>(size)
                         : avail;
        std::memcpy(buf, s->data.data() + s->pos, static_cast<size_t>(n));
        s->pos += n;
        return static_cast<tmsize_t>(n);
    }

    static tmsize_t writeProc(thandle_t h, void *buf, tmsize_t size)
    {
        auto *s = static_cast<CountingStream *>(h);
        if (size <= 0)
        {
            return 0;
        }
        uint64_t end = s->pos + static_cast<uint64_t>(size);
        if (end > s->data.size())
        {
            s->data.resize(static_cast<size_t>(end), 0);
        }
        std::memcpy(s->data.data() + s->pos, buf, static_cast<size_t>(size));
        s->pos = end;
        return size;
    }

    static toff_t seekProc(thandle_t h, toff_t off, int whence)
    {
        auto *s = static_cast<CountingStream *>(h);
        switch (whence)
        {
            case SEEK_SET:
                s->pos = off;
                break;
            case SEEK_CUR:
                s->pos += off;
                break;
            case SEEK_END:
                s->pos = s->data.size() + off;
                break;
            default:
                return static_cast<toff_t>(-1);
        }
        return s->pos;
    }

    static int closeProc(thandle_t h)
    {
        static_cast<CountingStream *>(h)->closeCalls++;
        return 0;
    }

    static toff_t sizeProc(thandle_t h)
    {
        return static_cast<CountingStream *>(h)->data.size();
    }

    /* By default declines to map, so the library falls back to
     * read/seek; see Map for the other behaviours. */
    static int mapProc(thandle_t h, void **base, toff_t *size)
    {
        auto *s = static_cast<CountingStream *>(h);
        s->mapCalls++;
        *base = nullptr;
        *size = 0;
        switch (s->map)
        {
            case Map::decline:
                return 0;
            case Map::whole:
                *base = s->data.data();
                *size = s->data.size();
                return 1;
            case Map::nullBase:
                *size = s->data.size();
                return 1;
            case Map::tooLarge:
                *base = s->data.data();
                *size = static_cast<toff_t>(TIFF_TMSIZE_T_MAX) + 1;
                return 1;
            case Map::prefix:
                /* A separate allocation, so that a read past it is
                 * caught by AddressSanitizer. */
                s->prefixCopy.reset(new uint8_t[s->mapPrefix]);
                std::memcpy(s->prefixCopy.get(), s->data.data(), s->mapPrefix);
                *base = s->prefixCopy.get();
                *size = s->mapPrefix;
                return 1;
        }
        return 0;
    }

    static void unmapProc(thandle_t h, void *, toff_t)
    {
        static_cast<CountingStream *>(h)->unmapCalls++;
    }

    TIFF *open(const char *mode, bool withMapProcs = false)
    {
        pos = 0;
        if (mode[0] == 'w')
        {
            data.clear();
        }
        return TIFFClientOpen("counting.tif", mode, this, readProc, writeProc,
                              seekProc, closeProc, sizeProc,
                              withMapProcs ? mapProc : nullptr,
                              withMapProcs ? unmapProc : nullptr);
    }
};

/* ===================================================================
 * TIFFClientOpen / TIFFClientOpenExt and the client procedure getters
 * =================================================================== */

TEST(ClientOpen, WriteThenReadRoundTripsThroughClientProcs)
{
    CountingStream s;
    {
        TiffPtr tif = adopt(s.open("w"));
        ASSERT_NE(tif, nullptr);
        writeImage(tif.get(), 7);
    }
    ASSERT_GE(s.data.size(), 8u);
    {
        TiffPtr tif = adopt(s.open("r"));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(readRow(tif.get()), std::vector<uint8_t>(kWidth, 7));
    }
}

TEST(ClientOpen, ProcGettersReturnRegisteredProcs)
{
    CountingStream s;
    TiffPtr tif = adopt(s.open("w", /*withMapProcs=*/true));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFGetReadProc(tif.get()), &CountingStream::readProc);
    EXPECT_EQ(TIFFGetWriteProc(tif.get()), &CountingStream::writeProc);
    EXPECT_EQ(TIFFGetSeekProc(tif.get()), &CountingStream::seekProc);
    EXPECT_EQ(TIFFGetCloseProc(tif.get()), &CountingStream::closeProc);
    EXPECT_EQ(TIFFGetSizeProc(tif.get()), &CountingStream::sizeProc);
    EXPECT_EQ(TIFFGetMapFileProc(tif.get()), &CountingStream::mapProc);
    EXPECT_EQ(TIFFGetUnmapFileProc(tif.get()), &CountingStream::unmapProc);
}

TEST(ClientOpen, MemoryTiffProcGettersAreNonNull)
{
    MemoryTiff mem;
    TiffPtr tif = adopt(mem.open("w"));
    ASSERT_NE(tif, nullptr);
    EXPECT_NE(TIFFGetReadProc(tif.get()), nullptr);
    EXPECT_NE(TIFFGetWriteProc(tif.get()), nullptr);
    EXPECT_NE(TIFFGetSeekProc(tif.get()), nullptr);
    EXPECT_NE(TIFFGetCloseProc(tif.get()), nullptr);
    EXPECT_NE(TIFFGetSizeProc(tif.get()), nullptr);
    /* MemoryTiff registers no map/unmap procedures.  Current behaviour: the
     * library substitutes its own no-op defaults, so the getters return
     * non-null pointers rather than the NULL that was passed in. */
    EXPECT_NE(TIFFGetMapFileProc(tif.get()), nullptr);
    EXPECT_NE(TIFFGetUnmapFileProc(tif.get()), nullptr);
}

TEST(ClientOpen, NullMapProcsAreReplacedByLibraryDefaults)
{
    CountingStream a;
    CountingStream b;
    TiffPtr ta = adopt(a.open("w"));
    TiffPtr tb = adopt(b.open("w"));
    ASSERT_NE(ta, nullptr);
    ASSERT_NE(tb, nullptr);
    /* Records current behaviour: both handles share the same defaults. */
    EXPECT_NE(TIFFGetMapFileProc(ta.get()), nullptr);
    EXPECT_EQ(TIFFGetMapFileProc(ta.get()), TIFFGetMapFileProc(tb.get()));
    EXPECT_NE(TIFFGetUnmapFileProc(ta.get()), nullptr);
    EXPECT_EQ(TIFFGetUnmapFileProc(ta.get()), TIFFGetUnmapFileProc(tb.get()));
}

TEST(ClientOpen, ReadModeTriesToMapAndFallsBackWhenMapDeclines)
{
    CountingStream s;
    {
        TiffPtr tif = adopt(s.open("w"));
        ASSERT_NE(tif, nullptr);
        writeImage(tif.get(), 3);
    }
    {
        TiffPtr tif = adopt(s.open("r", /*withMapProcs=*/true));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(s.mapCalls, 1);
        EXPECT_EQ(readRow(tif.get()), std::vector<uint8_t>(kWidth, 3));
    }
    /* Nothing was mapped, so nothing is unmapped on close. */
    EXPECT_EQ(s.unmapCalls, 0);
}

/*
 * A map procedure that reports success with no address, or with a size
 * beyond tmsize_t, gives a mapping the library cannot use.  It used to be
 * kept, checked only by a debug assert() (#1045); now it is released and
 * the file is read through the read procedure.
 */
TEST(ClientOpen, UnusableMappingFallsBackToReads)
{
    for (CountingStream::Map map :
         {CountingStream::Map::nullBase, CountingStream::Map::tooLarge})
    {
        SCOPED_TRACE(static_cast<int>(map));
        CountingStream s;
        {
            TiffPtr tif = adopt(s.open("w"));
            ASSERT_NE(tif, nullptr);
            writeImage(tif.get(), 3);
        }
        s.map = map;
        {
            TiffPtr tif = adopt(s.open("r", /*withMapProcs=*/true));
            ASSERT_NE(tif, nullptr);
            EXPECT_EQ(s.mapCalls, 1);
            EXPECT_EQ(readRow(tif.get()), std::vector<uint8_t>(kWidth, 3));
        }
        /* A mapping with an address is released once, at open. */
        EXPECT_EQ(s.unmapCalls, map == CountingStream::Map::tooLarge ? 1 : 0);
    }
}

/*
 * A mapping shorter than a directory count: walking the directories must
 * not read past it.  TIFFAdvanceDirectory() computed tif_size - 2, which
 * wrapped for a one-byte mapping, and read two bytes from it (#1045).
 */
TEST(ClientOpen, ShortMappingIsNotReadPast)
{
    CountingStream s;
    {
        TiffPtr tif = adopt(s.open("w"));
        ASSERT_NE(tif, nullptr);
        writeImage(tif.get(), 3);
    }
    s.map = CountingStream::Map::prefix;
    s.mapPrefix = 1;
    s.pos = 0;
    ErrorCapture cap;
    TiffPtr tif = adopt(TIFFClientOpenExt(
        "counting.tif", "rh", &s, CountingStream::readProc,
        CountingStream::writeProc, CountingStream::seekProc,
        CountingStream::closeProc, CountingStream::sizeProc,
        CountingStream::mapProc, CountingStream::unmapProc, cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 0u);
    EXPECT_FALSE(cap.errors().empty());
}

/*
 * A BigTIFF whose first directory offset is 4 GiB past the real one.
 * Where tmsize_t is 32 bits wide, the mapped directory reader truncated
 * the offset and read the real directory (#1045); the offset lies beyond
 * the mapping, so no directory may be read on any platform.
 */
TEST(ClientOpen, MappedDirectoryOffsetBeyondMappingIsRejected)
{
    CountingStream s;
    {
        TiffPtr tif = adopt(s.open("w8l"));
        ASSERT_NE(tif, nullptr);
        writeImage(tif.get(), 3);
    }
    ASSERT_GE(s.data.size(), 16u);
    ASSERT_EQ(s.data[0], 'I');
    uint64_t diroff = 0;
    for (int i = 7; i >= 0; i--)
    {
        diroff = (diroff << 8) | s.data[8 + static_cast<size_t>(i)];
    }
    diroff += uint64_t{1} << 32;
    for (size_t i = 0; i < 8; i++)
    {
        s.data[8 + i] = static_cast<uint8_t>(diroff >> (8 * i));
    }
    s.map = CountingStream::Map::whole;
    s.pos = 0;
    ErrorCapture cap;
    TiffPtr tif = adopt(TIFFClientOpenExt(
        "counting.tif", "r", &s, CountingStream::readProc,
        CountingStream::writeProc, CountingStream::seekProc,
        CountingStream::closeProc, CountingStream::sizeProc,
        CountingStream::mapProc, CountingStream::unmapProc, cap.options()));
    uint32_t width = 0;
    EXPECT_TRUE(tif == nullptr ||
                TIFFGetField(tif.get(), TIFFTAG_IMAGEWIDTH, &width) == 0);
    EXPECT_EQ(width, 0u);
}

TEST(ClientOpen, ReadModeWithLowercaseMDoesNotMap)
{
    CountingStream s;
    {
        TiffPtr tif = adopt(s.open("w"));
        ASSERT_NE(tif, nullptr);
        writeImage(tif.get(), 3);
    }
    TiffPtr tif = adopt(s.open("rm", /*withMapProcs=*/true));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(s.mapCalls, 0);
}

TEST(ClientOpenExt, FailingOpenReportsThroughOptionsHandler)
{
    MemoryTiff mem;
    mem.data() = {'n', 'o', 't', ' ', 'a', ' ', 't', 'i', 'f', 'f'};
    ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    EXPECT_TRUE(cap.errorsContain("Not a TIFF"));
}

TEST(ClientOpenExt, FailedOpenDoesNotCallCloseProc)
{
    CountingStream s;
    s.data = {'n', 'o', 't', ' ', 'a', ' ', 't', 'i', 'f', 'f'};
    ErrorCapture cap;
    TIFF *tif =
        TIFFClientOpenExt("counting.tif", "r", &s, CountingStream::readProc,
                          CountingStream::writeProc, CountingStream::seekProc,
                          CountingStream::closeProc, CountingStream::sizeProc,
                          nullptr, nullptr, cap.options());
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    /* Records current behaviour: on failure the stream stays open and is
     * the caller's to close. */
    EXPECT_EQ(s.closeCalls, 0);
    EXPECT_FALSE(cap.errors().empty());
}

TEST(ClientOpenExt, BadModeFailsWithError)
{
    CountingStream s;
    ErrorCapture cap;
    TIFF *tif =
        TIFFClientOpenExt("counting.tif", "x", &s, CountingStream::readProc,
                          CountingStream::writeProc, CountingStream::seekProc,
                          CountingStream::closeProc, CountingStream::sizeProc,
                          nullptr, nullptr, cap.options());
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    EXPECT_TRUE(cap.errorsContain("Bad mode"));
    EXPECT_EQ(s.closeCalls, 0);
}

TEST(ClientOpen, ReadOfHeaderOnlyFileFails)
{
    /* A valid little-endian classic header whose first IFD offset points
     * at the end of the file: the header is readable but there is no
     * directory.  Records current behaviour: "r" fails to open. */
    MemoryTiff mem;
    mem.data() = {'I', 'I', 42, 0, 8, 0, 0, 0};
    ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    EXPECT_FALSE(cap.errors().empty());
}

TEST(ClientOpen, HeaderOnlyModeOpensHeaderOnlyFile)
{
    /* With the 'h' mode flag the first directory is not read, so the same
     * header-only file opens; it has no directory to read. */
    MemoryTiff mem;
    mem.data() = {'I', 'I', 42, 0, 8, 0, 0, 0};
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("rh", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFReadDirectory(tif.get()), 0);
}

TEST(ClientOpen, TruncatedHeaderFails)
{
    MemoryTiff mem;
    mem.data() = {'I', 'I', 42, 0};
    ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    EXPECT_TRUE(cap.errorsContain("Cannot read TIFF header"));
}

/* ===================================================================
 * TIFFClose / TIFFCleanup
 * =================================================================== */

TEST(Close, CallsCloseProcOnce)
{
    CountingStream s;
    TIFF *tif = s.open("w");
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(s.closeCalls, 0);
    TIFFClose(tif);
    EXPECT_EQ(s.closeCalls, 1);
}

TEST(Close, FlushesPendingDirectory)
{
    MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    writeImage(tif, 5);
    TIFFClose(tif);

    TiffPtr rd = adopt(mem.open("r"));
    ASSERT_NE(rd, nullptr);
    EXPECT_EQ(readRow(rd.get()), std::vector<uint8_t>(kWidth, 5));
}

TEST(Cleanup, FreesWithoutCallingCloseProc)
{
    CountingStream s;
    TIFF *tif = s.open("w");
    ASSERT_NE(tif, nullptr);
    writeImage(tif, 9);
    TIFFCleanup(tif);
    EXPECT_EQ(s.closeCalls, 0);

    /* TIFFCleanup flushes a writable handle, so the image is complete. */
    TiffPtr rd = adopt(s.open("r"));
    ASSERT_NE(rd, nullptr);
    EXPECT_EQ(readRow(rd.get()), std::vector<uint8_t>(kWidth, 9));
}

/* ===================================================================
 * TIFFFlush / TIFFFlushData / TIFFSetWriteOffset
 * =================================================================== */

TEST(Flush, FlushDataWritesBufferedStripData)
{
    MemoryTiff mem;
    TiffPtr tif = adopt(mem.open("w"));
    ASSERT_NE(tif, nullptr);
    /* Opening for write writes the 8-byte classic header immediately. */
    EXPECT_EQ(mem.data().size(), 8u);
    writeImage(tif.get(), 0xAB);
    /* The scanline is buffered, not yet written. */
    EXPECT_EQ(mem.data().size(), 8u);

    ASSERT_EQ(TIFFFlushData(tif.get()), 1);
    ASSERT_EQ(mem.data().size(), 8u + kWidth);
    EXPECT_EQ(std::vector<uint8_t>(mem.data().begin() + 8, mem.data().end()),
              std::vector<uint8_t>(kWidth, 0xAB));
    /* The directory has not been written: the header IFD offset is 0. */
    EXPECT_EQ(mem.data()[4] | mem.data()[5] | mem.data()[6] | mem.data()[7], 0);
}

TEST(Flush, FlushWritesDataAndDirectory)
{
    MemoryTiff mem;
    TiffPtr tif = adopt(mem.open("w"));
    ASSERT_NE(tif, nullptr);
    writeImage(tif.get(), 0x5A);

    ASSERT_EQ(TIFFFlush(tif.get()), 1);
    ASSERT_GT(mem.data().size(), 8u + kWidth);
    EXPECT_EQ(std::vector<uint8_t>(mem.data().begin() + 8,
                                   mem.data().begin() + 8 + kWidth),
              std::vector<uint8_t>(kWidth, 0x5A));
    /* The header now points at a directory. */
    EXPECT_NE(mem.data()[4] | mem.data()[5] | mem.data()[6] | mem.data()[7], 0);

    /* The flushed bytes form a readable file while the handle is open. */
    MemoryTiff copy;
    copy.data() = mem.data();
    TiffPtr rd = adopt(copy.open("r"));
    ASSERT_NE(rd, nullptr);
    EXPECT_EQ(readRow(rd.get()), std::vector<uint8_t>(kWidth, 0x5A));
}

TEST(Flush, FlushSucceedsOnReadOnlyHandle)
{
    MemoryTiff mem;
    {
        TiffPtr tif = adopt(mem.open("w"));
        ASSERT_NE(tif, nullptr);
        writeImage(tif.get(), 1);
    }
    const std::vector<uint8_t> before = mem.data();
    TiffPtr tif = adopt(mem.open("r"));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFFlush(tif.get()), 1);
    EXPECT_EQ(TIFFFlushData(tif.get()), 1);
    EXPECT_EQ(mem.data(), before);
}

/* Set up a one-strip image for raw strip writes. */
void setupRawStripImage(TIFF *tif)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kWidth), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t{1}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t{1}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, uint32_t{1}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           static_cast<uint16_t>(PHOTOMETRIC_MINISBLACK)),
              1);
}

TEST(SetWriteOffset, WithoutResetRepeatedRawWritesAppendToStrip)
{
    MemoryTiff mem;
    TiffPtr tif = adopt(mem.open("w"));
    ASSERT_NE(tif, nullptr);
    setupRawStripImage(tif.get());

    std::vector<uint8_t> a(kWidth, 0x11);
    std::vector<uint8_t> b(kWidth, 0x22);
    ASSERT_EQ(TIFFWriteRawStrip(tif.get(), 0, a.data(), kWidth), kWidth);
    ASSERT_EQ(TIFFWriteRawStrip(tif.get(), 0, b.data(), kWidth), kWidth);

    /* Both writes landed contiguously after the header, and the strip
     * covers both. */
    EXPECT_EQ(TIFFGetStrileOffset(tif.get(), 0), 8u);
    EXPECT_EQ(TIFFGetStrileByteCount(tif.get(), 0), 2u * kWidth);
    ASSERT_GE(mem.data().size(), 8u + 2u * kWidth);
    /* Build the expected bytes at their final size: GCC 15 reports a false
     * -Warray-bounds in libstdc++ when appending with vector::insert. */
    std::vector<uint8_t> expected(2 * static_cast<size_t>(kWidth));
    std::copy(a.begin(), a.end(), expected.begin());
    std::copy(b.begin(), b.end(), expected.begin() + kWidth);
    EXPECT_EQ(std::vector<uint8_t>(mem.data().begin() + 8,
                                   mem.data().begin() + 8 +
                                       2 * static_cast<ptrdiff_t>(kWidth)),
              expected);
}

TEST(SetWriteOffset, ZeroStartsAFreshStripAtTheExistingLocation)
{
    MemoryTiff mem;
    TiffPtr tif = adopt(mem.open("w"));
    ASSERT_NE(tif, nullptr);
    setupRawStripImage(tif.get());

    std::vector<uint8_t> a(kWidth, 0x11);
    std::vector<uint8_t> b(kWidth, 0x22);
    ASSERT_EQ(TIFFWriteRawStrip(tif.get(), 0, a.data(), kWidth), kWidth);
    TIFFSetWriteOffset(tif.get(), 0);
    ASSERT_EQ(TIFFWriteRawStrip(tif.get(), 0, b.data(), kWidth), kWidth);

    /* Records current behaviour: resetting the write offset makes the next
     * write start the strip afresh; since the new data fits in the space
     * already used, it overwrites the strip in place at offset 8. */
    EXPECT_EQ(TIFFGetStrileOffset(tif.get(), 0), 8u);
    EXPECT_EQ(TIFFGetStrileByteCount(tif.get(), 0), uint64_t{kWidth});
    ASSERT_EQ(mem.data().size(), 8u + kWidth);
    EXPECT_EQ(std::vector<uint8_t>(mem.data().begin() + 8, mem.data().end()),
              b);
}

TEST(SetWriteOffset, ZeroWithLargerDataRelocatesStripToEndOfFile)
{
    MemoryTiff mem;
    TiffPtr tif = adopt(mem.open("w"));
    ASSERT_NE(tif, nullptr);
    setupRawStripImage(tif.get());

    std::vector<uint8_t> a(kWidth, 0x11);
    std::vector<uint8_t> b(2 * static_cast<size_t>(kWidth), 0x22);
    ASSERT_EQ(TIFFWriteRawStrip(tif.get(), 0, a.data(), kWidth), kWidth);
    TIFFSetWriteOffset(tif.get(), 0);
    ASSERT_EQ(TIFFWriteRawStrip(tif.get(), 0, b.data(),
                                2 * static_cast<tmsize_t>(kWidth)),
              2 * kWidth);

    /* The larger strip does not fit in place, so it is appended at the end
     * of the file (after the first strip's bytes). */
    const uint64_t relocated = 8u + kWidth;
    EXPECT_EQ(TIFFGetStrileOffset(tif.get(), 0), relocated);
    EXPECT_EQ(TIFFGetStrileByteCount(tif.get(), 0),
              2 * static_cast<uint64_t>(kWidth));
    ASSERT_EQ(mem.data().size(), relocated + 2 * static_cast<uint64_t>(kWidth));
    EXPECT_EQ(
        std::vector<uint8_t>(mem.data().begin() + relocated, mem.data().end()),
        b);
}

/* ===================================================================
 * Handle accessors: name, descriptor, mode, client data
 * =================================================================== */

TEST(Accessors, FileNameIsNameGivenAtOpen)
{
    MemoryTiff mem;
    TiffPtr tif = adopt(mem.open("w"));
    ASSERT_NE(tif, nullptr);
    ASSERT_NE(TIFFFileName(tif.get()), nullptr);
    EXPECT_STREQ(TIFFFileName(tif.get()), "memory.tif");
}

TEST(Accessors, SetFileNameReturnsPreviousAndStoresPointer)
{
    MemoryTiff mem;
    TiffPtr tif = adopt(mem.open("w"));
    ASSERT_NE(tif, nullptr);
    const char *original = TIFFFileName(tif.get());

    static const char renamed[] = "renamed.tif";
    const char *prev = TIFFSetFileName(tif.get(), renamed);
    EXPECT_EQ(prev, original);
    /* Records current behaviour: the pointer is stored, not copied, so the
     * caller must keep the string alive while the handle uses it. */
    EXPECT_EQ(TIFFFileName(tif.get()), renamed);

    EXPECT_EQ(TIFFSetFileName(tif.get(), original), renamed);
    EXPECT_EQ(TIFFFileName(tif.get()), original);
}

TEST(Accessors, FilenoRoundTrips)
{
    MemoryTiff mem;
    TiffPtr tif = adopt(mem.open("w"));
    ASSERT_NE(tif, nullptr);
    /* Records current behaviour: a client-opened handle has descriptor 0,
     * since TIFFClientOpen never sets one. */
    const int original = TIFFFileno(tif.get());
    EXPECT_EQ(original, 0);

    EXPECT_EQ(TIFFSetFileno(tif.get(), 42), original);
    EXPECT_EQ(TIFFFileno(tif.get()), 42);
    EXPECT_EQ(TIFFSetFileno(tif.get(), original), 42);
    EXPECT_EQ(TIFFFileno(tif.get()), original);
}

TEST(Accessors, GetModeReflectsOpenMode)
{
    MemoryTiff mem;
    {
        TiffPtr tif = adopt(mem.open("w"));
        ASSERT_NE(tif, nullptr);
        /* O_CREAT and O_TRUNC are stripped from the stored mode. */
        EXPECT_EQ(TIFFGetMode(tif.get()), O_RDWR);
        writeImage(tif.get(), 1);
    }
    {
        TiffPtr tif = adopt(mem.open("r"));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFGetMode(tif.get()), O_RDONLY);
    }
    {
        TiffPtr tif = adopt(mem.open("r+"));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFGetMode(tif.get()), O_RDWR);
    }
    {
        TiffPtr tif = adopt(mem.open("a"));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFGetMode(tif.get()), O_RDWR);
    }
}

TEST(Accessors, SetModeReturnsPreviousAndSwitchesMode)
{
    MemoryTiff mem;
    TiffPtr tif = adopt(mem.open("w"));
    ASSERT_NE(tif, nullptr);
    writeImage(tif.get(), 1);

    EXPECT_EQ(TIFFSetMode(tif.get(), O_RDONLY), O_RDWR);
    EXPECT_EQ(TIFFGetMode(tif.get()), O_RDONLY);
    /* The switched mode takes effect: a read-only handle does not flush. */
    EXPECT_EQ(TIFFFlush(tif.get()), 1);
    EXPECT_EQ(mem.data().size(), 8u);

    EXPECT_EQ(TIFFSetMode(tif.get(), O_RDWR), O_RDONLY);
    EXPECT_EQ(TIFFGetMode(tif.get()), O_RDWR);
    EXPECT_EQ(TIFFFlush(tif.get()), 1);
    EXPECT_GT(mem.data().size(), 8u);
}

TEST(Accessors, ClientdataIsHandleGivenAtOpen)
{
    CountingStream s;
    TiffPtr tif = adopt(s.open("w"));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFClientdata(tif.get()), static_cast<thandle_t>(&s));
}

TEST(Accessors, SetClientdataReturnsPreviousAndRedirectsIo)
{
    CountingStream s1;
    CountingStream s2;
    TIFF *tif = s1.open("w");
    ASSERT_NE(tif, nullptr);
    writeImage(tif, 4);

    EXPECT_EQ(TIFFSetClientdata(tif, &s2), static_cast<thandle_t>(&s1));
    EXPECT_EQ(TIFFClientdata(tif), static_cast<thandle_t>(&s2));

    /* The client procs now receive the new handle: closing flushes the
     * image data to, and closes, s2 rather than s1. */
    const size_t s1Size = s1.data.size();
    TIFFClose(tif);
    EXPECT_EQ(s1.closeCalls, 0);
    EXPECT_EQ(s1.data.size(), s1Size);
    EXPECT_EQ(s2.closeCalls, 1);
    EXPECT_FALSE(s2.data.empty());
}

/* ===================================================================
 * Real files: TIFFOpen / TIFFOpenExt / TIFFFdOpen / TIFFFdOpenExt
 * =================================================================== */

#ifndef _WIN32
/*
 * The file-based tests use POSIX mkstemp() and file descriptors.  On Windows
 * TIFFFdOpen() takes an OS file HANDLE rather than a C runtime descriptor,
 * so these tests are POSIX-only.
 */

/* A uniquely named temporary file, removed on destruction. */
class TempFile
{
  public:
    TempFile()
    {
        const char *dir = std::getenv("TMPDIR");
        if (dir == nullptr || *dir == '\0')
        {
            dir = "/tmp";
        }
        std::string tmpl = std::string(dir) + "/libtiff-unit-open-XXXXXX";
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        const mode_t mask = umask(077);
        fd_ = mkstemp(buf.data());
        umask(mask);
        if (fd_ >= 0)
        {
            path_ = buf.data();
        }
    }

    ~TempFile()
    {
        if (fd_ >= 0)
        {
            close(fd_);
        }
        if (!path_.empty())
        {
            (void)unlink(path_.c_str());
        }
    }

    TempFile(const TempFile &) = delete;
    TempFile &operator=(const TempFile &) = delete;

    bool ok() const { return !path_.empty(); }

    const char *path() const { return path_.c_str(); }

    /* The descriptor from mkstemp(); ownership passes to the caller. */
    int releaseFd()
    {
        int fd = fd_;
        fd_ = -1;
        return fd;
    }

    /* Close the descriptor from mkstemp() (the file stays, empty). */
    void closeFd()
    {
        if (fd_ >= 0)
        {
            close(fd_);
        }
        fd_ = -1;
    }

    std::vector<uint8_t> contents() const
    {
        std::ifstream in(path_, std::ios::binary);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(in),
                                    std::istreambuf_iterator<char>());
    }

    void setContents(const std::vector<uint8_t> &bytes) const
    {
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char *>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
    }

  private:
    int fd_ = -1;
    std::string path_;
};

/* Write a one-image file at path with TIFFOpen and the given mode. */
void writeFile(const char *path, const char *mode, uint8_t value)
{
    TiffPtr tif = adopt(TIFFOpen(path, mode));
    ASSERT_NE(tif, nullptr);
    writeImage(tif.get(), value);
}

TEST(Open, WriteModeCreatesValidFile)
{
    TempFile tmp;
    ASSERT_TRUE(tmp.ok());
    tmp.closeFd();
    writeFile(tmp.path(), "w", 0x42);

    const std::vector<uint8_t> bytes = tmp.contents();
    ASSERT_GE(bytes.size(), 8u);
    /* Classic TIFF header in host byte order. */
    EXPECT_TRUE((bytes[0] == 'I' && bytes[1] == 'I') ||
                (bytes[0] == 'M' && bytes[1] == 'M'));

    TiffPtr tif = adopt(TIFFOpen(tmp.path(), "r"));
    ASSERT_NE(tif, nullptr);
    EXPECT_STREQ(TIFFFileName(tif.get()), tmp.path());
    EXPECT_EQ(TIFFGetMode(tif.get()), O_RDONLY);
    EXPECT_FALSE(TIFFIsBigTIFF(tif.get()));
    EXPECT_EQ(readRow(tif.get()), std::vector<uint8_t>(kWidth, 0x42));
}

TEST(Open, WriteModeTruncatesExistingFile)
{
    TempFile tmp;
    ASSERT_TRUE(tmp.ok());
    tmp.closeFd();
    writeFile(tmp.path(), "w", 1);
    writeFile(tmp.path(), "w", 2);

    TiffPtr tif = adopt(TIFFOpen(tmp.path(), "r"));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 1u);
    EXPECT_EQ(readRow(tif.get()), std::vector<uint8_t>(kWidth, 2));
}

TEST(Open, AppendModeAddsDirectory)
{
    TempFile tmp;
    ASSERT_TRUE(tmp.ok());
    tmp.closeFd();
    writeFile(tmp.path(), "w", 1);
    writeFile(tmp.path(), "a", 2);

    TiffPtr tif = adopt(TIFFOpen(tmp.path(), "r"));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 2u);
    EXPECT_EQ(readRow(tif.get()), std::vector<uint8_t>(kWidth, 1));
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 1), 1);
    EXPECT_EQ(readRow(tif.get()), std::vector<uint8_t>(kWidth, 2));
}

TEST(Open, AppendModeCreatesMissingFile)
{
    TempFile tmp;
    ASSERT_TRUE(tmp.ok());
    tmp.closeFd();
    (void)unlink(tmp.path());
    writeFile(tmp.path(), "a", 6);

    TiffPtr tif = adopt(TIFFOpen(tmp.path(), "r"));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 1u);
    EXPECT_EQ(readRow(tif.get()), std::vector<uint8_t>(kWidth, 6));
}

TEST(Open, UpdateModeRewritesModifiedDirectory)
{
    TempFile tmp;
    ASSERT_TRUE(tmp.ok());
    tmp.closeFd();
    writeFile(tmp.path(), "w", 8);

    {
        TiffPtr tif = adopt(TIFFOpen(tmp.path(), "r+"));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFGetMode(tif.get()), O_RDWR);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ARTIST, "unit test"), 1);
    }

    TiffPtr tif = adopt(TIFFOpen(tmp.path(), "r"));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 1u);
    const char *artist = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_ARTIST, &artist), 1);
    EXPECT_STREQ(artist, "unit test");
    EXPECT_EQ(readRow(tif.get()), std::vector<uint8_t>(kWidth, 8));
}

TEST(Open, ReadNonexistentPathFailsWithError)
{
    TempFile tmp;
    ASSERT_TRUE(tmp.ok());
    tmp.closeFd();
    const std::string missing = std::string(tmp.path()) + "-missing";

    GlobalDiagnostics diag;
    TIFF *tif = TIFFOpen(missing.c_str(), "r");
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    ASSERT_FALSE(GlobalDiagnostics::errors().empty());
    EXPECT_TRUE(GlobalDiagnostics::errorsContain(missing.c_str()));
}

TEST(Open, BadModeFailsWithError)
{
    TempFile tmp;
    ASSERT_TRUE(tmp.ok());
    tmp.closeFd();

    GlobalDiagnostics diag;
    TIFF *tif = TIFFOpen(tmp.path(), "x");
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    EXPECT_TRUE(GlobalDiagnostics::errorsContain("Bad mode"));
    /* The existing file is untouched. */
    EXPECT_TRUE(tmp.contents().empty());
}

TEST(Open, BigTiffMode)
{
    TempFile tmp;
    ASSERT_TRUE(tmp.ok());
    tmp.closeFd();
    {
        TiffPtr tif = adopt(TIFFOpen(tmp.path(), "w8"));
        ASSERT_NE(tif, nullptr);
        EXPECT_TRUE(TIFFIsBigTIFF(tif.get()));
        writeImage(tif.get(), 0x77);
    }

    const std::vector<uint8_t> bytes = tmp.contents();
    ASSERT_GE(bytes.size(), 16u);
    const bool big = bytes[0] == 'M';
    const unsigned version =
        big ? (bytes[2] << 8) | bytes[3] : bytes[2] | (bytes[3] << 8);
    EXPECT_EQ(version, 43u);

    TiffPtr tif = adopt(TIFFOpen(tmp.path(), "r"));
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(TIFFIsBigTIFF(tif.get()));
    EXPECT_EQ(readRow(tif.get()), std::vector<uint8_t>(kWidth, 0x77));
}

TEST(Open, ByteOrderModes)
{
    struct Case
    {
        const char *mode;
        char magic;
        int bigEndian;
    };
    for (const Case &c : {Case{"wb", 'M', 1}, Case{"wl", 'I', 0}})
    {
        SCOPED_TRACE(c.mode);
        TempFile tmp;
        ASSERT_TRUE(tmp.ok());
        tmp.closeFd();
        {
            TiffPtr tif = adopt(TIFFOpen(tmp.path(), c.mode));
            ASSERT_NE(tif, nullptr);
            EXPECT_EQ(TIFFIsBigEndian(tif.get()), c.bigEndian);
            writeImage(tif.get(), 0x10);
        }
        const std::vector<uint8_t> bytes = tmp.contents();
        ASSERT_GE(bytes.size(), 8u);
        EXPECT_EQ(bytes[0], static_cast<uint8_t>(c.magic));
        EXPECT_EQ(bytes[1], static_cast<uint8_t>(c.magic));

        TiffPtr tif = adopt(TIFFOpen(tmp.path(), "r"));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFIsBigEndian(tif.get()), c.bigEndian);
        EXPECT_EQ(readRow(tif.get()), std::vector<uint8_t>(kWidth, 0x10));
    }
}

TEST(Open, FillOrderModes)
{
    struct Case
    {
        const char *mode;
        int msb2lsb;
    };
    for (const Case &c : {Case{"w", 1}, Case{"wB", 1}, Case{"wL", 0}})
    {
        SCOPED_TRACE(c.mode);
        TempFile tmp;
        ASSERT_TRUE(tmp.ok());
        tmp.closeFd();
        TiffPtr tif = adopt(TIFFOpen(tmp.path(), c.mode));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFIsMSB2LSB(tif.get()), c.msb2lsb);
    }
}

TEST(Open, NonTiffFileFailsWithDiagnostic)
{
    TempFile tmp;
    ASSERT_TRUE(tmp.ok());
    tmp.closeFd();
    tmp.setContents({'G', 'I', 'F', '8', '9', 'a', 0, 0, 0, 0, 0, 0});

    GlobalDiagnostics diag;
    TIFF *tif = TIFFOpen(tmp.path(), "r");
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    EXPECT_TRUE(GlobalDiagnostics::errorsContain("Not a TIFF"));
}

TEST(Open, HeaderOnlyFileFailsToOpenForRead)
{
    /* A valid header whose IFD offset points at end of file.  Records
     * current behaviour: TIFFOpen("r") fails, since the first directory
     * cannot be read. */
    TempFile tmp;
    ASSERT_TRUE(tmp.ok());
    tmp.closeFd();
    tmp.setContents({'I', 'I', 42, 0, 8, 0, 0, 0});

    ErrorCapture cap;
    TIFF *tif = TIFFOpenExt(tmp.path(), "r", cap.options());
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    EXPECT_FALSE(cap.errors().empty());
}

TEST(OpenExt, ErrorHandlerReceivesOpenFailure)
{
    TempFile tmp;
    ASSERT_TRUE(tmp.ok());
    tmp.closeFd();
    const std::string missing = std::string(tmp.path()) + "-missing";

    GlobalDiagnostics diag;
    ErrorCapture cap;
    TIFF *tif = TIFFOpenExt(missing.c_str(), "r", cap.options());
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    EXPECT_TRUE(cap.errorsContain(missing.c_str()));
    /* The options handler claims the message: the global one sees none. */
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(OpenExt, ErrorHandlerReceivesHeaderFailure)
{
    TempFile tmp;
    ASSERT_TRUE(tmp.ok());
    tmp.closeFd();
    tmp.setContents({'I', 'I', 42});

    GlobalDiagnostics diag;
    ErrorCapture cap;
    TIFF *tif = TIFFOpenExt(tmp.path(), "r", cap.options());
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    EXPECT_TRUE(cap.errorsContain("Cannot read TIFF header"));
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(FdOpen, AdoptsDescriptorAndClosesIt)
{
    TempFile tmp;
    ASSERT_TRUE(tmp.ok());
    const int fd = tmp.releaseFd();
    ASSERT_GE(fd, 0);

    TIFF *tif = TIFFFdOpen(fd, tmp.path(), "w");
    if (tif == nullptr)
    {
        close(fd);
    }
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFFileno(tif), fd);
    EXPECT_STREQ(TIFFFileName(tif), tmp.path());
    writeImage(tif, 0x33);
    TIFFClose(tif);

    /* TIFFClose closed the adopted descriptor. */
    errno = 0;
    EXPECT_EQ(fcntl(fd, F_GETFD), -1);
    EXPECT_EQ(errno, EBADF);

    TiffPtr rd = adopt(TIFFOpen(tmp.path(), "r"));
    ASSERT_NE(rd, nullptr);
    EXPECT_EQ(readRow(rd.get()), std::vector<uint8_t>(kWidth, 0x33));
}

TEST(FdOpen, FilenoRoundTrips)
{
    TempFile tmp;
    ASSERT_TRUE(tmp.ok());
    const int fd = tmp.releaseFd();
    ASSERT_GE(fd, 0);

    TIFF *tif = TIFFFdOpen(fd, tmp.path(), "w");
    if (tif == nullptr)
    {
        close(fd);
    }
    ASSERT_NE(tif, nullptr);
    TiffPtr guard = adopt(tif);

    EXPECT_EQ(TIFFFileno(tif), fd);
    /* TIFFSetFileno changes only the reported descriptor: I/O still goes
     * through the client data, so the handle stays usable. */
    EXPECT_EQ(TIFFSetFileno(tif, 1234), fd);
    EXPECT_EQ(TIFFFileno(tif), 1234);
    EXPECT_EQ(TIFFSetFileno(tif, fd), 1234);
    EXPECT_EQ(TIFFFileno(tif), fd);
}

/*
 * TIFFOpen() opens the file close-on-exec, so that a program the process
 * runs with exec() does not inherit the descriptor (#1132).  A descriptor
 * passed to TIFFFdOpen() is the caller's, and is left as it is.
 */
TEST(Open, DescriptorIsCloseOnExec)
{
#ifndef O_CLOEXEC
    GTEST_SKIP() << "O_CLOEXEC is not available";
#else
    TempFile tmp;
    ASSERT_TRUE(tmp.ok());
    {
        TiffPtr tif = adopt(TIFFOpen(tmp.path(), "w"));
        ASSERT_NE(tif, nullptr);
        const int flags = fcntl(TIFFFileno(tif.get()), F_GETFD);
        ASSERT_NE(flags, -1);
        EXPECT_NE(flags & FD_CLOEXEC, 0);
        writeImage(tif.get(), 0x44);
    }
    {
        TiffPtr tif = adopt(TIFFOpen(tmp.path(), "r"));
        ASSERT_NE(tif, nullptr);
        const int flags = fcntl(TIFFFileno(tif.get()), F_GETFD);
        ASSERT_NE(flags, -1);
        EXPECT_NE(flags & FD_CLOEXEC, 0);
    }

    const int fd = open(tmp.path(), O_RDONLY);
    ASSERT_GE(fd, 0);
    TIFF *tif = TIFFFdOpen(fd, tmp.path(), "r");
    if (tif == nullptr)
    {
        close(fd);
    }
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(fcntl(fd, F_GETFD) & FD_CLOEXEC, 0);
    TIFFClose(tif);
#endif
}

TEST(FdOpenExt, ErrorHandlerReceivesHeaderFailure)
{
    TempFile tmp;
    ASSERT_TRUE(tmp.ok());
    tmp.setContents({'I', 'I', 42});
    const int fd = tmp.releaseFd();
    ASSERT_GE(fd, 0);

    ErrorCapture cap;
    TIFF *tif = TIFFFdOpenExt(fd, tmp.path(), "r", cap.options());
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    /* Records current behaviour: on failure the descriptor is not closed
     * and remains the caller's. */
    EXPECT_NE(fcntl(fd, F_GETFD), -1);
    close(fd);
    EXPECT_TRUE(cap.errorsContain("Cannot read TIFF header"));
}

#endif /* !_WIN32 */

#if defined(_WIN32) && !defined(USE_WIN32_FILEIO)
/*
 * With the C runtime I/O backend (tif_unix.c on Windows), TIFFOpen() and
 * TIFFOpenW() open the file with O_NOINHERIT, so that child processes do
 * not inherit its handle (#1132).  MinGW has no O_CLOEXEC, so TIFFOpen()
 * used to get neither flag.
 */
TEST(Open, DescriptorIsNotInherited)
{
    wchar_t dir[MAX_PATH];
    wchar_t wpath[MAX_PATH];
    ASSERT_NE(GetTempPathW(MAX_PATH, dir), 0u);
    ASSERT_NE(GetTempFileNameW(dir, L"tif", 0, wpath), 0u);
    char path[4 * MAX_PATH];
    ASSERT_GT(WideCharToMultiByte(CP_ACP, 0, wpath, -1, path,
                                  static_cast<int>(sizeof path), nullptr,
                                  nullptr),
              0);
    auto inheritable = [](TIFF *tif)
    {
        const HANDLE h =
            reinterpret_cast<HANDLE>(_get_osfhandle(TIFFFileno(tif)));
        DWORD flags = 0;
        EXPECT_NE(h, INVALID_HANDLE_VALUE);
        EXPECT_NE(GetHandleInformation(h, &flags), 0);
        return (flags & HANDLE_FLAG_INHERIT) != 0;
    };
    {
        TiffPtr tif = adopt(TIFFOpenW(wpath, "w"));
        ASSERT_NE(tif, nullptr);
        EXPECT_FALSE(inheritable(tif.get()));
        writeImage(tif.get(), 0x55);
    }
    {
        TiffPtr tif = adopt(TIFFOpen(path, "r"));
        ASSERT_NE(tif, nullptr);
        EXPECT_FALSE(inheritable(tif.get()));
        EXPECT_EQ(readRow(tif.get()), std::vector<uint8_t>(kWidth, 0x55));
    }
    DeleteFileW(wpath);
}
#endif

} // namespace

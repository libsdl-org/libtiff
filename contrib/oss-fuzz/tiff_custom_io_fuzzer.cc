/* Copyright (c) 2026 The libtiff contributors
 *
 * Permission to use, copy, modify, distribute, and sell this software
 * and its documentation for any purpose is hereby granted without fee,
 * provided that (i) the above copyright notices and this permission
 * notice appear in all copies of the software and its documentation,
 * and (ii) the names of the copyright holders may not be used in an
 * advertising or publicity relating to this software without specific
 * prior written permission.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION ANY
 * WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 */

/* Fuzz harness for libtiff custom I/O (TIFFClientOpen) paths.
 *
 * The other harnesses open a plain memory buffer.  This one drives
 * TIFFClientOpen() directly with procs that misbehave:
 *   - a TIFFReadWriteProc that returns short reads or -1 at a
 *     fuzz-controlled rate
 *   - a TIFFSeekProc that can return out-of-range positions
 *   - TIFFOpenOptionsAlloc()/TIFFOpenOptionsFree() with allocation
 *     limits set (the libtiff 4.5 options API, otherwise barely fuzzed)
 *
 * Two opens are made per input so that error injection does not prevent
 * valid files from also being parsed normally:
 *   - open 1: clean reads, full directory/strip walk
 *   - open 2: error injection controlled by the LAST input byte
 * Both opens go through TIFFOpenOptions with allocation caps set.
 */

#include <algorithm>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

#include <tiffio.h>

#include "tiff_handle.h"

static constexpr uint64_t kMaxAlloc = 64ULL * 1024 * 1024;
static constexpr tmsize_t kMaxBuffer = 4 * 1024 * 1024;

static void DummyHandler(const char *, const char *, va_list) {}

/* RAII helper for TIFFOpenOptions: TIFFOpenOptionsFree() runs on every
 * exit path, including early returns. */
struct OpenOptionsCloser
{
    void operator()(TIFFOpenOptions *options) const noexcept
    {
        if (options != nullptr)
        {
            TIFFOpenOptionsFree(options);
        }
    }
};

using OpenOptionsHandle = std::unique_ptr<TIFFOpenOptions, OpenOptionsCloser>;

struct FuzzIO
{
    const uint8_t *data;
    size_t size;
    size_t pos;
    /* Error injection: rate 0 = no errors, rate 255 = every read fails */
    uint8_t error_rate;
    uint32_t read_count;
};

static tmsize_t fuzz_read(thandle_t h, void *buf, tmsize_t n)
{
    auto *io = reinterpret_cast<FuzzIO *>(h);
    io->read_count++;

    if (io->error_rate > 0 && (io->read_count % (256 - io->error_rate)) == 0)
    {
        return static_cast<tmsize_t>(-1);
    }

    if (io->pos >= io->size)
    {
        return 0;
    }
    tmsize_t avail = static_cast<tmsize_t>(io->size - io->pos);
    if (n > avail)
    {
        n = avail;
    }
    std::copy_n(io->data + io->pos, static_cast<size_t>(n),
                static_cast<uint8_t *>(buf));
    io->pos += static_cast<size_t>(n);
    return n;
}

static tmsize_t fuzz_write(thandle_t, void *, tmsize_t)
{
    return static_cast<tmsize_t>(-1);
}

static toff_t fuzz_seek(thandle_t h, toff_t off, int whence)
{
    auto *io = reinterpret_cast<FuzzIO *>(h);
    int64_t newpos = 0;
    switch (whence)
    {
        case SEEK_SET:
            newpos = static_cast<int64_t>(off);
            break;
        case SEEK_CUR:
            newpos = static_cast<int64_t>(io->pos) + static_cast<int64_t>(off);
            break;
        case SEEK_END:
            newpos = static_cast<int64_t>(io->size) + static_cast<int64_t>(off);
            break;
        default:
            return static_cast<toff_t>(-1);
    }
    /* A negative result is not a valid file position and is reported as an
     * error instead of being wrapped around to a huge unsigned value. */
    if (newpos < 0)
    {
        return static_cast<toff_t>(-1);
    }
    io->pos = static_cast<size_t>(newpos);
    return static_cast<toff_t>(newpos);
}

static int fuzz_close(thandle_t) { return 0; }

static toff_t fuzz_size(thandle_t h)
{
    return static_cast<toff_t>(reinterpret_cast<FuzzIO *>(h)->size);
}

static int fuzz_map(thandle_t, void **, toff_t *) { return 0; }

static void fuzz_unmap(thandle_t, void *, toff_t) {}

/* Open through TIFFClientOpenExt and walk every directory, reading one
 * strip or tile per directory to mix codec and I/O error paths. */
static void WalkImage(FuzzIO *io, TIFFOpenOptions *opts)
{
    tiff_fuzz::TiffHandle tif(TIFFClientOpenExt(
        "fuzz", "r", reinterpret_cast<thandle_t>(io), fuzz_read, fuzz_write,
        fuzz_seek, fuzz_close, fuzz_size, fuzz_map, fuzz_unmap, opts));
    if (!tif)
    {
        return;
    }

    tdir_t ndirs = TIFFNumberOfDirectories(tif.get());
    if (ndirs > 64)
    {
        ndirs = 64;
    }
    for (tdir_t d = 0; d < ndirs; ++d)
    {
        if (!TIFFSetDirectory(tif.get(), d))
        {
            break;
        }
        tmsize_t sz = TIFFIsTiled(tif.get()) ? TIFFTileSize(tif.get())
                                             : TIFFStripSize(tif.get());
        if (sz > 0 && sz <= kMaxBuffer)
        {
            const auto buf =
                std::make_unique<uint8_t[]>(static_cast<size_t>(sz));
            if (TIFFIsTiled(tif.get()))
            {
                TIFFReadEncodedTile(tif.get(), 0, buf.get(), sz);
            }
            else
            {
                TIFFReadEncodedStrip(tif.get(), 0, buf.get(), sz);
            }
        }
    }
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    TIFFSetErrorHandler(DummyHandler);
    TIFFSetWarningHandler(DummyHandler);

    if (size < 2)
    {
        return 0;
    }

    /* The control byte comes from the end of the input; the TIFF payload
     * is everything before it, so ordinary .tiff files stay parseable. */
    const uint8_t error_rate = data[size - 1];
    FuzzIO clean = {data, size - 1, 0, 0, 0};
    FuzzIO flaky = {data, size - 1, 0, error_rate, 0};

    /* Both opens set libtiff-side allocation limits, so that adversarial
     * size fields cannot make the library itself allocate without bound. */
    OpenOptionsHandle opts(TIFFOpenOptionsAlloc());
    if (!opts)
    {
        return 0;
    }
    TIFFOpenOptionsSetMaxSingleMemAlloc(opts.get(), kMaxAlloc);
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(opts.get(), kMaxAlloc);

    /* Open 1: no error injection. */
    WalkImage(&clean, opts.get());

    /* Open 2: fuzz-controlled error injection. */
    tiff_fuzz::TiffHandle tif(TIFFClientOpenExt(
        "fuzz", "r", reinterpret_cast<thandle_t>(&flaky), fuzz_read, fuzz_write,
        fuzz_seek, fuzz_close, fuzz_size, fuzz_map, fuzz_unmap, opts.get()));
    if (tif)
    {
        TIFFNumberOfDirectories(tif.get());
    }

    return 0;
}

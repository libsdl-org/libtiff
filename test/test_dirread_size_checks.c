/*
 * Exercise the defensive size checks in the directory data readers.
 * Present callers already pass positive sizes, so these checks cannot be
 * reached by a malformed file through the public API. Include the module
 * to call its static helpers, linking this object before the static library
 * so that the library's copy of tif_dirread.c is not pulled in as well.
 *
 * These checks do not fix issue #918, whose negative memcpy size was
 * produced inside the client's read callback after a seek beyond EOF.
 */

#include "tif_dirread.c"

#include <stdio.h>

typedef struct
{
    uint8_t bytes[8];
    toff_t position;
    unsigned int reads;
    unsigned int seeks;
    unsigned int invalid_reads;
} TestFile;

static int failures;

static void check(int condition, const char *message)
{
    if (!condition)
    {
        fprintf(stderr, "%s\n", message);
        failures++;
    }
}

static tmsize_t read_bytes(thandle_t handle, void *buffer, tmsize_t count)
{
    TestFile *file = (TestFile *)handle;
    file->reads++;
    if (count <= 0)
    {
        file->invalid_reads++;
        return 0;
    }
    if (file->position >= sizeof(file->bytes))
        return 0;
    if ((uint64_t)count > sizeof(file->bytes) - file->position)
        count = (tmsize_t)(sizeof(file->bytes) - file->position);
    memcpy(buffer, file->bytes + (size_t)file->position, (size_t)count);
    file->position += (toff_t)count;
    return count;
}

static toff_t seek_bytes(thandle_t handle, toff_t offset, int whence)
{
    TestFile *file = (TestFile *)handle;
    file->seeks++;
    if (whence != SEEK_SET)
        return (toff_t)-1;
    file->position = offset;
    return offset;
}

static void init(TIFF *tif, TestFile *file, int mapped)
{
    unsigned int i;
    memset(tif, 0, sizeof(*tif));
    memset(file, 0, sizeof(*file));
    for (i = 0; i < sizeof(file->bytes); i++)
        file->bytes[i] = (uint8_t)(i + 1);
    tif->tif_clientdata = (thandle_t)file;
    tif->tif_readproc = read_bytes;
    tif->tif_seekproc = seek_bytes;
    tif->tif_max_cumulated_mem_alloc = 1024;
    if (mapped)
    {
        tif->tif_flags = TIFF_MAPPED;
        tif->tif_base = file->bytes;
        tif->tif_size = sizeof(file->bytes);
    }
}

static void test_invalid_size(tmsize_t size)
{
    int mapped;
    int existing;
    for (mapped = 0; mapped <= 1; mapped++)
    {
        TIFF tif;
        TestFile file;
        uint8_t output[8];
        uint8_t expected[8];
        init(&tif, &file, mapped);
        memset(output, 0xA5, sizeof(output));
        memcpy(expected, output, sizeof(output));
        check(TIFFReadDirEntryData(&tif, 2, size, output) ==
                  TIFFReadDirEntryErrSizesan,
              "Data: invalid size did not return ErrSizesan");
        check(memcmp(output, expected, sizeof(output)) == 0,
              "Data: invalid size changed the destination");
        check(file.reads == 0 && file.seeks == 0 && file.position == 0,
              "Data: invalid size performed I/O");
    }

    for (existing = 0; existing <= 1; existing++)
    {
        TIFF tif;
        TestFile file;
        void *output = NULL;
        void *original;
        tmsize_t allocated;
        const uint8_t expected[4] = {0xA5, 0xA5, 0xA5, 0xA5};
        init(&tif, &file, 0);
        if (existing)
        {
            output = _TIFFmallocExt(&tif, sizeof(expected));
            if (output == NULL)
            {
                check(0, "Cannot allocate test destination");
                return;
            }
            memcpy(output, expected, sizeof(expected));
        }
        original = output;
        allocated = tif.tif_cur_cumulated_mem_alloc;
        check(TIFFReadDirEntryDataAndRealloc(&tif, 2, size, &output) ==
                  TIFFReadDirEntryErrSizesan,
              "DataAndRealloc: invalid size did not return ErrSizesan");
        check(output == original &&
                  tif.tif_cur_cumulated_mem_alloc == allocated,
              "DataAndRealloc: invalid size changed the allocation");
        if (existing && output != NULL)
            check(memcmp(output, expected, sizeof(expected)) == 0,
                  "DataAndRealloc: invalid size changed the destination");
        check(file.reads == 0 && file.seeks == 0 && file.position == 0,
              "DataAndRealloc: invalid size performed I/O");
        _TIFFfreeExt(&tif, output);
    }
}

static void test_positive_size(tmsize_t size)
{
    int mapped;
    for (mapped = 0; mapped <= 1; mapped++)
    {
        TIFF tif;
        TestFile file;
        uint8_t output[8] = {0};
        init(&tif, &file, mapped);
        check(TIFFReadDirEntryData(&tif, 0, size, output) ==
                  TIFFReadDirEntryErrOk,
              "Data: positive size failed");
        check(memcmp(output, file.bytes, (size_t)size) == 0,
              "Data: positive size copied incorrect bytes");
        check(file.reads == (mapped ? 0U : 1U) &&
                  file.seeks == (mapped ? 0U : 1U) && file.invalid_reads == 0,
              "Data: unexpected I/O for positive size");
    }
    {
        TIFF tif;
        TestFile file;
        void *output = NULL;
        init(&tif, &file, 0);
        check(TIFFReadDirEntryDataAndRealloc(&tif, 0, size, &output) ==
                  TIFFReadDirEntryErrOk,
              "DataAndRealloc: positive size failed");
        check(output != NULL && memcmp(output, file.bytes, (size_t)size) == 0,
              "DataAndRealloc: positive size copied incorrect bytes");
        check(file.reads == 1 && file.seeks == 1 && file.invalid_reads == 0,
              "DataAndRealloc: unexpected I/O for positive size");
        _TIFFfreeExt(&tif, output);
        check(tif.tif_cur_cumulated_mem_alloc == 0,
              "DataAndRealloc: leaked allocation");
    }
}

int main(void)
{
    test_invalid_size(0);
    test_invalid_size(-1);
    test_invalid_size(-TIFF_TMSIZE_T_MAX - 1);
    test_positive_size(1);
    test_positive_size(8);
    return failures == 0 ? 0 : 1;
}

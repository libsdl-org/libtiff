/*
 * Compile-time pins of the exported libtiff API signatures.
 *
 * Every symbol exported through libtiff/libtiff.map is bound here to a
 * function pointer of its exact declared type:
 *
 *     static constexpr <return> (*p_<Name>)(<parameters>) = &<Name>;
 *
 * C++ does not convert between function pointer types implicitly, so any
 * change to a return or parameter type of an exported function breaks the
 * build of this test.  Such a change alters the ABI and must be deliberate;
 * when it is, update the pin here alongside it.
 *
 * check_api_pins.sh (registered as unit_api_pin_completeness) checks that
 * every symbol in libtiff.map has a pin in this file, so a newly exported
 * function cannot be added without one.
 *
 * This test links the regular libtiff library, so it also checks that each
 * pinned symbol is actually exported.
 */

#include <cstddef>
#include <cstring>
#include <string>

#include <gtest/gtest.h>

#include "tiffio.h"
#include "tiffvers.h"

namespace
{

/* ===================================================================
 * Public API (declared in tiffio.h)
 * =================================================================== */

// Platform file opening and memory (tif_unix.c / tif_win32.c)
static constexpr void (*p__TIFFfree)(void *) = &_TIFFfree;
static constexpr void *(*p__TIFFmalloc)(tmsize_t) = &_TIFFmalloc;
static constexpr int (*p__TIFFmemcmp)(const void *, const void *,
                                      tmsize_t) = &_TIFFmemcmp;
static constexpr void (*p__TIFFmemcpy)(void *, const void *,
                                       tmsize_t) = &_TIFFmemcpy;
static constexpr void (*p__TIFFmemset)(void *, int, tmsize_t) = &_TIFFmemset;
static constexpr void *(*p__TIFFrealloc)(void *, tmsize_t) = &_TIFFrealloc;
static constexpr TIFF *(*p_TIFFFdOpen)(int, const char *,
                                       const char *) = &TIFFFdOpen;
static constexpr TIFF *(*p_TIFFFdOpenExt)(int, const char *, const char *,
                                          TIFFOpenOptions *) = &TIFFFdOpenExt;
static constexpr TIFF *(*p_TIFFOpen)(const char *, const char *) = &TIFFOpen;
static constexpr TIFF *(*p_TIFFOpenExt)(const char *, const char *,
                                        TIFFOpenOptions *) = &TIFFOpenExt;
#ifdef _WIN32
static constexpr TIFF *(*p_TIFFOpenW)(const wchar_t *,
                                      const char *) = &TIFFOpenW;
static constexpr TIFF *(*p_TIFFOpenWExt)(const wchar_t *, const char *,
                                         TIFFOpenOptions *) = &TIFFOpenWExt;
#endif

// File opening, open options and TIFF handle accessors (tif_open.c)
static constexpr thandle_t (*p_TIFFClientdata)(TIFF *) = &TIFFClientdata;
static constexpr TIFF *(*p_TIFFClientOpen)(const char *, const char *,
                                           thandle_t, TIFFReadWriteProc,
                                           TIFFReadWriteProc, TIFFSeekProc,
                                           TIFFCloseProc, TIFFSizeProc,
                                           TIFFMapFileProc,
                                           TIFFUnmapFileProc) = &TIFFClientOpen;
static constexpr TIFF *(*p_TIFFClientOpenExt)(
    const char *, const char *, thandle_t, TIFFReadWriteProc, TIFFReadWriteProc,
    TIFFSeekProc, TIFFCloseProc, TIFFSizeProc, TIFFMapFileProc,
    TIFFUnmapFileProc, TIFFOpenOptions *) = &TIFFClientOpenExt;
static constexpr tdir_t (*p_TIFFCurrentDirectory)(TIFF *) =
    &TIFFCurrentDirectory;
static constexpr uint32_t (*p_TIFFCurrentRow)(TIFF *) = &TIFFCurrentRow;
static constexpr uint32_t (*p_TIFFCurrentStrip)(TIFF *) = &TIFFCurrentStrip;
static constexpr uint32_t (*p_TIFFCurrentTile)(TIFF *) = &TIFFCurrentTile;
static constexpr const char *(*p_TIFFFileName)(TIFF *) = &TIFFFileName;
static constexpr int (*p_TIFFFileno)(TIFF *) = &TIFFFileno;
static constexpr TIFFCloseProc (*p_TIFFGetCloseProc)(TIFF *) =
    &TIFFGetCloseProc;
static constexpr TIFFMapFileProc (*p_TIFFGetMapFileProc)(TIFF *) =
    &TIFFGetMapFileProc;
static constexpr int (*p_TIFFGetMode)(TIFF *) = &TIFFGetMode;
static constexpr TIFFReadWriteProc (*p_TIFFGetReadProc)(TIFF *) =
    &TIFFGetReadProc;
static constexpr TIFFSeekProc (*p_TIFFGetSeekProc)(TIFF *) = &TIFFGetSeekProc;
static constexpr TIFFSizeProc (*p_TIFFGetSizeProc)(TIFF *) = &TIFFGetSizeProc;
static constexpr TIFFUnmapFileProc (*p_TIFFGetUnmapFileProc)(TIFF *) =
    &TIFFGetUnmapFileProc;
static constexpr TIFFReadWriteProc (*p_TIFFGetWriteProc)(TIFF *) =
    &TIFFGetWriteProc;
static constexpr int (*p_TIFFIsBigEndian)(TIFF *) = &TIFFIsBigEndian;
static constexpr int (*p_TIFFIsBigTIFF)(TIFF *) = &TIFFIsBigTIFF;
static constexpr int (*p_TIFFIsByteSwapped)(TIFF *) = &TIFFIsByteSwapped;
static constexpr int (*p_TIFFIsMSB2LSB)(TIFF *) = &TIFFIsMSB2LSB;
static constexpr int (*p_TIFFIsTiled)(TIFF *) = &TIFFIsTiled;
static constexpr int (*p_TIFFIsUpSampled)(TIFF *) = &TIFFIsUpSampled;
static constexpr TIFFOpenOptions *(*p_TIFFOpenOptionsAlloc)(void) =
    &TIFFOpenOptionsAlloc;
static constexpr void (*p_TIFFOpenOptionsFree)(TIFFOpenOptions *) =
    &TIFFOpenOptionsFree;
static constexpr void (*p_TIFFOpenOptionsSetErrorHandlerExtR)(
    TIFFOpenOptions *, TIFFErrorHandlerExtR,
    void *) = &TIFFOpenOptionsSetErrorHandlerExtR;
static constexpr void (*p_TIFFOpenOptionsSetMaxCumulatedMemAlloc)(
    TIFFOpenOptions *, tmsize_t) = &TIFFOpenOptionsSetMaxCumulatedMemAlloc;
static constexpr void (*p_TIFFOpenOptionsSetMaxSingleMemAlloc)(
    TIFFOpenOptions *, tmsize_t) = &TIFFOpenOptionsSetMaxSingleMemAlloc;
static constexpr void (*p_TIFFOpenOptionsSetWarnAboutUnknownTags)(
    TIFFOpenOptions *, int) = &TIFFOpenOptionsSetWarnAboutUnknownTags;
static constexpr void (*p_TIFFOpenOptionsSetWarningHandlerExtR)(
    TIFFOpenOptions *, TIFFErrorHandlerExtR,
    void *) = &TIFFOpenOptionsSetWarningHandlerExtR;
static constexpr thandle_t (*p_TIFFSetClientdata)(TIFF *, thandle_t) =
    &TIFFSetClientdata;
static constexpr const char *(*p_TIFFSetFileName)(TIFF *, const char *) =
    &TIFFSetFileName;
static constexpr int (*p_TIFFSetFileno)(TIFF *, int) = &TIFFSetFileno;
static constexpr int (*p_TIFFSetMode)(TIFF *, int) = &TIFFSetMode;

// Closing (tif_close.c)
static constexpr void (*p_TIFFCleanup)(TIFF *) = &TIFFCleanup;
static constexpr void (*p_TIFFClose)(TIFF *) = &TIFFClose;

// Directory and tag value access (tif_dir.c)
static constexpr int (*p_TIFFCreateCustomDirectory)(
    TIFF *, const TIFFFieldArray *) = &TIFFCreateCustomDirectory;
static constexpr int (*p_TIFFCreateDirectory)(TIFF *) = &TIFFCreateDirectory;
static constexpr int (*p_TIFFCreateEXIFDirectory)(TIFF *) =
    &TIFFCreateEXIFDirectory;
static constexpr int (*p_TIFFCreateGPSDirectory)(TIFF *) =
    &TIFFCreateGPSDirectory;
static constexpr uint64_t (*p_TIFFCurrentDirOffset)(TIFF *) =
    &TIFFCurrentDirOffset;
static constexpr void (*p_TIFFFreeDirectory)(TIFF *) = &TIFFFreeDirectory;
static constexpr int (*p_TIFFGetField)(TIFF *, uint32_t, ...) = &TIFFGetField;
static constexpr int (*p_TIFFLastDirectory)(TIFF *) = &TIFFLastDirectory;
static constexpr tdir_t (*p_TIFFNumberOfDirectories)(TIFF *) =
    &TIFFNumberOfDirectories;
static constexpr int (*p_TIFFSetDirectory)(TIFF *, tdir_t) = &TIFFSetDirectory;
static constexpr int (*p_TIFFSetField)(TIFF *, uint32_t, ...) = &TIFFSetField;
static constexpr int (*p_TIFFSetSubDirectory)(TIFF *,
                                              uint64_t) = &TIFFSetSubDirectory;
static constexpr TIFFExtendProc (*p_TIFFSetTagExtender)(TIFFExtendProc) =
    &TIFFSetTagExtender;
static constexpr int (*p_TIFFUnlinkDirectory)(TIFF *,
                                              tdir_t) = &TIFFUnlinkDirectory;
static constexpr int (*p_TIFFUnsetField)(TIFF *, uint32_t) = &TIFFUnsetField;
static constexpr int (*p_TIFFVGetField)(TIFF *, uint32_t,
                                        va_list) = &TIFFVGetField;
static constexpr int (*p_TIFFVSetField)(TIFF *, uint32_t,
                                        va_list) = &TIFFVSetField;

// Field information (tif_dirinfo.c)
static constexpr int (*p_TIFFDataWidth)(TIFFDataType) = &TIFFDataWidth;
static constexpr TIFFDataType (*p_TIFFFieldDataType)(const TIFFField *) =
    &TIFFFieldDataType;
static constexpr int (*p_TIFFFieldIsAnonymous)(const TIFFField *) =
    &TIFFFieldIsAnonymous;
static constexpr const char *(*p_TIFFFieldName)(const TIFFField *) =
    &TIFFFieldName;
static constexpr int (*p_TIFFFieldPassCount)(const TIFFField *) =
    &TIFFFieldPassCount;
static constexpr int (*p_TIFFFieldReadCount)(const TIFFField *) =
    &TIFFFieldReadCount;
static constexpr int (*p_TIFFFieldSetGetCountSize)(const TIFFField *) =
    &TIFFFieldSetGetCountSize;
static constexpr int (*p_TIFFFieldSetGetSize)(const TIFFField *) =
    &TIFFFieldSetGetSize;
static constexpr uint32_t (*p_TIFFFieldTag)(const TIFFField *) = &TIFFFieldTag;
static constexpr const TIFFField *(*p_TIFFFieldWithName)(TIFF *, const char *) =
    &TIFFFieldWithName;
static constexpr const TIFFField *(*p_TIFFFieldWithTag)(TIFF *, uint32_t) =
    &TIFFFieldWithTag;
static constexpr int (*p_TIFFFieldWriteCount)(const TIFFField *) =
    &TIFFFieldWriteCount;
static constexpr const TIFFField *(*p_TIFFFindField)(
    TIFF *, uint32_t, TIFFDataType) = &TIFFFindField;
static constexpr int (*p_TIFFMergeFieldInfo)(TIFF *, const TIFFFieldInfo *,
                                             uint32_t) = &TIFFMergeFieldInfo;

// Directory reading (tif_dirread.c)
static constexpr uint64_t (*p_TIFFGetStrileByteCount)(TIFF *, uint32_t) =
    &TIFFGetStrileByteCount;
static constexpr uint64_t (*p_TIFFGetStrileByteCountWithErr)(
    TIFF *, uint32_t, int *) = &TIFFGetStrileByteCountWithErr;
static constexpr uint64_t (*p_TIFFGetStrileOffset)(TIFF *, uint32_t) =
    &TIFFGetStrileOffset;
static constexpr uint64_t (*p_TIFFGetStrileOffsetWithErr)(
    TIFF *, uint32_t, int *) = &TIFFGetStrileOffsetWithErr;
static constexpr int (*p_TIFFReadCustomDirectory)(
    TIFF *, toff_t, const TIFFFieldArray *) = &TIFFReadCustomDirectory;
static constexpr int (*p_TIFFReadDirectory)(TIFF *) = &TIFFReadDirectory;
static constexpr int (*p_TIFFReadEXIFDirectory)(TIFF *, toff_t) =
    &TIFFReadEXIFDirectory;
static constexpr int (*p_TIFFReadGPSDirectory)(TIFF *,
                                               toff_t) = &TIFFReadGPSDirectory;

// Directory writing (tif_dirwrite.c)
static constexpr int (*p_TIFFCheckpointDirectory)(TIFF *) =
    &TIFFCheckpointDirectory;
static constexpr int (*p_TIFFDeferStrileArrayWriting)(TIFF *) =
    &TIFFDeferStrileArrayWriting;
static constexpr int (*p_TIFFRewriteDirectory)(TIFF *) = &TIFFRewriteDirectory;
static constexpr int (*p_TIFFWriteCustomDirectory)(TIFF *, uint64_t *) =
    &TIFFWriteCustomDirectory;
static constexpr int (*p_TIFFWriteDirectory)(TIFF *) = &TIFFWriteDirectory;

// Auxiliary helpers and defaulted tag values (tif_aux.c)
static constexpr int (*p_TIFFGetFieldDefaulted)(TIFF *, uint32_t,
                                                ...) = &TIFFGetFieldDefaulted;
static constexpr int (*p_TIFFVGetFieldDefaulted)(TIFF *, uint32_t, va_list) =
    &TIFFVGetFieldDefaulted;

// Strip and tile reading (tif_read.c)
static constexpr int (*p_TIFFReadBufferSetup)(TIFF *, void *,
                                              tmsize_t) = &TIFFReadBufferSetup;
static constexpr tmsize_t (*p_TIFFReadEncodedStrip)(
    TIFF *, uint32_t, void *, tmsize_t) = &TIFFReadEncodedStrip;
static constexpr tmsize_t (*p_TIFFReadEncodedTile)(
    TIFF *, uint32_t, void *, tmsize_t) = &TIFFReadEncodedTile;
static constexpr int (*p_TIFFReadFromUserBuffer)(TIFF *, uint32_t, void *,
                                                 tmsize_t, void *, tmsize_t) =
    &TIFFReadFromUserBuffer;
static constexpr tmsize_t (*p_TIFFReadRawStrip)(TIFF *, uint32_t, void *,
                                                tmsize_t) = &TIFFReadRawStrip;
static constexpr tmsize_t (*p_TIFFReadRawTile)(TIFF *, uint32_t, void *,
                                               tmsize_t) = &TIFFReadRawTile;
static constexpr int (*p_TIFFReadScanline)(TIFF *, void *, uint32_t,
                                           uint16_t) = &TIFFReadScanline;
static constexpr tmsize_t (*p_TIFFReadTile)(TIFF *, void *, uint32_t, uint32_t,
                                            uint32_t, uint16_t) = &TIFFReadTile;

// Strip and tile writing (tif_write.c)
static constexpr int (*p_TIFFSetupStrips)(TIFF *) = &TIFFSetupStrips;
static constexpr void (*p_TIFFSetWriteOffset)(TIFF *,
                                              toff_t) = &TIFFSetWriteOffset;
static constexpr int (*p_TIFFWriteBufferSetup)(TIFF *, void *, tmsize_t) =
    &TIFFWriteBufferSetup;
static constexpr int (*p_TIFFWriteCheck)(TIFF *, int,
                                         const char *) = &TIFFWriteCheck;
static constexpr tmsize_t (*p_TIFFWriteEncodedStrip)(
    TIFF *, uint32_t, void *, tmsize_t) = &TIFFWriteEncodedStrip;
static constexpr tmsize_t (*p_TIFFWriteEncodedTile)(
    TIFF *, uint32_t, void *, tmsize_t) = &TIFFWriteEncodedTile;
static constexpr tmsize_t (*p_TIFFWriteRawStrip)(TIFF *, uint32_t, void *,
                                                 tmsize_t) = &TIFFWriteRawStrip;
static constexpr tmsize_t (*p_TIFFWriteRawTile)(TIFF *, uint32_t, void *,
                                                tmsize_t) = &TIFFWriteRawTile;
static constexpr int (*p_TIFFWriteScanline)(TIFF *, void *, uint32_t,
                                            uint16_t) = &TIFFWriteScanline;
static constexpr tmsize_t (*p_TIFFWriteTile)(TIFF *, void *, uint32_t, uint32_t,
                                             uint32_t,
                                             uint16_t) = &TIFFWriteTile;

// Strip sizes and layout (tif_strip.c)
static constexpr uint32_t (*p_TIFFComputeStrip)(TIFF *, uint32_t,
                                                uint16_t) = &TIFFComputeStrip;
static constexpr uint32_t (*p_TIFFDefaultStripSize)(TIFF *, uint32_t) =
    &TIFFDefaultStripSize;
static constexpr uint32_t (*p_TIFFNumberOfStrips)(TIFF *) = &TIFFNumberOfStrips;
static constexpr tmsize_t (*p_TIFFRasterScanlineSize)(TIFF *) =
    &TIFFRasterScanlineSize;
static constexpr uint64_t (*p_TIFFRasterScanlineSize64)(TIFF *) =
    &TIFFRasterScanlineSize64;
static constexpr tmsize_t (*p_TIFFRawStripSize)(TIFF *,
                                                uint32_t) = &TIFFRawStripSize;
static constexpr uint64_t (*p_TIFFRawStripSize64)(TIFF *, uint32_t) =
    &TIFFRawStripSize64;
static constexpr tmsize_t (*p_TIFFScanlineSize)(TIFF *) = &TIFFScanlineSize;
static constexpr uint64_t (*p_TIFFScanlineSize64)(TIFF *) = &TIFFScanlineSize64;
static constexpr tmsize_t (*p_TIFFStripSize)(TIFF *) = &TIFFStripSize;
static constexpr uint64_t (*p_TIFFStripSize64)(TIFF *) = &TIFFStripSize64;
static constexpr tmsize_t (*p_TIFFVStripSize)(TIFF *,
                                              uint32_t) = &TIFFVStripSize;
static constexpr uint64_t (*p_TIFFVStripSize64)(TIFF *,
                                                uint32_t) = &TIFFVStripSize64;

// Tile sizes and layout (tif_tile.c)
static constexpr int (*p_TIFFCheckTile)(TIFF *, uint32_t, uint32_t, uint32_t,
                                        uint16_t) = &TIFFCheckTile;
static constexpr uint32_t (*p_TIFFComputeTile)(TIFF *, uint32_t, uint32_t,
                                               uint32_t,
                                               uint16_t) = &TIFFComputeTile;
static constexpr void (*p_TIFFDefaultTileSize)(TIFF *, uint32_t *, uint32_t *) =
    &TIFFDefaultTileSize;
static constexpr uint32_t (*p_TIFFNumberOfTiles)(TIFF *) = &TIFFNumberOfTiles;
static constexpr tmsize_t (*p_TIFFTileRowSize)(TIFF *) = &TIFFTileRowSize;
static constexpr uint64_t (*p_TIFFTileRowSize64)(TIFF *) = &TIFFTileRowSize64;
static constexpr tmsize_t (*p_TIFFTileSize)(TIFF *) = &TIFFTileSize;
static constexpr uint64_t (*p_TIFFTileSize64)(TIFF *) = &TIFFTileSize64;
static constexpr tmsize_t (*p_TIFFVTileSize)(TIFF *, uint32_t) = &TIFFVTileSize;
static constexpr uint64_t (*p_TIFFVTileSize64)(TIFF *,
                                               uint32_t) = &TIFFVTileSize64;

// Flushing (tif_flush.c)
static constexpr int (*p_TIFFFlush)(TIFF *) = &TIFFFlush;
static constexpr int (*p_TIFFFlushData)(TIFF *) = &TIFFFlushData;
static constexpr int (*p_TIFFForceStrileArrayWriting)(TIFF *) =
    &TIFFForceStrileArrayWriting;

// Byte swapping and bit reversal (tif_swab.c)
static constexpr const unsigned char *(*p_TIFFGetBitRevTable)(int) =
    &TIFFGetBitRevTable;
static constexpr void (*p_TIFFReverseBits)(uint8_t *,
                                           tmsize_t) = &TIFFReverseBits;
static constexpr void (*p_TIFFSwabArrayOfDouble)(double *, tmsize_t) =
    &TIFFSwabArrayOfDouble;
static constexpr void (*p_TIFFSwabArrayOfFloat)(float *, tmsize_t) =
    &TIFFSwabArrayOfFloat;
static constexpr void (*p_TIFFSwabArrayOfLong)(uint32_t *,
                                               tmsize_t) = &TIFFSwabArrayOfLong;
static constexpr void (*p_TIFFSwabArrayOfLong8)(uint64_t *, tmsize_t) =
    &TIFFSwabArrayOfLong8;
static constexpr void (*p_TIFFSwabArrayOfShort)(uint16_t *, tmsize_t) =
    &TIFFSwabArrayOfShort;
static constexpr void (*p_TIFFSwabArrayOfTriples)(uint8_t *, tmsize_t) =
    &TIFFSwabArrayOfTriples;
static constexpr void (*p_TIFFSwabDouble)(double *) = &TIFFSwabDouble;
static constexpr void (*p_TIFFSwabFloat)(float *) = &TIFFSwabFloat;
static constexpr void (*p_TIFFSwabLong)(uint32_t *) = &TIFFSwabLong;
static constexpr void (*p_TIFFSwabLong8)(uint64_t *) = &TIFFSwabLong8;
static constexpr void (*p_TIFFSwabShort)(uint16_t *) = &TIFFSwabShort;

// Colour conversion (tif_color.c)
static constexpr int (*p_TIFFCIELabToRGBInit)(TIFFCIELabToRGB *,
                                              const TIFFDisplay *,
                                              float *) = &TIFFCIELabToRGBInit;
static constexpr void (*p_TIFFCIELabToXYZ)(TIFFCIELabToRGB *, uint32_t, int32_t,
                                           int32_t, float *, float *,
                                           float *) = &TIFFCIELabToXYZ;
static constexpr void (*p_TIFFXYZToRGB)(TIFFCIELabToRGB *, float, float, float,
                                        uint32_t *, uint32_t *,
                                        uint32_t *) = &TIFFXYZToRGB;
static constexpr void (*p_TIFFYCbCrtoRGB)(TIFFYCbCrToRGB *, uint32_t, int32_t,
                                          int32_t, uint32_t *, uint32_t *,
                                          uint32_t *) = &TIFFYCbCrtoRGB;
static constexpr int (*p_TIFFYCbCrToRGBInit)(TIFFYCbCrToRGB *, float *,
                                             float *) = &TIFFYCbCrToRGBInit;

// RGBA image reading (tif_getimage.c)
static constexpr int (*p_TIFFReadRGBAImage)(TIFF *, uint32_t, uint32_t,
                                            uint32_t *,
                                            int) = &TIFFReadRGBAImage;
static constexpr int (*p_TIFFReadRGBAImageOriented)(TIFF *, uint32_t, uint32_t,
                                                    uint32_t *, int, int) =
    &TIFFReadRGBAImageOriented;
static constexpr int (*p_TIFFReadRGBAStrip)(TIFF *, uint32_t,
                                            uint32_t *) = &TIFFReadRGBAStrip;
static constexpr int (*p_TIFFReadRGBAStripExt)(TIFF *, uint32_t, uint32_t *,
                                               int) = &TIFFReadRGBAStripExt;
static constexpr int (*p_TIFFReadRGBATile)(TIFF *, uint32_t, uint32_t,
                                           uint32_t *) = &TIFFReadRGBATile;
static constexpr int (*p_TIFFReadRGBATileExt)(TIFF *, uint32_t, uint32_t,
                                              uint32_t *,
                                              int) = &TIFFReadRGBATileExt;
static constexpr int (*p_TIFFRGBAImageBegin)(TIFFRGBAImage *, TIFF *, int,
                                             char *) = &TIFFRGBAImageBegin;
static constexpr void (*p_TIFFRGBAImageEnd)(TIFFRGBAImage *) =
    &TIFFRGBAImageEnd;
static constexpr int (*p_TIFFRGBAImageGet)(TIFFRGBAImage *, uint32_t *,
                                           uint32_t,
                                           uint32_t) = &TIFFRGBAImageGet;
static constexpr int (*p_TIFFRGBAImageOK)(TIFF *, char *) = &TIFFRGBAImageOK;

// Codec registry (tif_compress.c)
static constexpr const TIFFCodec *(*p_TIFFFindCODEC)(uint16_t) = &TIFFFindCODEC;
static constexpr TIFFCodec *(*p_TIFFGetConfiguredCODECs)(void) =
    &TIFFGetConfiguredCODECs;
static constexpr uint64_t (*p_TIFFGetMaxCompressionRatio)(TIFF *) =
    &TIFFGetMaxCompressionRatio;
static constexpr TIFFCodec *(*p_TIFFRegisterCODEC)(
    uint16_t, const char *, TIFFInitMethod) = &TIFFRegisterCODEC;
static constexpr void (*p_TIFFUnRegisterCODEC)(TIFFCodec *) =
    &TIFFUnRegisterCODEC;

// Codec configuration (tif_codec.c)
static constexpr int (*p_TIFFIsCODECConfigured)(uint16_t) =
    &TIFFIsCODECConfigured;

// Tag extension and client info (tif_extension.c)
static constexpr TIFFTagMethods *(*p_TIFFAccessTagMethods)(TIFF *) =
    &TIFFAccessTagMethods;
static constexpr void *(*p_TIFFGetClientInfo)(TIFF *, const char *) =
    &TIFFGetClientInfo;
static constexpr int (*p_TIFFGetTagListCount)(TIFF *) = &TIFFGetTagListCount;
static constexpr uint32_t (*p_TIFFGetTagListEntry)(TIFF *,
                                                   int) = &TIFFGetTagListEntry;
static constexpr void (*p_TIFFSetClientInfo)(TIFF *, void *,
                                             const char *) = &TIFFSetClientInfo;

// Error reporting (tif_error.c)
static constexpr void (*p_TIFFError)(const char *, const char *,
                                     ...) = &TIFFError;
static constexpr void (*p_TIFFErrorExt)(thandle_t, const char *, const char *,
                                        ...) = &TIFFErrorExt;
static constexpr void (*p_TIFFErrorExtR)(TIFF *, const char *, const char *,
                                         ...) = &TIFFErrorExtR;
static constexpr TIFFErrorHandler (*p_TIFFSetErrorHandler)(TIFFErrorHandler) =
    &TIFFSetErrorHandler;
static constexpr TIFFErrorHandlerExt (*p_TIFFSetErrorHandlerExt)(
    TIFFErrorHandlerExt) = &TIFFSetErrorHandlerExt;

// Warning reporting (tif_warning.c)
static constexpr TIFFErrorHandler (*p_TIFFSetWarningHandler)(TIFFErrorHandler) =
    &TIFFSetWarningHandler;
static constexpr TIFFErrorHandlerExt (*p_TIFFSetWarningHandlerExt)(
    TIFFErrorHandlerExt) = &TIFFSetWarningHandlerExt;
static constexpr void (*p_TIFFWarning)(const char *, const char *,
                                       ...) = &TIFFWarning;
static constexpr void (*p_TIFFWarningExt)(thandle_t, const char *, const char *,
                                          ...) = &TIFFWarningExt;
static constexpr void (*p_TIFFWarningExtR)(TIFF *, const char *, const char *,
                                           ...) = &TIFFWarningExtR;

// Directory printing (tif_print.c)
static constexpr void (*p_TIFFPrintDirectory)(TIFF *, FILE *,
                                              long) = &TIFFPrintDirectory;

// Version (tif_version.c)
static constexpr const char *(*p_TIFFGetVersion)(void) = &TIFFGetVersion;

} // namespace

/* ===================================================================
 * Exported internal symbols
 *
 * These are not part of the public API, but are exported for use by the
 * libtiff tools and so form part of the ABI.  They are declared in the
 * library-private tiffiop.h (and tif_dir.h, which it includes), which is
 * included here and only here; black-box tests must not otherwise use it.
 * =================================================================== */

#include "tiffiop.h"

namespace
{

static constexpr int (*p_TIFFSetCompressionScheme)(TIFF *, int) =
    &TIFFSetCompressionScheme;
static constexpr uint64_t (*p__TIFFAdd64)(TIFF *, uint64_t, uint64_t,
                                          const char *) = &_TIFFAdd64;
static constexpr tmsize_t (*p__TIFFAddSSize)(TIFF *, tmsize_t, tmsize_t,
                                             const char *) = &_TIFFAddSSize;
static constexpr tmsize_t (*p__TIFFCastUInt64ToSSize)(
    TIFF *, uint64_t, const char *) = &_TIFFCastUInt64ToSSize;
static constexpr uint32_t (*p__TIFFCastUInt64ToUInt32)(
    TIFF *, uint64_t, const char *) = &_TIFFCastUInt64ToUInt32;
static constexpr void *(*p__TIFFCheckMalloc)(TIFF *, tmsize_t, tmsize_t,
                                             const char *) = &_TIFFCheckMalloc;
static constexpr void *(*p__TIFFCheckRealloc)(
    TIFF *, void *, tmsize_t, tmsize_t, const char *) = &_TIFFCheckRealloc;
static constexpr uint32_t (*p__TIFFClampDoubleToUInt32)(double) =
    &_TIFFClampDoubleToUInt32;
static constexpr uint64_t (*p__TIFFComputeBitOffset)(TIFF *, uint32_t, uint16_t,
                                                     uint16_t, const char *) =
    &_TIFFComputeBitOffset;
static constexpr tmsize_t (*p__TIFFComputeRowOffset)(
    TIFF *, tmsize_t, uint32_t, const char *) = &_TIFFComputeRowOffset;
static constexpr uint64_t (*p__TIFFComputeRowSize64)(TIFF *, uint32_t, uint16_t,
                                                     uint16_t, const char *) =
    &_TIFFComputeRowSize64;
static constexpr const TIFFFieldArray *(*p__TIFFGetExifFields)(void) =
    &_TIFFGetExifFields;
static constexpr const TIFFFieldArray *(*p__TIFFGetGpsFields)(void) =
    &_TIFFGetGpsFields;
static constexpr uint32_t (*p__TIFFMultiply32)(TIFF *, uint32_t, uint32_t,
                                               const char *) = &_TIFFMultiply32;
static constexpr uint64_t (*p__TIFFMultiply64)(TIFF *, uint64_t, uint64_t,
                                               const char *) = &_TIFFMultiply64;
static constexpr tmsize_t (*p__TIFFMultiplySSize)(
    TIFF *, tmsize_t, tmsize_t, const char *) = &_TIFFMultiplySSize;
static constexpr int (*p__TIFFRewriteField)(TIFF *, uint16_t, TIFFDataType,
                                            tmsize_t,
                                            void *) = &_TIFFRewriteField;

/* Pins are erased to plain addresses so that they can be listed together.
 * Converting a function pointer to an object pointer is conditionally
 * supported in C++, and supported by all the compilers libtiff targets; a
 * cast to another function pointer type would instead trigger
 * -Wcast-function-type(-strict) warnings. */
struct PinEntry
{
    const char *name;
    const void *address;
};

#define PIN(name) {#name, reinterpret_cast<const void *>(p_##name)}

const PinEntry kPins[] = {
    // Public API
    PIN(_TIFFfree),
    PIN(_TIFFmalloc),
    PIN(_TIFFmemcmp),
    PIN(_TIFFmemcpy),
    PIN(_TIFFmemset),
    PIN(_TIFFrealloc),
    PIN(TIFFFdOpen),
    PIN(TIFFFdOpenExt),
    PIN(TIFFOpen),
    PIN(TIFFOpenExt),
#ifdef _WIN32
    PIN(TIFFOpenW),
    PIN(TIFFOpenWExt),
#endif
    PIN(TIFFClientdata),
    PIN(TIFFClientOpen),
    PIN(TIFFClientOpenExt),
    PIN(TIFFCurrentDirectory),
    PIN(TIFFCurrentRow),
    PIN(TIFFCurrentStrip),
    PIN(TIFFCurrentTile),
    PIN(TIFFFileName),
    PIN(TIFFFileno),
    PIN(TIFFGetCloseProc),
    PIN(TIFFGetMapFileProc),
    PIN(TIFFGetMode),
    PIN(TIFFGetReadProc),
    PIN(TIFFGetSeekProc),
    PIN(TIFFGetSizeProc),
    PIN(TIFFGetUnmapFileProc),
    PIN(TIFFGetWriteProc),
    PIN(TIFFIsBigEndian),
    PIN(TIFFIsBigTIFF),
    PIN(TIFFIsByteSwapped),
    PIN(TIFFIsMSB2LSB),
    PIN(TIFFIsTiled),
    PIN(TIFFIsUpSampled),
    PIN(TIFFOpenOptionsAlloc),
    PIN(TIFFOpenOptionsFree),
    PIN(TIFFOpenOptionsSetErrorHandlerExtR),
    PIN(TIFFOpenOptionsSetMaxCumulatedMemAlloc),
    PIN(TIFFOpenOptionsSetMaxSingleMemAlloc),
    PIN(TIFFOpenOptionsSetWarnAboutUnknownTags),
    PIN(TIFFOpenOptionsSetWarningHandlerExtR),
    PIN(TIFFSetClientdata),
    PIN(TIFFSetFileName),
    PIN(TIFFSetFileno),
    PIN(TIFFSetMode),
    PIN(TIFFCleanup),
    PIN(TIFFClose),
    PIN(TIFFCreateCustomDirectory),
    PIN(TIFFCreateDirectory),
    PIN(TIFFCreateEXIFDirectory),
    PIN(TIFFCreateGPSDirectory),
    PIN(TIFFCurrentDirOffset),
    PIN(TIFFFreeDirectory),
    PIN(TIFFGetField),
    PIN(TIFFLastDirectory),
    PIN(TIFFNumberOfDirectories),
    PIN(TIFFSetDirectory),
    PIN(TIFFSetField),
    PIN(TIFFSetSubDirectory),
    PIN(TIFFSetTagExtender),
    PIN(TIFFUnlinkDirectory),
    PIN(TIFFUnsetField),
    PIN(TIFFVGetField),
    PIN(TIFFVSetField),
    PIN(TIFFDataWidth),
    PIN(TIFFFieldDataType),
    PIN(TIFFFieldIsAnonymous),
    PIN(TIFFFieldName),
    PIN(TIFFFieldPassCount),
    PIN(TIFFFieldReadCount),
    PIN(TIFFFieldSetGetCountSize),
    PIN(TIFFFieldSetGetSize),
    PIN(TIFFFieldTag),
    PIN(TIFFFieldWithName),
    PIN(TIFFFieldWithTag),
    PIN(TIFFFieldWriteCount),
    PIN(TIFFFindField),
    PIN(TIFFMergeFieldInfo),
    PIN(TIFFGetStrileByteCount),
    PIN(TIFFGetStrileByteCountWithErr),
    PIN(TIFFGetStrileOffset),
    PIN(TIFFGetStrileOffsetWithErr),
    PIN(TIFFReadCustomDirectory),
    PIN(TIFFReadDirectory),
    PIN(TIFFReadEXIFDirectory),
    PIN(TIFFReadGPSDirectory),
    PIN(TIFFCheckpointDirectory),
    PIN(TIFFDeferStrileArrayWriting),
    PIN(TIFFRewriteDirectory),
    PIN(TIFFWriteCustomDirectory),
    PIN(TIFFWriteDirectory),
    PIN(TIFFGetFieldDefaulted),
    PIN(TIFFVGetFieldDefaulted),
    PIN(TIFFReadBufferSetup),
    PIN(TIFFReadEncodedStrip),
    PIN(TIFFReadEncodedTile),
    PIN(TIFFReadFromUserBuffer),
    PIN(TIFFReadRawStrip),
    PIN(TIFFReadRawTile),
    PIN(TIFFReadScanline),
    PIN(TIFFReadTile),
    PIN(TIFFSetupStrips),
    PIN(TIFFSetWriteOffset),
    PIN(TIFFWriteBufferSetup),
    PIN(TIFFWriteCheck),
    PIN(TIFFWriteEncodedStrip),
    PIN(TIFFWriteEncodedTile),
    PIN(TIFFWriteRawStrip),
    PIN(TIFFWriteRawTile),
    PIN(TIFFWriteScanline),
    PIN(TIFFWriteTile),
    PIN(TIFFComputeStrip),
    PIN(TIFFDefaultStripSize),
    PIN(TIFFNumberOfStrips),
    PIN(TIFFRasterScanlineSize),
    PIN(TIFFRasterScanlineSize64),
    PIN(TIFFRawStripSize),
    PIN(TIFFRawStripSize64),
    PIN(TIFFScanlineSize),
    PIN(TIFFScanlineSize64),
    PIN(TIFFStripSize),
    PIN(TIFFStripSize64),
    PIN(TIFFVStripSize),
    PIN(TIFFVStripSize64),
    PIN(TIFFCheckTile),
    PIN(TIFFComputeTile),
    PIN(TIFFDefaultTileSize),
    PIN(TIFFNumberOfTiles),
    PIN(TIFFTileRowSize),
    PIN(TIFFTileRowSize64),
    PIN(TIFFTileSize),
    PIN(TIFFTileSize64),
    PIN(TIFFVTileSize),
    PIN(TIFFVTileSize64),
    PIN(TIFFFlush),
    PIN(TIFFFlushData),
    PIN(TIFFForceStrileArrayWriting),
    PIN(TIFFGetBitRevTable),
    PIN(TIFFReverseBits),
    PIN(TIFFSwabArrayOfDouble),
    PIN(TIFFSwabArrayOfFloat),
    PIN(TIFFSwabArrayOfLong),
    PIN(TIFFSwabArrayOfLong8),
    PIN(TIFFSwabArrayOfShort),
    PIN(TIFFSwabArrayOfTriples),
    PIN(TIFFSwabDouble),
    PIN(TIFFSwabFloat),
    PIN(TIFFSwabLong),
    PIN(TIFFSwabLong8),
    PIN(TIFFSwabShort),
    PIN(TIFFCIELabToRGBInit),
    PIN(TIFFCIELabToXYZ),
    PIN(TIFFXYZToRGB),
    PIN(TIFFYCbCrtoRGB),
    PIN(TIFFYCbCrToRGBInit),
    PIN(TIFFReadRGBAImage),
    PIN(TIFFReadRGBAImageOriented),
    PIN(TIFFReadRGBAStrip),
    PIN(TIFFReadRGBAStripExt),
    PIN(TIFFReadRGBATile),
    PIN(TIFFReadRGBATileExt),
    PIN(TIFFRGBAImageBegin),
    PIN(TIFFRGBAImageEnd),
    PIN(TIFFRGBAImageGet),
    PIN(TIFFRGBAImageOK),
    PIN(TIFFFindCODEC),
    PIN(TIFFGetConfiguredCODECs),
    PIN(TIFFGetMaxCompressionRatio),
    PIN(TIFFRegisterCODEC),
    PIN(TIFFUnRegisterCODEC),
    PIN(TIFFIsCODECConfigured),
    PIN(TIFFAccessTagMethods),
    PIN(TIFFGetClientInfo),
    PIN(TIFFGetTagListCount),
    PIN(TIFFGetTagListEntry),
    PIN(TIFFSetClientInfo),
    PIN(TIFFError),
    PIN(TIFFErrorExt),
    PIN(TIFFErrorExtR),
    PIN(TIFFSetErrorHandler),
    PIN(TIFFSetErrorHandlerExt),
    PIN(TIFFSetWarningHandler),
    PIN(TIFFSetWarningHandlerExt),
    PIN(TIFFWarning),
    PIN(TIFFWarningExt),
    PIN(TIFFWarningExtR),
    PIN(TIFFPrintDirectory),
    PIN(TIFFGetVersion),

    // Exported internal symbols
    PIN(TIFFSetCompressionScheme),
    PIN(_TIFFAdd64),
    PIN(_TIFFAddSSize),
    PIN(_TIFFCastUInt64ToSSize),
    PIN(_TIFFCastUInt64ToUInt32),
    PIN(_TIFFCheckMalloc),
    PIN(_TIFFCheckRealloc),
    PIN(_TIFFClampDoubleToUInt32),
    PIN(_TIFFComputeBitOffset),
    PIN(_TIFFComputeRowOffset),
    PIN(_TIFFComputeRowSize64),
    PIN(_TIFFGetExifFields),
    PIN(_TIFFGetGpsFields),
    PIN(_TIFFMultiply32),
    PIN(_TIFFMultiply64),
    PIN(_TIFFMultiplySSize),
    PIN(_TIFFRewriteField),
};

#undef PIN

/* All of libtiff.map (206 symbols), less TIFFOpenW and TIFFOpenWExt, which
 * are only declared and exported on Windows. */
#ifdef _WIN32
constexpr std::size_t kExpectedPins = 206;
#else
constexpr std::size_t kExpectedPins = 204;
#endif

} // namespace

TEST(ApiSignatures, EveryPinnedSymbolIsResolved)
{
    EXPECT_EQ(sizeof(kPins) / sizeof(kPins[0]), kExpectedPins);
    for (const PinEntry &pin : kPins)
    {
        EXPECT_NE(pin.address, nullptr) << pin.name;
    }
}

TEST(ApiSignatures, VersionMatchesHeaders)
{
    const char *version = TIFFGetVersion();
    ASSERT_NE(version, nullptr);
    EXPECT_STREQ(version, TIFFLIB_VERSION_STR);
    const std::string major =
        "Version " + std::to_string(TIFFLIB_MAJOR_VERSION) + ".";
    EXPECT_NE(std::strstr(version, major.c_str()), nullptr) << version;
}

/*
 * RawTiff hand-assembles TIFF files byte by byte.
 *
 * The library's writer refuses to produce structurally invalid files, so
 * robustness tests construct their input directly: valid files with
 * unusual layouts, and deliberately malformed ones (unsorted IFDs,
 * directory loops, inconsistent counts).  RawTiff writes the file header
 * and appends data blocks and IFDs; the resulting bytes are assigned to
 * MemoryTiff::data() and opened through the public API.
 */

#ifndef TIFF_TEST_RAW_TIFF_H
#define TIFF_TEST_RAW_TIFF_H

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string_view>
#include <vector>

namespace tifftest
{

class RawTiff
{
  public:
    enum class ByteOrder
    {
        little,
        big
    };
    enum class Variant
    {
        classic,
        bigtiff
    };

    /**
     * One IFD entry.  The value holds the payload bytes, already in the
     * file byte order; addIfd() stores them inline when they fit the
     * entry's value slot (4 bytes in ClassicTIFF, 8 in BigTIFF) and out
     * of line otherwise.  The count is written as given and is not
     * checked against the payload size, so inconsistent entries can be
     * expressed deliberately.
     */
    struct Entry
    {
        uint16_t tag;
        uint16_t type;
        uint64_t count;
        std::vector<uint8_t> value;
    };

    struct IfdOptions
    {
        /**
         * Value for the IFD's next-IFD pointer.  The default writes 0
         * (end of chain), which a later linked addIfd() patches; an
         * explicit value can create loops or dangling chains.
         */
        std::optional<uint64_t> nextIfdOffset{};
        /** Write the entries sorted by tag, as readers expect. */
        bool sortEntries = true;
        /**
         * Patch the previous linked IFD's next pointer (or the header's
         * first-IFD offset) to this IFD.  Pass false for an IFD that is
         * referenced some other way, such as an EXIF directory or a
         * loop target patched in later.
         */
        bool linkFromPrevious = true;
    };

    RawTiff(ByteOrder order, Variant variant);

    /*
     * Entry makers; the values are encoded in the file byte order.
     * In ClassicTIFF an entry count wider than 32 bits is truncated.
     */
    Entry entryShort(uint16_t tag, std::initializer_list<uint16_t> v) const;
    Entry entryLong(uint16_t tag, std::initializer_list<uint32_t> v) const;
    Entry entryLong8(uint16_t tag, std::initializer_list<uint64_t> v) const;
    Entry entryRational(uint16_t tag, uint32_t numerator,
                        uint32_t denominator) const;
    Entry entryAscii(uint16_t tag, std::string_view text,
                     bool nulTerminated = true) const;
    /** Escape hatch: any tag, type and count with arbitrary bytes. */
    static Entry entryRaw(uint16_t tag, uint16_t type, uint64_t count,
                          std::vector<uint8_t> value);

    /**
     * Append a data block (strip or tile payload, or any other bytes),
     * 2-byte aligned; returns its offset for use in an entry.
     */
    uint64_t addData(const void *data, size_t size);

    /**
     * Append an IFD holding the given entries; out-of-line entry values
     * are placed after it.  Returns the IFD's offset.
     */
    uint64_t addIfd(std::vector<Entry> entries, const IfdOptions &opts);
    uint64_t addIfd(std::vector<Entry> entries);

    /** Overwrite the next-IFD pointer of the IFD at ifdOffset. */
    void setNextIfd(uint64_t ifdOffset, uint64_t next);

    /** Overwrite the header's first-IFD offset. */
    void setFirstIfd(uint64_t offset);

    /** The file bytes; may be modified for further corruption. */
    const std::vector<uint8_t> &bytes() const { return bytes_; }
    std::vector<uint8_t> &bytes() { return bytes_; }

  private:
    ByteOrder order_;
    Variant variant_;
    std::vector<uint8_t> bytes_;
    uint64_t firstIfdPos_;    /* position of the header's IFD offset */
    uint64_t lastNextPtrPos_; /* pointer the next linked IFD patches */

    bool isBig() const { return variant_ == Variant::bigtiff; }
    void align2();
    void put16(uint64_t pos, uint16_t v);
    void put32(uint64_t pos, uint32_t v);
    void put64(uint64_t pos, uint64_t v);
    void putOffset(uint64_t pos, uint64_t v);
    uint64_t getOffsetWidthValue(uint64_t pos, size_t width) const;
    void append16(uint16_t v);
    void append32(uint32_t v);
    void append64(uint64_t v);
    void encode16(std::vector<uint8_t> &out, uint16_t v) const;
    void encode32(std::vector<uint8_t> &out, uint32_t v) const;
    void encode64(std::vector<uint8_t> &out, uint64_t v) const;
};

} // namespace tifftest

#endif /* TIFF_TEST_RAW_TIFF_H */

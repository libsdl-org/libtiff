/*
 * RawTiff: hand-assembled TIFF files for the unit tests.
 */

#include "raw_tiff.h"

#include <algorithm>
#include <cstring>

#include "tiff.h"

namespace tifftest
{

RawTiff::RawTiff(ByteOrder order, Variant variant)
    : order_(order), variant_(variant)
{
    const uint8_t mark = order_ == ByteOrder::big ? 'M' : 'I';
    bytes_.push_back(mark);
    bytes_.push_back(mark);
    if (isBig())
    {
        append16(43);
        append16(8); /* offset size */
        append16(0); /* reserved */
        firstIfdPos_ = bytes_.size();
        append64(0);
    }
    else
    {
        append16(42);
        firstIfdPos_ = bytes_.size();
        append32(0);
    }
    lastNextPtrPos_ = firstIfdPos_;
}

void RawTiff::align2()
{
    if (bytes_.size() % 2 != 0)
    {
        bytes_.push_back(0);
    }
}

void RawTiff::encode16(std::vector<uint8_t> &out, uint16_t v) const
{
    if (order_ == ByteOrder::big)
    {
        out.push_back(static_cast<uint8_t>(v >> 8));
        out.push_back(static_cast<uint8_t>(v));
    }
    else
    {
        out.push_back(static_cast<uint8_t>(v));
        out.push_back(static_cast<uint8_t>(v >> 8));
    }
}

void RawTiff::encode32(std::vector<uint8_t> &out, uint32_t v) const
{
    if (order_ == ByteOrder::big)
    {
        encode16(out, static_cast<uint16_t>(v >> 16));
        encode16(out, static_cast<uint16_t>(v));
    }
    else
    {
        encode16(out, static_cast<uint16_t>(v));
        encode16(out, static_cast<uint16_t>(v >> 16));
    }
}

void RawTiff::encode64(std::vector<uint8_t> &out, uint64_t v) const
{
    if (order_ == ByteOrder::big)
    {
        encode32(out, static_cast<uint32_t>(v >> 32));
        encode32(out, static_cast<uint32_t>(v));
    }
    else
    {
        encode32(out, static_cast<uint32_t>(v));
        encode32(out, static_cast<uint32_t>(v >> 32));
    }
}

void RawTiff::append16(uint16_t v) { encode16(bytes_, v); }
void RawTiff::append32(uint32_t v) { encode32(bytes_, v); }
void RawTiff::append64(uint64_t v) { encode64(bytes_, v); }

void RawTiff::put16(uint64_t pos, uint16_t v)
{
    std::vector<uint8_t> enc;
    encode16(enc, v);
    std::copy(enc.begin(), enc.end(),
              bytes_.begin() + static_cast<size_t>(pos));
}

void RawTiff::put32(uint64_t pos, uint32_t v)
{
    std::vector<uint8_t> enc;
    encode32(enc, v);
    std::copy(enc.begin(), enc.end(),
              bytes_.begin() + static_cast<size_t>(pos));
}

void RawTiff::put64(uint64_t pos, uint64_t v)
{
    std::vector<uint8_t> enc;
    encode64(enc, v);
    std::copy(enc.begin(), enc.end(),
              bytes_.begin() + static_cast<size_t>(pos));
}

void RawTiff::putOffset(uint64_t pos, uint64_t v)
{
    if (isBig())
    {
        put64(pos, v);
    }
    else
    {
        put32(pos, static_cast<uint32_t>(v));
    }
}

uint64_t RawTiff::getOffsetWidthValue(uint64_t pos, size_t width) const
{
    uint64_t v = 0;
    for (size_t i = 0; i < width; i++)
    {
        const uint8_t byte = bytes_[static_cast<size_t>(pos) + i];
        if (order_ == ByteOrder::big)
        {
            v = (v << 8) | byte;
        }
        else
        {
            v |= static_cast<uint64_t>(byte) << (8 * i);
        }
    }
    return v;
}

RawTiff::Entry RawTiff::entryShort(uint16_t tag,
                                   std::initializer_list<uint16_t> v) const
{
    Entry e{tag, static_cast<uint16_t>(TIFF_SHORT), v.size(), {}};
    for (uint16_t x : v)
    {
        encode16(e.value, x);
    }
    return e;
}

RawTiff::Entry RawTiff::entryLong(uint16_t tag,
                                  std::initializer_list<uint32_t> v) const
{
    Entry e{tag, static_cast<uint16_t>(TIFF_LONG), v.size(), {}};
    for (uint32_t x : v)
    {
        encode32(e.value, x);
    }
    return e;
}

RawTiff::Entry RawTiff::entryLong8(uint16_t tag,
                                   std::initializer_list<uint64_t> v) const
{
    Entry e{tag, static_cast<uint16_t>(TIFF_LONG8), v.size(), {}};
    for (uint64_t x : v)
    {
        encode64(e.value, x);
    }
    return e;
}

RawTiff::Entry RawTiff::entryRational(uint16_t tag, uint32_t numerator,
                                      uint32_t denominator) const
{
    Entry e{tag, static_cast<uint16_t>(TIFF_RATIONAL), 1, {}};
    encode32(e.value, numerator);
    encode32(e.value, denominator);
    return e;
}

RawTiff::Entry RawTiff::entryAscii(uint16_t tag, std::string_view text,
                                   bool nulTerminated) const
{
    Entry e{tag, static_cast<uint16_t>(TIFF_ASCII), 0, {}};
    e.value.assign(text.begin(), text.end());
    if (nulTerminated)
    {
        e.value.push_back(0);
    }
    e.count = e.value.size();
    return e;
}

RawTiff::Entry RawTiff::entryRaw(uint16_t tag, uint16_t type, uint64_t count,
                                 std::vector<uint8_t> value)
{
    return Entry{tag, type, count, std::move(value)};
}

uint64_t RawTiff::addData(const void *data, size_t size)
{
    align2();
    const uint64_t offset = bytes_.size();
    const auto *bytes = static_cast<const uint8_t *>(data);
    bytes_.insert(bytes_.end(), bytes, bytes + size);
    return offset;
}

uint64_t RawTiff::addIfd(std::vector<Entry> entries)
{
    return addIfd(std::move(entries), IfdOptions{});
}

uint64_t RawTiff::addIfd(std::vector<Entry> entries, const IfdOptions &opts)
{
    if (opts.sortEntries)
    {
        std::stable_sort(entries.begin(), entries.end(),
                         [](const Entry &a, const Entry &b)
                         { return a.tag < b.tag; });
    }

    const size_t slotSize = isBig() ? 8 : 4;
    const size_t entrySize = isBig() ? 20 : 12;
    const size_t countSize = isBig() ? 8 : 2;

    align2();
    const uint64_t ifdOffset = bytes_.size();
    bytes_.resize(
        bytes_.size() + countSize + entries.size() * entrySize + slotSize, 0);

    /* Out-of-line payloads follow the IFD. */
    std::vector<uint64_t> valueOffset(entries.size(), 0);
    for (size_t i = 0; i < entries.size(); i++)
    {
        if (entries[i].value.size() > slotSize)
        {
            align2();
            valueOffset[i] = bytes_.size();
            bytes_.insert(bytes_.end(), entries[i].value.begin(),
                          entries[i].value.end());
        }
    }

    uint64_t pos = ifdOffset;
    if (isBig())
    {
        put64(pos, entries.size());
    }
    else
    {
        put16(pos, static_cast<uint16_t>(entries.size()));
    }
    pos += countSize;

    for (size_t i = 0; i < entries.size(); i++)
    {
        const Entry &e = entries[i];
        put16(pos, e.tag);
        put16(pos + 2, e.type);
        if (isBig())
        {
            put64(pos + 4, e.count);
        }
        else
        {
            put32(pos + 4, static_cast<uint32_t>(e.count));
        }
        const uint64_t slotPos = pos + (isBig() ? 12 : 8);
        if (e.value.size() <= slotSize)
        {
            std::copy(e.value.begin(), e.value.end(),
                      bytes_.begin() + static_cast<size_t>(slotPos));
        }
        else
        {
            putOffset(slotPos, valueOffset[i]);
        }
        pos += entrySize;
    }

    const uint64_t nextPtrPos = pos;
    putOffset(nextPtrPos, opts.nextIfdOffset.value_or(0));

    if (opts.linkFromPrevious)
    {
        putOffset(lastNextPtrPos_, ifdOffset);
        lastNextPtrPos_ = nextPtrPos;
    }
    return ifdOffset;
}

void RawTiff::setNextIfd(uint64_t ifdOffset, uint64_t next)
{
    const size_t countSize = isBig() ? 8 : 2;
    const size_t entrySize = isBig() ? 20 : 12;
    const uint64_t count = getOffsetWidthValue(ifdOffset, countSize);
    putOffset(ifdOffset + countSize + count * entrySize, next);
}

void RawTiff::setFirstIfd(uint64_t offset) { putOffset(firstIfdPos_, offset); }

} // namespace tifftest

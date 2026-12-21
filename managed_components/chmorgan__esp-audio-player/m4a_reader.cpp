#include "m4a_reader.h"

#include <algorithm>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

namespace {
constexpr size_t kMaxMetadata = 1024 * 1024;
constexpr size_t kMaxTopLevelBoxes = 1024;
constexpr const char *kBadHeader = "Invalid or incomplete M4A box header.";
constexpr const char *kReadError = "Could not read the M4A file from storage.";

uint64_t read_be(const uint8_t *data, size_t bytes)
{
    uint64_t value = 0;
    for (size_t i = 0; i < bytes; ++i) value = (value << 8) | data[i];
    return value;
}

void write_be(uint8_t *data, size_t bytes, uint64_t value)
{
    while (bytes) {
        data[--bytes] = static_cast<uint8_t>(value);
        value >>= 8;
    }
}

struct Box {
    size_t length;
    size_t header;

    // The caller provides the first min(remaining, 16) bytes.
    bool parse(const uint8_t *data, size_t remaining)
    {
        if (remaining < 8) return false;
        uint64_t size = read_be(data, 4);
        header = 8;
        if (size == 1) {
            if (remaining < 16) return false;
            header = 16;
            size = read_be(data + 8, 8);
        } else if (!size) {
            size = remaining;
        }
        if (size < header || size > remaining) return false;
        length = static_cast<size_t>(size);
        return true;
    }
};

struct Relocation {
    size_t payload_start, payload_end, delta;
    bool found_offsets;

    // Descend only through actual sample-table ancestors. Artwork and other
    // opaque box payloads may contain arbitrary bytes including "stco".
    bool patch(uint8_t *p, size_t left, unsigned depth = 0)
    {
        static const char *const path[] = {"trak", "mdia", "minf", "stbl"};
        while (left) {
            Box box;
            if (!box.parse(p, left)) return false;
            uint8_t *type = p + 4;
            uint8_t *data = p + box.header;
            size_t size = box.length - box.header;
            if (depth < 4) {
                if (!memcmp(type, path[depth], 4) && !patch(data, size, depth + 1)) return false;
                if (!depth && (!memcmp(type, "mvex", 4) || !memcmp(type, "cmov", 4))) return false;
            } else if (!memcmp(type, "stco", 4) || !memcmp(type, "co64", 4)) {
                const size_t width = type[0] == 's' ? 4 : 8;
                if (size < 8 || read_be(data, 4) != 0) return false;
                const uint64_t count = read_be(data + 4, 4);
                if (count * width != size - 8) return false;
                for (size_t i = 0; i < count; ++i) {
                    uint8_t *entry = data + 8 + i * width;
                    const uint64_t offset = read_be(entry, width);
                    if (offset < payload_start || offset >= payload_end ||
                        offset > UINT32_MAX - delta) return false;
                    write_be(entry, width, offset + delta);
                    found_offsets = true;
                }
            }
            p += box.length;
            left -= box.length;
        }
        return true;
    }
};
} // namespace

M4aReader::~M4aReader()
{
    free(moov_);
}

bool M4aReader::fail(const char *message, bool file_error)
{
    error_ = message;
    file_error_ = file_error;
    return false;
}

bool M4aReader::open(FILE *fp)
{
    if (file_ || !fp) return fail(kReadError, false);
    file_ = fp;
    if (fseek(fp, 0, SEEK_END)) return fail(kReadError, false);
    const long end = ftell(fp);
    if (end < 0) return fail(kReadError, false);
    size_ = static_cast<size_t>(end);

    Box media{}, movie{};
    size_t box_count = 0;
    for (size_t pos = 0; pos < size_;) {
        if (++box_count > kMaxTopLevelBoxes) return fail("Too many top-level M4A boxes.");
        uint8_t data[16];
        const size_t bytes = std::min(sizeof(data), size_ - pos);
        if (fseek(fp, static_cast<long>(pos), SEEK_SET) || fread(data, 1, bytes, fp) != bytes)
            return fail(kReadError, false);
        Box box;
        if (!box.parse(data, size_ - pos)) return fail(kBadHeader);
        if (!memcmp(data + 4, "moov", 4)) {
            // No adaptation needed. Leave other layouts to the native parser.
            if (!media.length) return fseek(fp, 0, SEEK_SET) == 0 || fail(kReadError, false);
            if (movie.length) return fail("Multiple M4A movie headers are unsupported.");
            movie = box;
            moov_offset_ = pos;
        } else if (!memcmp(data + 4, "mdat", 4)) {
            if (media.length) return fail("Multiple M4A media sections before metadata are unsupported.");
            media = box;
            insert_at_ = pos;
        } else if (!memcmp(data + 4, "moof", 4)) {
            return fail("Fragmented M4A layout is unsupported.");
        }
        pos += box.length;
    }
    if (!movie.length) return fail("M4A movie metadata is missing.");
    if (movie.length > kMaxMetadata) return fail("M4A metadata exceeds the 1 MiB player limit.");
#ifdef ESP_PLATFORM
    moov_ = static_cast<uint8_t *>(heap_caps_malloc(movie.length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#else
    moov_ = static_cast<uint8_t *>(malloc(movie.length));
#endif
    if (!moov_) return fail("Insufficient memory for M4A metadata.", false);
    if (fseek(fp, static_cast<long>(moov_offset_), SEEK_SET) ||
        fread(moov_, 1, movie.length, fp) != movie.length) return fail(kReadError, false);

    // A size of zero originally meant "through EOF". Give it an explicit
    // length now that another box follows it.
    if (movie.header == 8) write_be(moov_, 4, movie.length);
    Relocation relocation{insert_at_ + media.header, insert_at_ + media.length, movie.length, false};
    if (!relocation.patch(moov_ + movie.header, movie.length - movie.header) || !relocation.found_offsets)
        return fail("Invalid or unsupported M4A sample table.");
    moov_size_ = movie.length;
    return fseek(fp, 0, SEEK_SET) == 0 || fail(kReadError, false);
}

size_t M4aReader::read(uint8_t *dst, size_t length)
{
    if (failed() || !file_) return 0;
    size_t copied = 0;
    // Physical file cursor stays at the start of mdat while we emit moov.
    // The decoder must never see a short read at a region boundary.
    while (copied < length && position_ < size_) {
        size_t end = size_;
        const uint8_t *metadata = nullptr;
        if (position_ < insert_at_) {
            end = insert_at_;
        } else if (position_ < insert_at_ + moov_size_) {
            end = insert_at_ + moov_size_;
            metadata = moov_ + (position_ - insert_at_);
        } else if (position_ < moov_offset_ + moov_size_) {
            end = moov_offset_ + moov_size_;
        } else if (reordered() && position_ == moov_offset_ + moov_size_) {
            // Skip the original moov if the file also has trailing boxes.
            if (fseek(file_, static_cast<long>(position_), SEEK_SET)) {
                fail(kReadError, false);
                return 0;
            }
        }
        const size_t n = std::min(length - copied, end - position_);
        if (metadata) {
            memcpy(dst + copied, metadata, n);
        } else if (fread(dst + copied, 1, n, file_) != n) {
            fail(kReadError, false);
            return 0;
        }
        position_ += n;
        copied += n;
    }
    return copied;
}

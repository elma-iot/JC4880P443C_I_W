#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "m4a_reader.h"

using Bytes = std::vector<uint8_t>;
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); std::exit(1); } } while (0)

static Bytes operator+(Bytes a, const Bytes &b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

static Bytes number(uint64_t n, unsigned width = 4)
{
    Bytes out;
    while (width) out.push_back(static_cast<uint8_t>(n >> (8 * --width)));
    return out;
}

static Bytes box(const char *type, const Bytes &data, bool extended = false)
{
    Bytes header = number(extended ? 1 : data.size() + 8) + Bytes(type, type + 4);
    if (extended) header = header + number(data.size() + 16, 8);
    return header + data;
}

static Bytes track(const Bytes &table)
{
    return box("trak", box("mdia", box("minf", box("stbl", table))));
}

static Bytes movie(uint64_t start, size_t padding = 0)
{
    // A second track uses 64-bit offsets. An opaque box contains a decoy table.
    Bytes stco = box("stco", number(0) + number(2) + number(start) + number(start + 4096));
    Bytes co64 = box("co64", number(0) + number(1) + number(start + 2047, 8));
    Bytes decoy = box("free", box("stco", number(0) + number(1) + number(7)) + Bytes(padding));
    return box("moov", track(stco) + decoy + track(co64));
}

static Bytes consume(FILE *fp, bool reordered, size_t size, size_t chunk)
{
    M4aReader reader;
    CHECK(reader.open(fp) && reader.reordered() == reordered);
    Bytes output(size), buf(chunk);
    size_t total = 0;
    while (total < size) {
        size_t n = reader.read(buf.data(), buf.size());
        CHECK(n == std::min(chunk, size - total));
        std::copy_n(buf.begin(), n, output.begin() + total);
        total += n;
    }
    CHECK(reader.read(buf.data(), buf.size()) == 0);
    CHECK(!reader.failed() && !reader.error());
    return output;
}

static std::string scratch;
static void check(const Bytes &input, const Bytes &expected = {}, bool reordered = true)
{
    FILE *fp = std::fopen(scratch.c_str(), "w+b");
    CHECK(fp && std::fwrite(input.data(), 1, input.size(), fp) == input.size());
    std::rewind(fp);
    if (expected.empty()) {
        M4aReader reader;
        CHECK(!reader.open(fp) && reader.file_error() && reader.error() && reader.error()[0]);
    } else {
        // Force reads to straddle headers, offset entries and segment boundaries.
        for (size_t chunk : {1, 13, 2048, 8192}) {
            std::rewind(fp);
            CHECK(consume(fp, reordered, input.size(), chunk) == expected);
        }
    }
    std::fclose(fp);
}

// Exercise a local M4A with ordinary 32-bit boxes. Never open it for writing.
static void sample(const char *path)
{
    FILE *fp = std::fopen(path, "rb");
    CHECK(fp && !std::fseek(fp, 0, SEEK_END));
    long size = std::ftell(fp);
    CHECK(size > 0);
    std::rewind(fp);
    Bytes original(size);
    CHECK(std::fread(original.data(), 1, original.size(), fp) == original.size());
    std::rewind(fp);
    Bytes view = consume(fp, true, original.size(), 2048);
    std::fclose(fp);
    size_t media = 0, media_size = 0, movie_size = 0;
    for (size_t pos = 0; pos < original.size();) {
        CHECK(original.size() - pos >= 8);
        size_t len = 0;
        for (size_t i = 0; i < 4; ++i) len = (len << 8) | original[pos + i];
        CHECK(len >= 8 && len <= original.size() - pos);
        if (!std::memcmp(&original[pos + 4], "mdat", 4)) {
            CHECK(!media_size);
            media = pos;
            media_size = len;
        }
        if (!std::memcmp(&original[pos + 4], "moov", 4)) {
            CHECK(media_size && !movie_size);
            movie_size = len;
        }
        pos += len;
    }
    CHECK(movie_size && media_size > 8);
    CHECK(!std::memcmp(&view[media + 4], "moov", 4));
    CHECK(!std::memcmp(&original[media], &view[media + movie_size], media_size));
}

int main(int argc, char **argv)
{
    CHECK(argc >= 2);
    const std::string test = argv[1];
    if (test == "sample") {
        CHECK(argc == 3);
        sample(argv[2]);
        return 0;
    }
    scratch = "m4a_" + test + ".tmp";
    Bytes prefix = box("ftyp", {'M','4','A',' ',0,0,0,0}) + box("free", {});
    Bytes data(4097);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i);
    if (test == "reorder") {
        for (bool extended : {false, true}) {
            Bytes mdat = box("mdat", data, extended);
            Bytes gap = box("free", {1,2,3}), tail = box("free", {4,5});
            size_t start = prefix.size() + (extended ? 16 : 8);
            Bytes moov = movie(start);
            check(prefix + mdat + gap + moov + tail,
                  prefix + movie(start + moov.size()) + mdat + gap + tail);
            // A size-zero moov extends to EOF. Moving it requires an explicit size.
            std::fill_n(moov.begin(), 4, 0);
            check(prefix + mdat + moov, prefix + movie(start + moov.size()) + mdat);
        }
    } else if (test == "passthrough") {
        Bytes valid = prefix + movie(prefix.size() + movie(0).size() + 8) + box("mdat", data);
        check(valid, valid, false);
    } else {
        CHECK(test == "malformed");
        Bytes head = prefix + box("mdat", data);
        Bytes moov = movie(prefix.size() + 8);
        check(head);
        check(head + moov + moov);
        check(head + box("mdat", {1}) + moov);
        check(head + box("moof", {}) + moov);
        check(head + box("moov", box("free", {})));
        check(head + movie(prefix.size() + 8, 1024 * 1024));
        check(prefix + number(1) + Bytes{'m','d','a','t'} + number(0));
        check(prefix + number(4096) + Bytes{'m','d','a','t'});
        check(head + box("moov", number(7) + Bytes{'t','r','a','k'}));
        check(head + box("moov", track(box("stco", number(0) + number(0xffffffff)))));
        check(head + box("moov", track(box("co64", number(0) + number(1) + number(32)))));
        check(head + box("moov", track(box("co64", number(0) + number(1) + number(0x100000020ULL, 8)))));
        // The first offset is in the header or the last one lands exactly at EOF of mdat.
        check(head + movie(prefix.size() + 7));
        check(head + movie(prefix.size() + 9));
    }
    CHECK(std::remove(scratch.c_str()) == 0);
}

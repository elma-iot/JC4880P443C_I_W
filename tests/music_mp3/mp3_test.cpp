#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "audio_mp3.h"

using Bytes = std::vector<uint8_t>;
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); std::exit(1); } } while (0)

// MPEG-1 Layer III stereo silence, 128 kbit/s, 44.1 kHz.
static void append_frame(Bytes &data, bool reservoir = false)
{
    const size_t start = data.size();
    data.insert(data.end(), {0xff, 0xfb, 0x90, 0, static_cast<uint8_t>(reservoir)});
    data.resize(start + 417);
}

static std::string scratch;
static void check_file(const Bytes &data, long start, int frames, bool detected)
{
    FILE *fp = std::fopen(scratch.c_str(), "w+b");
    CHECK(fp && std::fwrite(data.data(), 1, data.size(), fp) == data.size());
    CHECK(is_mp3(fp) == detected && std::ftell(fp) == 0);
    CHECK(mp3_prepare_file(fp) == (start >= 0));
    if (start >= 0) {
        CHECK(std::ftell(fp) == start);
        HMP3Decoder decoder = MP3InitDecoder();
        CHECK(decoder);
        uint8_t buffer[512];
        mp3_instance input = {};
        input.data_buf = input.read_ptr = buffer;
        input.data_buf_size = sizeof(buffer);
        short pcm[MAX_NCHAN * MAX_NGRAN * MAX_NSAMP];
        decode_data out = {};
        out.samples = reinterpret_cast<uint8_t *>(pcm);
        out.samples_capacity_max = sizeof(pcm);
        int count = 0;
        for (int calls = 0; ; ++calls) {
            CHECK(calls < 100);
            std::memset(pcm, 0xa5, sizeof(pcm));
            out.frame_count = 99;
            const auto status = decode_mp3(decoder, fp, &out, &input);
            CHECK(input.read_ptr >= buffer && input.read_ptr <= buffer + input.bytes_in_data_buf);
            if (status == DECODE_STATUS_CONTINUE) {
                CHECK(out.frame_count == 1152 && out.fmt.channels == 2);
                CHECK(out.fmt.sample_rate == 44100 && out.fmt.bits_per_sample == 16);
                CHECK(std::all_of(pcm, pcm + 2304, [](short x) { return x == 0; }));
                ++count;
            } else {
                CHECK(!out.frame_count && !out.fmt.channels);
                if (status == DECODE_STATUS_DONE) break;
                CHECK(status == DECODE_STATUS_NO_DATA_CONTINUE);
            }
        }
        CHECK(count == frames);
        MP3FreeDecoder(decoder);
    }
    std::fclose(fp);
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    scratch = std::string("mp3_") + argv[1] + ".tmp";
    if (!std::strcmp(argv[1], "tags")) {
        for (int version : {2, 3, 4}) {
            // 320 KiB of artwork, including a decoy frame inside the tag.
            Bytes data = {'I','D','3', static_cast<uint8_t>(version), 0,
                          static_cast<uint8_t>(version == 4 ? 0x10 : 0), 0, 20, 0, 0};
            append_frame(data);
            data.resize(10 + 320 * 1024);
            if (version == 4) data.insert(data.end(), {'3','D','I',4,0,0x10,0,20,0,0});
            const long offset = static_cast<long>(data.size());
            append_frame(data);
            check_file(data, offset, 1, true);
        }
        check_file({'I','D','3'}, -1, 0, false);
        check_file({'I','D','3',3,0,0,0,0,0,0x80}, -1, 0, false);
        check_file({'I','D','3',4,0,0x10,0,0,0,0}, -1, 0, false);
    } else if (!std::strcmp(argv[1], "boundaries")) {
        for (int prefix : {0, 96, 321, 507, 508, 509, 510, 511, 512, 4095}) {
            Bytes data(prefix, 0x55);
            append_frame(data);
            append_frame(data);
            data.insert(data.end(), {0xff, 0xfa, 0x90, 0});
            check_file(data, 0, 2, true);
        }
        // A false 1440-byte frame precedes the final valid frame. EOF is
        // discovered only on the next read because the file is exactly 4 KiB.
        Bytes data(4096 - 417 - 4, 0x55);
        data.insert(data.end(), {0xff, 0xfb, 0xe8, 0});
        append_frame(data);
        check_file(data, 0, 1, true);
    } else {
        check_file(Bytes(4096, 0x55), 0, 0, false);
        check_file({0xff, 0xfa, 0x90, 0}, 0, 0, false);
        Bytes data = {0xff, 0xfb, 0, 0, 0xff, 0xff, 0xff, 0xff};
        append_frame(data, true);
        append_frame(data);
        check_file(data, 0, 1, true);
        data.resize(8 + 416);
        check_file(data, 0, 0, false);
    }
    CHECK(std::remove(scratch.c_str()) == 0);
}

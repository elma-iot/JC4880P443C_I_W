#include <limits.h>
#include <memory>
#include <new>
#include <string.h>
#include "audio_mp3.h"

namespace {

constexpr size_t kProbeWindowSize = 4096;
constexpr size_t kMaxProbeBytes = 256 * 1024;

// Helix reads the header (including optional CRC) and side information before
// checking bytesLeft. Only pass complete, sized Layer III frames to MP3Decode.
int frame_bytes(HMP3Decoder decoder, uint8_t *header, MP3FrameInfo &info)
{
    // Free-format headers have no bounded frame size. Helix also retains the
    // last bitrate across them, so a false sync can poison subsequent frames.
    if ((header[1] & 6) != 2 || !(header[2] & 0xf0) ||
        MP3GetNextFrameInfo(decoder, &info, header) != ERR_MP3_NONE ||
        info.layer != 3 || info.bitrate <= 0 || info.samprate <= 0 ||
        info.bitsPerSample != 16 || (info.nChans != 1 && info.nChans != 2) ||
        info.outputSamps <= 0 || info.outputSamps > MAX_NCHAN * MAX_NGRAN * MAX_NSAMP ||
        info.outputSamps % info.nChans != 0) {
        return 0;
    }
    const int samples = info.outputSamps / info.nChans;
    return (samples / 8) * info.bitrate / info.samprate + ((header[2] >> 1) & 1);
}

// Leave the cursor on a complete frame, or retain a possible split header
// or partial frame for the next read. At EOF keep scanning past false syncs.
int find_frame(HMP3Decoder decoder, uint8_t *&cursor, uint8_t *end, bool eof, MP3FrameInfo &info)
{
    while (cursor < end) {
        const int offset = MP3FindSyncWord(cursor, static_cast<int>(end - cursor));
        if (offset < 0) {
            cursor = end - (!eof && end[-1] == 0xff ? 1 : 0);
            return 0;
        }
        cursor += offset;
        if (end - cursor < 6) {
            if (eof) cursor = end;
            return 0;
        }
        const int bytes = frame_bytes(decoder, cursor, info);
        if (bytes > 0) {
            if (bytes <= end - cursor) return bytes;
            if (!eof) return 0;
        }
        ++cursor;
    }
    return 0;
}

bool probe_mp3_frame(HMP3Decoder decoder, FILE *fp)
{
    std::unique_ptr<uint8_t[]> probe(new (std::nothrow) uint8_t[kProbeWindowSize]);
    if (!probe) return false;

    size_t left = 0;
    for (size_t total = 0; total < kMaxProbeBytes; ) {
        const size_t room = kProbeWindowSize - left;
        const size_t remaining = kMaxProbeBytes - total;
        const size_t n = fread(probe.get() + left, 1, room < remaining ? room : remaining, fp);
        if (ferror(fp)) return false;
        total += n;
        uint8_t *cursor = probe.get();
        uint8_t *end = cursor + left + n;
        MP3FrameInfo info = {};
        const bool eof = !n || feof(fp) || total == kMaxProbeBytes;
        if (find_frame(decoder, cursor, end, eof, info)) return true;
        if (eof) return false;
        left = end - cursor;
        memmove(probe.get(), cursor, left);
    }
    return false;
}

} // namespace

bool mp3_prepare_file(FILE *fp)
{
    if (!fp || fseek(fp, 0, SEEK_SET) != 0) return false;

    mp3_id3_header_v2_t tag;
    const size_t n = fread(&tag, 1, sizeof(tag), fp);
    if (ferror(fp)) return false;
    if (n < 3 || memcmp(tag.header, "ID3", 3) != 0) {
        return fseek(fp, 0, SEEK_SET) == 0;
    }
    if (n != sizeof(tag) || tag.ver < 2 || tag.ver > 4) return false;

    long size = 0;
    for (unsigned char byte : tag.size) {
        if (byte & 0x80) return false; // Invalid ID3 synchsafe size
        size = (size << 7) | byte;
    }
    const long footer = (tag.ver == 4 && (tag.flag & 0x10)) ? 10 : 0;
    const long start = static_cast<long>(sizeof(tag)) + size + footer;
    // Seeking past EOF can succeed. Check the last tag byte without reading
    // embedded pictures into RAM or walking the rest of the file.
    return fseek(fp, start - 1, SEEK_SET) == 0 && fgetc(fp) != EOF;
}

bool is_mp3(FILE *fp)
{
    if (!fp) return false;
    bool found = false;
    if (mp3_prepare_file(fp)) {
        HMP3Decoder decoder = MP3InitDecoder();
        if (decoder) {
            found = probe_mp3_frame(decoder, fp);
            MP3FreeDecoder(decoder);
        }
    }
    return fseek(fp, 0, SEEK_SET) == 0 && found;
}

DECODE_STATUS decode_mp3(HMP3Decoder decoder, FILE *fp, decode_data *output, mp3_instance *input)
{
    if (!output) return DECODE_STATUS_ERROR;
    output->frame_count = 0;
    output->fmt = {};
    if (!decoder || !fp || !output->samples || !input || !input->data_buf || !input->read_ptr ||
        !input->data_buf_size || input->data_buf_size > INT_MAX) return DECODE_STATUS_ERROR;

    size_t unread = input->bytes_in_data_buf - (input->read_ptr - input->data_buf);
    if (unread < MAINBUF_SIZE && unread < input->data_buf_size && !input->eof_reached) {
        memmove(input->data_buf, input->read_ptr, unread);
        const size_t n = fread(input->data_buf + unread, 1, input->data_buf_size - unread, fp);
        if (ferror(fp)) return DECODE_STATUS_ERROR;
        input->bytes_in_data_buf = unread + n;
        input->read_ptr = input->data_buf;
        input->eof_reached = !n || feof(fp);
    }

    MP3FrameInfo info = {};
    uint8_t *end = input->data_buf + input->bytes_in_data_buf;
    int bytes = find_frame(decoder, input->read_ptr, end, input->eof_reached, info);
    if (!bytes) {
        if (input->eof_reached) return DECODE_STATUS_DONE;
        // An incomplete frame filling the entire buffer cannot be refilled.
        if (static_cast<size_t>(end - input->read_ptr) == input->data_buf_size) return DECODE_STATUS_ERROR;
        return DECODE_STATUS_NO_DATA_CONTINUE;
    }
    if (info.outputSamps * sizeof(short) > output->samples_capacity_max) return DECODE_STATUS_ERROR;

    uint8_t *next = input->read_ptr;
    int remaining = bytes;
    const int status = MP3Decode(decoder, &next, &remaining, reinterpret_cast<short *>(output->samples), 0);
    // Reservoir underflow consumes a frame but has no PCM. On other errors
    // resynchronize even if the decoder consumed nothing or only the header.
    const bool consumed = remaining == 0 && next == input->read_ptr + bytes;
    input->read_ptr += consumed ? bytes : 1;
    if (status != ERR_MP3_NONE || !consumed) return DECODE_STATUS_NO_DATA_CONTINUE;

    output->fmt.sample_rate = info.samprate;
    output->fmt.bits_per_sample = info.bitsPerSample;
    output->fmt.channels = info.nChans;
    output->frame_count = info.outputSamps / info.nChans;
    return DECODE_STATUS_CONTINUE;
}

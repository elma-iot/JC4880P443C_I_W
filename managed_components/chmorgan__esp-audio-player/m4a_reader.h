#pragma once

#include <stdint.h>
#include <stdio.h>

// Present a metadata-first stream to the sequential M4A decoder. The caller
// owns the seekable file. Only a relocated moov is ever held in memory.
class M4aReader {
public:
    M4aReader() = default;
    ~M4aReader();
    M4aReader(const M4aReader &) = delete;
    M4aReader &operator=(const M4aReader &) = delete;

    bool open(FILE *fp);
    size_t read(uint8_t *dst, size_t length);
    bool reordered() const { return moov_size_ != 0; }
    bool failed() const { return error_ != nullptr; }
    bool file_error() const { return file_error_; }
    const char *error() const { return error_; }

private:
    bool fail(const char *message, bool file_error = true);
    FILE *file_ = nullptr;
    uint8_t *moov_ = nullptr;
    size_t size_ = 0;
    size_t position_ = 0;
    size_t insert_at_ = 0;
    size_t moov_offset_ = 0;
    size_t moov_size_ = 0;
    const char *error_ = nullptr;
    bool file_error_ = false;
};

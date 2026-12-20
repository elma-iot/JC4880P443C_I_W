#include "CameraPhoto.hpp"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

#include "driver/jpeg_encode.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "sdkconfig.h"
#include "storage_access.h"

namespace jc_camera {
namespace {

constexpr char kTag[] = "CameraPhoto";
constexpr char kDirectory[] = CONFIG_BSP_SD_MOUNT_POINT "/image";
constexpr size_t kNameBytes = sizeof("CAM00000.jpg");

esp_err_t writePhoto(const uint8_t *jpeg, size_t bytes, char *savedName, size_t nameCapacity)
{
    if (mkdir(kDirectory, 0775) != 0 && errno != EEXIST) {
        return ESP_FAIL;
    }

    // Keep partial writes out of the Gallery scan. FatFs refuses to rename
    // over an existing file, including one added while this shot was written.
    for (int attempt = 0; attempt < 16; ++attempt) {
        char name[kNameBytes];
        char path[sizeof(kDirectory) + kNameBytes];
        char temp[sizeof(path)];
        const unsigned id = esp_random() & 0xfffffU;
        snprintf(name, sizeof(name), "CAM%05X.jpg", id);
        snprintf(path, sizeof(path), "%s/%s", kDirectory, name);
        snprintf(temp, sizeof(temp), "%s/CAM%05X.tmp", kDirectory, id);
        struct stat st = {};
        if (stat(path, &st) == 0) continue;
        if (errno != ENOENT) return ESP_FAIL;

        const int fd = open(temp, O_CREAT | O_EXCL | O_WRONLY, 0664);
        if (fd < 0) {
            if (errno == EEXIST) continue;
            return ESP_FAIL;
        }
        size_t written = 0;
        while (written < bytes) {
            const ssize_t n = write(fd, jpeg + written, bytes - written);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            written += static_cast<size_t>(n);
        }
        const bool complete = written == bytes && fsync(fd) == 0;
        if (close(fd) != 0 || !complete || rename(temp, path) != 0) {
            unlink(temp);
            return ESP_FAIL;
        }
        if (savedName) snprintf(savedName, nameCapacity, "%s", name);
        return ESP_OK;
    }
    return ESP_FAIL;
}

} // namespace

esp_err_t savePhoto(const uint16_t *rgb565, int width, int height, char *savedName,
                    size_t nameCapacity, bool encodeOnly)
{
    if (savedName && nameCapacity) savedName[0] = '\0';
    if (!rgb565 || width <= 0 || height <= 0) return ESP_ERR_INVALID_ARG;
    // The JPEG DMA descriptor uses 14-bit horizontal and vertical lengths.
    if (width >= 16384 || height >= 16384) return ESP_ERR_INVALID_SIZE;
    if (!encodeOnly) {
        if (savedName && nameCapacity < kNameBytes) return ESP_ERR_INVALID_SIZE;
        if (!app_storage_ensure_sdcard_available()) return ESP_ERR_NOT_FOUND;
    }

    const uint32_t inputBytes = static_cast<uint32_t>(width) * height * sizeof(*rgb565);
    // IDF 5.5 starts the DMA output after the JPEG header and passes the
    // requested capacity to DMA. Leave extra space for that aligned header.
    constexpr size_t kHeaderReserve = 1024;
    jpeg_encode_memory_alloc_cfg_t allocation = {};
    allocation.buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER;
    size_t capacity = 0;
    std::unique_ptr<uint8_t, decltype(&heap_caps_free)> jpeg(
        static_cast<uint8_t *>(jpeg_alloc_encoder_mem(inputBytes + kHeaderReserve, &allocation, &capacity)),
        heap_caps_free);
    if (!jpeg) return ESP_ERR_NO_MEM;

    jpeg_encode_engine_cfg_t engine = {};
    engine.timeout_ms = 1000;
    jpeg_encoder_handle_t encoder = nullptr;
    esp_err_t result = jpeg_new_encoder_engine(&engine, &encoder);
    if (result != ESP_OK) return result;

    jpeg_encode_cfg_t config = {};
    config.width = width;
    config.height = height;
    config.src_type = JPEG_ENCODE_IN_FORMAT_RGB565;
    config.sub_sample = JPEG_DOWN_SAMPLING_YUV420;
    config.image_quality = 88;
    uint32_t bytes = 0;
    result = jpeg_encoder_process(encoder, &config, reinterpret_cast<const uint8_t *>(rgb565),
                                  inputBytes, jpeg.get(), inputBytes, &bytes);
    const esp_err_t released = jpeg_del_encoder_engine(encoder);
    if (result != ESP_OK) return result;
    if (released != ESP_OK) return released;

    const uint8_t *data = jpeg.get();
    if (bytes < 4 || bytes > capacity || data[0] != 0xff || data[1] != 0xd8 ||
        data[bytes - 2] != 0xff || data[bytes - 1] != 0xd9) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    ESP_LOGI(kTag, "Verified JPEG %dx%d, %u bytes%s", width, height, static_cast<unsigned>(bytes),
             encodeOnly ? " (memory only)" : "");
    return encodeOnly ? ESP_OK : writePhoto(data, bytes, savedName, nameCapacity);
}

} // namespace jc_camera

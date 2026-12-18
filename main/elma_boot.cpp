#include "elma_boot.hpp"

#include <cstdint>
#include <cstring>
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "miniz.h"

namespace {
constexpr char kTag[] = "ELMA-IoT";
constexpr unsigned kWidth = 336;
constexpr unsigned kHeight = 304;
constexpr unsigned kFrames = 66;
constexpr int64_t kDurationUs = 2175000;
constexpr size_t kPixels = kWidth * kHeight;
static_assert(LV_COLOR_DEPTH == 16 && !LV_COLOR_16_SWAP, "Boot frames use little-endian RGB565");

extern const uint8_t kData[] asm("_binary_elma_boot_bin_start");
extern const uint8_t kEnd[] asm("_binary_elma_boot_bin_end");
const size_t kLength = reinterpret_cast<uintptr_t>(kEnd) - reinterpret_cast<uintptr_t>(kData);

// Avoid putting the ROM inflater's Huffman tables on the main task stack.
struct Workspace {
    tinfl_decompressor inflater;
    uint8_t indices[kPixels];
    lv_color_t pixels[kPixels];
};

struct Frame {
    uint16_t colors[32];
    const uint8_t *data;
    size_t length;
};

bool next_frame(size_t &offset, Frame &frame)
{
    // Each record contains the compressed size, palette, then raw DEFLATE data.
    constexpr size_t header = 2 + sizeof(frame.colors);
    if (offset > kLength || kLength - offset < header) return false;
    const uint8_t *cursor = kData + offset;
    frame.length = cursor[0] | (cursor[1] << 8);
    memcpy(frame.colors, cursor + 2, sizeof(frame.colors));
    frame.data = cursor + header;
    if (frame.length > kLength - offset - header) return false;
    offset += header + frame.length;
    return true;
}

bool unpack(Workspace &work, const Frame &frame)
{
    tinfl_init(&work.inflater);
    size_t input = frame.length;
    size_t output = kPixels;
    const auto result = tinfl_decompress(&work.inflater, frame.data, &input,
                                         work.indices, work.indices, &output,
                                         TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    if (result != TINFL_STATUS_DONE || output != kPixels) return false;
    for (size_t i = 0; i < kPixels; ++i) {
        if (work.indices[i] >= 32) return false;
        work.pixels[i].full = frame.colors[work.indices[i]];
    }
    return true;
}
} // namespace

struct ElmaBoot {
    Workspace work;
    lv_img_dsc_t image;
    lv_obj_t *cover;
};

ElmaBoot *play_elma_boot(int brightness_percent)
{
    auto *boot = static_cast<ElmaBoot *>(heap_caps_malloc(sizeof(ElmaBoot), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!boot) {
        ESP_LOGW(kTag, "Skipping startup animation (PSRAM unavailable)");
        return nullptr;
    }

    auto *work = &boot->work;
    auto &image = boot->image;
    image = {};
    image.header.cf = LV_IMG_CF_TRUE_COLOR;
    image.header.w = kWidth;
    image.header.h = kHeight;
    image.data_size = sizeof(work->pixels);
    image.data = reinterpret_cast<uint8_t *>(work->pixels);

    bsp_display_lock(0);
    // The system layer survives screen changes, including phone->begin().
    auto *cover = boot->cover = lv_obj_create(lv_layer_sys());
    lv_obj_remove_style_all(cover);
    lv_obj_set_size(cover, LV_PCT(100), LV_PCT(100));
    lv_obj_clear_flag(cover, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(cover, lv_color_hex(0x101820), 0);
    lv_obj_set_style_bg_opa(cover, LV_OPA_COVER, 0);
    auto *logo = lv_img_create(cover);
    lv_img_set_src(logo, &image);
    lv_obj_center(logo);

    // Advance by elapsed time, so a slow refresh cannot accumulate into a long boot.
    size_t offset = 0;
    bool complete = false;
    unsigned rendered = 0;
    const int64_t start = esp_timer_get_time();
    for (unsigned i = 0; i < kFrames; ++i) {
        Frame frame;
        if (!next_frame(offset, frame)) break;
        const int64_t deadline = start + i * kDurationUs / (kFrames - 1);
        if (i && i + 1 < kFrames && esp_timer_get_time() >= deadline + kDurationUs / (kFrames - 1)) continue;
        if (i) {
            bsp_display_unlock();
            const int64_t remaining = deadline - esp_timer_get_time();
            if (remaining >= 1000) vTaskDelay(pdMS_TO_TICKS(remaining / 1000));
            bsp_display_lock(0);
        }
        if (!unpack(*work, frame)) break;
        lv_obj_invalidate(logo);
        lv_refr_now(nullptr);
        if (i == 0) bsp_display_brightness_set(brightness_percent);
        ++rendered;
        complete = (i + 1 == kFrames && offset == kLength);
    }

    if (!rendered) bsp_display_brightness_set(brightness_percent);
    if (!complete) ESP_LOGW(kTag, "Incomplete startup animation");
    ESP_LOGI(kTag, "MIE startup: %u/%u frames in %ld ms", rendered, kFrames,
             static_cast<long>((esp_timer_get_time() - start) / 1000));
    bsp_display_unlock();
    return boot;
}

void finish_elma_boot(ElmaBoot *boot)
{
    // Delete the cover and flush the initialized screen in the same locked
    // refresh. Never expose LVGL's default white screen between them.
    if (boot) {
        lv_obj_del(boot->cover);
        lv_img_cache_invalidate_src(&boot->image);
    }
    lv_obj_invalidate(lv_scr_act());
    lv_refr_now(nullptr);
    heap_caps_free(boot);
}

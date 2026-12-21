/*
 * SPDX-FileCopyrightText: 2015-2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdatomic.h>
#include <sys/param.h>
#include "audio_mix.h"
#include <stdbool.h>
#include <math.h>
#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_codec_dev_defaults.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "driver/i2c.h"
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_netif.h"
#include "esp_sleep.h"
#include "lwip/dns.h"

#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "bsp_board_extra.h"
#include "lvgl.h"

static const char *TAG = "bsp_extra_board";

static esp_codec_dev_handle_t play_dev_handle;
static esp_codec_dev_handle_t record_dev_handle;

static bool _is_audio_init = false;
static bool _is_player_init = false;
static atomic_int s_media_volume = CODEC_DEFAULT_VOLUME;
static atomic_int s_system_volume_intensity = CODEC_DEFAULT_VOLUME;
static int s_mic_gain_level = 10;
static bool s_codec_devices_open = false;

typedef struct {
    uint16_t frequency_hz;
    uint16_t duration_ms;
    float amplitude;
} audio_notification_profile_t;

typedef struct {
    SemaphoreHandle_t mutex;
    SemaphoreHandle_t writer;
    uint8_t *mix_buffer;
    size_t mix_buffer_size;
    uint32_t sample_rate;
    uint32_t bits_per_sample;
    i2s_slot_mode_t channel_mode;
    bool notification_active;
    bool notification_direct_task_running;
    uint32_t notification_total_frames;
    uint32_t notification_remaining_frames;
    float notification_phase;
    float notification_phase_step;
    float notification_amplitude;
    int32_t last_media_gain;
    uint32_t mixed_frames;
    uint32_t standalone_frames;
} audio_mix_state_t;

static audio_mix_state_t s_audio_mix_state = {
    .mutex = NULL,
    .mix_buffer = NULL,
    .mix_buffer_size = 0,
    .sample_rate = CODEC_DEFAULT_SAMPLE_RATE,
    .bits_per_sample = CODEC_DEFAULT_BIT_WIDTH,
    .channel_mode = CODEC_DEFAULT_CHANNEL,
    .notification_active = false,
    .notification_direct_task_running = false,
    .notification_total_frames = 0,
    .notification_remaining_frames = 0,
    .notification_phase = 0.0f,
    .notification_phase_step = 0.0f,
    .notification_amplitude = 0.35f,
    .last_media_gain = -1,
};

static audio_player_cb_t audio_idle_callback = NULL;
static void *audio_idle_cb_user_data = NULL;
static char audio_file_path[512];

static void audio_file_path_set(const char *path);
static esp_err_t audio_recover_output_path(void);

#define AUDIO_NOTIFICATION_TASK_STACK_SIZE       (4096)
#define AUDIO_NOTIFICATION_TASK_PRIORITY         (4)
#define AUDIO_NOTIFICATION_CHUNK_FRAMES         (256)
#define AUDIO_WRITE_STALL_WARN_MS               (100)

#define DISPLAY_IDLE_TASK_STACK_SIZE            (4096)
#define DISPLAY_IDLE_TASK_PRIORITY              (1)
#define DISPLAY_IDLE_TASK_PERIOD_MS             (250)
#define DISPLAY_ADAPTIVE_TIMEOUT_MS             (15 * 1000)
#define DISPLAY_ADAPTIVE_TRIGGER_BRIGHTNESS     (80)
#define DISPLAY_ADAPTIVE_DIMMED_BRIGHTNESS      (50)

typedef struct {
    bool initialized;
    bool adaptive_brightness_enabled;
    bool screensaver_enabled;
    bool screen_off_suppressed;
    uint32_t screen_off_timeout_sec;
    uint32_t sleep_timeout_sec;
    int base_brightness_percent;
    int applied_brightness_percent;
} display_idle_state_t;

static display_idle_state_t s_display_idle_state = {
    .initialized = false,
    .adaptive_brightness_enabled = false,
    .screensaver_enabled = false,
    .screen_off_suppressed = false,
    .screen_off_timeout_sec = 0,
    .sleep_timeout_sec = 0,
    .base_brightness_percent = 100,
    .applied_brightness_percent = -1,
};
static bool s_deep_sleep_warning_logged = false;

static int audio_clamp_mic_gain_level(int level)
{
    if (level < 1) {
        return 1;
    }
    if (level > 10) {
        return 10;
    }
    return level;
}

static int audio_mic_gain_level_to_codec_gain(int level)
{
    (void)level;
    return (int)CODEC_DEFAULT_ADC_VOLUME;
}

static bool bsp_extra_dns_server_configured(const ip_addr_t *address)
{
    return (address != NULL) && !ip_addr_isany(address);
}

static BaseType_t create_background_task_prefer_psram(TaskFunction_t task,
                                                      const char *name,
                                                      const uint32_t stack_depth,
                                                      void *arg,
                                                      const UBaseType_t priority,
                                                      TaskHandle_t *task_handle,
                                                      const BaseType_t core_id)
{
    if (xTaskCreatePinnedToCoreWithCaps(task,
                                        name,
                                        stack_depth,
                                        arg,
                                        priority,
                                        task_handle,
                                        core_id,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) {
        ESP_LOGI(TAG, "Started %s with a PSRAM-backed stack", name);
        return pdPASS;
    }

    ESP_LOGW(TAG,
             "Falling back to internal RAM stack for %s. Internal free=%u largest=%u PSRAM free=%u",
             name,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    return xTaskCreatePinnedToCore(task, name, stack_depth, arg, priority, task_handle, core_id);
}

static int audio_clamp_volume(int volume)
{
    if (volume < 0) {
        return 0;
    }
    if (volume > 100) {
        return 100;
    }
    return volume;
}

static audio_notification_profile_t audio_get_notification_profile(bsp_extra_audio_system_sound_t sound)
{
    switch (sound) {
    case BSP_EXTRA_AUDIO_SYSTEM_SOUND_BOOT:
        return (audio_notification_profile_t) {
            .frequency_hz = 784,
            .duration_ms = 220,
            .amplitude = 0.32f,
        };
    case BSP_EXTRA_AUDIO_SYSTEM_SOUND_MESSAGE_SENT:
        return (audio_notification_profile_t) {
            .frequency_hz = 1320,
            .duration_ms = 110,
            .amplitude = 0.30f,
        };
    case BSP_EXTRA_AUDIO_SYSTEM_SOUND_MESSAGE_RECEIVED:
        return (audio_notification_profile_t) {
            .frequency_hz = 988,
            .duration_ms = 180,
            .amplitude = 0.34f,
        };
    case BSP_EXTRA_AUDIO_SYSTEM_SOUND_ALARM_CLOCK:
        return (audio_notification_profile_t) {
            .frequency_hz = 880,
            .duration_ms = 600,
            .amplitude = 0.35f,
        };
    case BSP_EXTRA_AUDIO_SYSTEM_SOUND_TIMER_COMPLETE:
        return (audio_notification_profile_t) {
            .frequency_hz = 1397,
            .duration_ms = 320,
            .amplitude = 0.34f,
        };
    case BSP_EXTRA_AUDIO_SYSTEM_SOUND_UPDATE_AVAILABLE:
        return (audio_notification_profile_t) {
            .frequency_hz = 1175,
            .duration_ms = 220,
            .amplitude = 0.30f,
        };
    case BSP_EXTRA_AUDIO_SYSTEM_SOUND_UPDATE_SUCCESS:
        return (audio_notification_profile_t) {
            .frequency_hz = 1568,
            .duration_ms = 260,
            .amplitude = 0.34f,
        };
    case BSP_EXTRA_AUDIO_SYSTEM_SOUND_SHUTTING_DOWN:
        return (audio_notification_profile_t) {
            .frequency_hz = 494,
            .duration_ms = 320,
            .amplitude = 0.32f,
        };
    case BSP_EXTRA_AUDIO_SYSTEM_SOUND_REBOOTING:
        return (audio_notification_profile_t) {
            .frequency_hz = 659,
            .duration_ms = 220,
            .amplitude = 0.32f,
        };
    case BSP_EXTRA_AUDIO_SYSTEM_SOUND_ERROR:
        return (audio_notification_profile_t) {
            .frequency_hz = 330,
            .duration_ms = 420,
            .amplitude = 0.38f,
        };
    case BSP_EXTRA_AUDIO_SYSTEM_SOUND_TAP:
    default:
        return (audio_notification_profile_t) {
            .frequency_hz = 1046,
            .duration_ms = 180,
            .amplitude = 0.35f,
        };
    }
}

bool bsp_extra_network_has_ip(void)
{
    esp_netif_t *station_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (station_netif == NULL) {
        return false;
    }

    esp_netif_ip_info_t ip_info = {0};
    if (esp_netif_get_ip_info(station_netif, &ip_info) != ESP_OK) {
        return false;
    }

    return ip_info.ip.addr != 0;
}

bool bsp_extra_network_has_dns(void)
{
    if (!bsp_extra_network_has_ip()) {
        return false;
    }

    return bsp_extra_dns_server_configured(dns_getserver(0)) ||
           bsp_extra_dns_server_configured(dns_getserver(1)) ||
           bsp_extra_dns_server_configured(dns_getserver(2));
}

static bool audio_mix_lock(TickType_t timeout)
{
    if (s_audio_mix_state.mutex == NULL) {
        s_audio_mix_state.mutex = xSemaphoreCreateMutex();
        if (s_audio_mix_state.mutex == NULL) {
            return false;
        }
    }

    return xSemaphoreTake(s_audio_mix_state.mutex, timeout) == pdTRUE;
}

static void audio_mix_unlock(void)
{
    if (s_audio_mix_state.mutex != NULL) {
        xSemaphoreGive(s_audio_mix_state.mutex);
    }
}

// The codec curve maps 93 to -3.5 dB. With this board's 3.3 V DAC / 5 V
// amplifier compensation the ES8311 rounds that to 0 dB (REG32 = 0xBF).
// Program this only when opening the output, never for a slider or tap.
#define AUDIO_CODEC_REFERENCE_VOLUME 93

static esp_err_t audio_recover_output_path(void)
{
    uint32_t sample_rate = CODEC_DEFAULT_SAMPLE_RATE;
    uint32_t bits_per_sample = CODEC_DEFAULT_BIT_WIDTH;
    i2s_slot_mode_t channel_mode = CODEC_DEFAULT_CHANNEL;

    if (audio_mix_lock(pdMS_TO_TICKS(1000))) {
        sample_rate = s_audio_mix_state.sample_rate;
        bits_per_sample = s_audio_mix_state.bits_per_sample;
        channel_mode = s_audio_mix_state.channel_mode;
        audio_mix_unlock();
    }

    esp_err_t ret = ESP_OK;
    if (!_is_audio_init || (play_dev_handle == NULL) || (record_dev_handle == NULL)) {
        ret = bsp_extra_codec_deinit();
        if ((ret != ESP_OK) && (ret != ESP_ERR_INVALID_STATE)) {
            ESP_LOGW(TAG, "Failed to deinit codec during output recovery: %s", esp_err_to_name(ret));
        }

        ret = bsp_extra_codec_init();
        if (ret != ESP_OK) {
            return ret;
        }
    }

    ret = bsp_extra_codec_set_fs(sample_rate, bits_per_sample, channel_mode);
    if (ret != ESP_OK) {
        return ret;
    }

    ret = bsp_extra_codec_mute_set(false);
    if (ret != ESP_OK) {
        return ret;
    }

    return esp_codec_dev_set_out_vol(play_dev_handle, AUDIO_CODEC_REFERENCE_VOLUME);
}

static uint8_t *audio_ensure_mix_buffer(size_t len)
{
    if (s_audio_mix_state.mix_buffer_size >= len) {
        return s_audio_mix_state.mix_buffer;
    }

    uint8_t *buffer = (uint8_t *)heap_caps_realloc(s_audio_mix_state.mix_buffer, len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buffer == NULL) {
        buffer = (uint8_t *)heap_caps_realloc(s_audio_mix_state.mix_buffer, len, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (buffer == NULL) {
        return NULL;
    }

    s_audio_mix_state.mix_buffer = buffer;
    s_audio_mix_state.mix_buffer_size = len;
    return s_audio_mix_state.mix_buffer;
}

static inline int16_t audio_generate_notification_sample(uint32_t total_frames,
                                                         uint32_t *remaining_frames,
                                                         float *phase,
                                                         float phase_step,
                                                         float amplitude)
{
    if ((remaining_frames == NULL) || (phase == NULL) || (*remaining_frames == 0) || (total_frames == 0)) {
        return 0;
    }

    const float envelope = (float)(*remaining_frames) / (float)total_frames;
    const float sample = sinf(*phase) * envelope * amplitude * (float)INT16_MAX;

    *phase += phase_step;
    if (*phase >= (2.0f * (float)M_PI)) {
        *phase -= (2.0f * (float)M_PI);
    }

    (*remaining_frames)--;
    return (int16_t)sample;
}

static esp_err_t audio_player_clock_set(uint32_t rate, uint32_t bits_cfg, i2s_slot_mode_t ch)
{
    // TX and RX share an I2S clock. Compare against the last applied format.
    return bsp_extra_codec_set_fs(rate, bits_cfg, ch);
}

// Both paths use the same scratch buffer and hardware gain. The writer mutex
// serializes the sole I2S sink. The UI never waits on I2S to change a slider
// or start another tone.
static esp_err_t audio_write_pcm(void *buffer, size_t len, size_t *written, uint32_t timeout_ms);

static void audio_render_locked(const uint8_t *input, uint8_t *output, size_t frames,
                                unsigned channels, unsigned bits)
{
    audio_mix_state_t *mix = &s_audio_mix_state;
    const int32_t media = audio_media_gain(s_media_volume);
    const int32_t system = audio_system_gain(s_system_volume_intensity);
    // Smooth a live slider movement over up to 5 ms. Mute is immediate.
    int32_t gain = mix->last_media_gain;
    const int32_t ramp = (input && media && gain >= 0 && gain != media)
                             ? (int32_t)MIN(frames, mix->sample_rate / 200U) : 0;
    if (input) mix->last_media_gain = media;
    const unsigned width = bits / 8;
    for (size_t frame = 0; frame < frames; ++frame) {
        if (frame < (size_t)ramp) {
            gain += (media - gain) / (ramp - (int32_t)frame);
        } else {
            gain = media;
        }
        int16_t tone = 0;
        if (mix->notification_remaining_frames) {
            tone = audio_generate_notification_sample(mix->notification_total_frames,
                                                       &mix->notification_remaining_frames,
                                                       &mix->notification_phase,
                                                       mix->notification_phase_step,
                                                       mix->notification_amplitude);
            if (input) ++mix->mixed_frames;
            else ++mix->standalone_frames;
        }
        for (unsigned ch = 0; ch < channels; ++ch) {
            // The player, recorder and emulator provide signed little-endian
            // PCM. Packed 24-bit samples may be unaligned.
            int32_t sample = 0;
            if (input) {
                sample = audio_load_pcm(input, bits);
                input += width;
            }
            const int32_t value = audio_mix_sample(sample, tone, bits, gain, system);
            audio_store_pcm(output, bits, value);
            output += width;
        }
    }
    mix->notification_active = mix->notification_remaining_frames != 0;
}

// NULL input is reserved for the idle/paused notification task. Consume
// samples before releasing the mixer lock so a tap during a blocking write
// can never be overwritten by the previous tone's completion.
static esp_err_t audio_write_mixed(const uint8_t *input, size_t len, size_t *written, uint32_t timeout_ms)
{
    if (written) *written = 0;
    audio_mix_state_t *mix = &s_audio_mix_state;
    if (!mix->writer) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(mix->writer, pdMS_TO_TICKS(1000)) != pdTRUE) return ESP_ERR_TIMEOUT;

    esp_err_t ret = ESP_OK;
    size_t sent = 0;
    do {
        if (!audio_mix_lock(pdMS_TO_TICKS(1000))) {
            ret = ESP_ERR_TIMEOUT;
            break;
        }
        const unsigned bits = mix->bits_per_sample;
        const unsigned channels = mix->channel_mode == I2S_SLOT_MODE_MONO ? 1 : 2;
        const unsigned stride = channels * (bits / 8);
        if ((bits != 16 && bits != 24 && bits != 32) || (input && len % stride)) {
            audio_mix_unlock();
            ret = ESP_ERR_INVALID_ARG;
            break;
        }
        size_t frames;
        if (input) {
            frames = MIN((len - sent) / stride, 1152U);
        } else {
            if (!mix->notification_active || audio_player_get_state() == AUDIO_PLAYER_STATE_PLAYING) {
                audio_mix_unlock();
                break;
            }
            frames = MIN(mix->notification_remaining_frames, AUDIO_NOTIFICATION_CHUNK_FRAMES);
        }
        const size_t bytes = frames * stride;
        uint8_t *buf = audio_ensure_mix_buffer(bytes);
        if (!buf) {
            audio_mix_unlock();
            ret = ESP_ERR_NO_MEM;
            break;
        }
        audio_render_locked(input ? input + sent : NULL, buf, frames, channels, bits);
        audio_mix_unlock();

        ret = audio_write_pcm(buf, bytes, NULL, timeout_ms);
        if (ret != ESP_OK) break;
        sent += bytes;
    } while (input && sent < len);
    xSemaphoreGive(mix->writer);
    if (written) *written = sent;
    return ret;
}

esp_err_t bsp_extra_i2s_write(void *audio_buffer, size_t len, size_t *bytes_written, uint32_t timeout_ms)
{
    if (!audio_buffer || !len) {
        if (bytes_written) *bytes_written = 0;
        return len ? ESP_ERR_INVALID_ARG : ESP_OK;
    }
    return audio_write_mixed(audio_buffer, len, bytes_written, timeout_ms);
}

static void audio_notification_output_task(void *arg)
{
    (void)arg;
    for (;;) {
        size_t written = 0;
        const esp_err_t ret = audio_write_mixed(NULL, 0, &written, 1000);
        // Recheck under lock in case another tap arrived during the last write.
        if (!audio_mix_lock(portMAX_DELAY)) break;
        const bool done = ret != ESP_OK || !s_audio_mix_state.notification_active ||
                          audio_player_get_state() == AUDIO_PLAYER_STATE_PLAYING;
        if (done) {
            s_audio_mix_state.notification_direct_task_running = false;
            if (ret != ESP_OK) {
                s_audio_mix_state.notification_active = false;
                s_audio_mix_state.notification_remaining_frames = 0;
            }
        }
        audio_mix_unlock();
        if (done) break;
    }
    vTaskDelete(NULL);
}

static esp_err_t audio_mute_function(AUDIO_PLAYER_MUTE_SETTING setting)
{
    return bsp_extra_codec_mute_set(setting == AUDIO_PLAYER_MUTE);
}

static void audio_callback(audio_player_cb_ctx_t *ctx)
{
    if ((ctx != NULL) &&
        ((ctx->audio_event == AUDIO_PLAYER_CALLBACK_EVENT_IDLE) ||
         (ctx->audio_event == AUDIO_PLAYER_CALLBACK_EVENT_ERROR) ||
         (ctx->audio_event == AUDIO_PLAYER_CALLBACK_EVENT_UNKNOWN_FILE_TYPE) ||
         (ctx->audio_event == AUDIO_PLAYER_CALLBACK_EVENT_SHUTDOWN))) {
        audio_file_path_set(NULL);

        if (audio_mix_lock(pdMS_TO_TICKS(1000))) {
            s_audio_mix_state.notification_active = false;
            s_audio_mix_state.notification_remaining_frames = 0;
            s_audio_mix_state.last_media_gain = -1;
            audio_mix_unlock();
        }

        if (bsp_extra_codec_init() == ESP_OK) {
            if (bsp_extra_codec_set_fs(CODEC_DEFAULT_SAMPLE_RATE,
                                       CODEC_DEFAULT_BIT_WIDTH,
                                       CODEC_DEFAULT_CHANNEL) != ESP_OK) {
                ESP_LOGW(TAG, "Failed to restore default playback format after player event %d", (int)ctx->audio_event);
            }
            if (bsp_extra_codec_mute_set(false) != ESP_OK) {
                ESP_LOGW(TAG, "Failed to unmute codec after player event %d", (int)ctx->audio_event);
            }
        } else {
            ESP_LOGW(TAG, "Failed to reinitialize codec after player event %d", (int)ctx->audio_event);
        }
    }

    if (audio_idle_callback) {
        ctx->user_ctx = audio_idle_cb_user_data;
        audio_idle_callback(ctx);
    }
}

static void audio_file_path_set(const char *path)
{
    if (path == NULL) {
        audio_file_path[0] = '\0';
        return;
    }

    snprintf(audio_file_path, sizeof(audio_file_path), "%s", path);
}

static int clamp_display_brightness_percent(int brightness_percent)
{
    if (brightness_percent > 100) {
        return 100;
    }
    if (brightness_percent < 0) {
        return 0;
    }
    return brightness_percent;
}

static int display_idle_get_target_brightness(uint32_t inactive_time_ms)
{
    int target_brightness = s_display_idle_state.base_brightness_percent;

    if (!s_display_idle_state.screen_off_suppressed &&
        (s_display_idle_state.screen_off_timeout_sec > 0) &&
        (inactive_time_ms >= (s_display_idle_state.screen_off_timeout_sec * 1000U))) {
        return 0;
    }

    if (s_display_idle_state.adaptive_brightness_enabled &&
        (s_display_idle_state.base_brightness_percent > DISPLAY_ADAPTIVE_TRIGGER_BRIGHTNESS) &&
        (inactive_time_ms >= DISPLAY_ADAPTIVE_TIMEOUT_MS)) {
        target_brightness = DISPLAY_ADAPTIVE_DIMMED_BRIGHTNESS;
    }

    return target_brightness;
}

static void display_idle_task(void *arg)
{
    (void)arg;

    for (;;) {
        lv_disp_t *display = NULL;
        uint32_t inactive_time_ms = 0;
        bool should_enter_deep_sleep = false;

        if (bsp_display_lock(DISPLAY_IDLE_TASK_PERIOD_MS)) {
            display = lv_disp_get_default();
            if (display != NULL) {
                inactive_time_ms = lv_disp_get_inactive_time(display);
                const int target_brightness = display_idle_get_target_brightness(inactive_time_ms);
                if (target_brightness != s_display_idle_state.applied_brightness_percent) {
                    if (bsp_display_brightness_set(target_brightness) == ESP_OK) {
                        s_display_idle_state.applied_brightness_percent = target_brightness;
                    } else {
                        ESP_LOGW(TAG, "Failed to apply idle brightness target: %d", target_brightness);
                    }
                }

                should_enter_deep_sleep = (s_display_idle_state.sleep_timeout_sec > 0) &&
                                          (inactive_time_ms >= (s_display_idle_state.sleep_timeout_sec * 1000U));
            }
            bsp_display_unlock();
        }

        if (should_enter_deep_sleep) {
            if (!s_deep_sleep_warning_logged) {
                ESP_LOGW(TAG, "Entering deep sleep without a dedicated wake GPIO; wake requires reset or power cycle");
                s_deep_sleep_warning_logged = true;
            }
            ESP_LOGI(TAG, "Entering deep sleep after %lu seconds of inactivity",
                     (unsigned long)s_display_idle_state.sleep_timeout_sec);
            bsp_display_backlight_off();
            esp_deep_sleep_start();
        }

        vTaskDelay(pdMS_TO_TICKS(DISPLAY_IDLE_TASK_PERIOD_MS));
    }
}

esp_err_t bsp_extra_i2s_read(void *audio_buffer, size_t len, size_t *bytes_read, uint32_t timeout_ms)
{
    esp_err_t ret = esp_codec_dev_read(record_dev_handle, audio_buffer, len);
    if (ret == ESP_OK) {
        if (bytes_read) {
            *bytes_read = len;
        }
    } else {
        if (bytes_read) {
            *bytes_read = 0;
        }
    }
    return ret;
}

static esp_err_t audio_write_pcm(void *audio_buffer, size_t len, size_t *bytes_written, uint32_t timeout_ms)
{
    const uint32_t start_ms = esp_log_timestamp();
    esp_err_t ret = esp_codec_dev_write(play_dev_handle, audio_buffer, len);
    const uint32_t elapsed_ms = esp_log_timestamp() - start_ms;
    if (ret == ESP_OK) {
        if (bytes_written) {
            *bytes_written = len;
        }
        if (elapsed_ms >= AUDIO_WRITE_STALL_WARN_MS) {
            ESP_LOGW(TAG,
                     "Audio output write stalled for %u ms (len=%u timeout=%u notif=%d)",
                     (unsigned)elapsed_ms,
                     (unsigned)len,
                     (unsigned)timeout_ms,
                     s_audio_mix_state.notification_active ? 1 : 0);
        }
    } else {
        if (bytes_written) {
            *bytes_written = 0;
        }
        ESP_LOGW(TAG,
                 "Audio output write failed after %u ms: %s (len=%u timeout=%u notif=%d)",
                 (unsigned)elapsed_ms,
                 esp_err_to_name(ret),
                 (unsigned)len,
                 (unsigned)timeout_ms,
                 s_audio_mix_state.notification_active ? 1 : 0);

        const esp_err_t recover_ret = audio_recover_output_path();
        if (recover_ret == ESP_OK) {
            ret = esp_codec_dev_write(play_dev_handle, audio_buffer, len);
            if (ret == ESP_OK) {
                if (bytes_written) {
                    *bytes_written = len;
                }
                ESP_LOGI(TAG, "Recovered audio output path after write failure");
            } else {
                ESP_LOGW(TAG, "Audio output retry failed after recovery: %s", esp_err_to_name(ret));
            }
        } else {
            ESP_LOGW(TAG, "Audio output recovery failed: %s", esp_err_to_name(recover_ret));
        }
    }
    return ret;
}

esp_err_t bsp_extra_codec_set_fs(uint32_t rate, uint32_t bits_cfg, i2s_slot_mode_t ch)
{
    bool format_unchanged = false;
    if (audio_mix_lock(pdMS_TO_TICKS(1000))) {
        format_unchanged = (s_audio_mix_state.sample_rate == rate) &&
                           (s_audio_mix_state.bits_per_sample == bits_cfg) &&
                           (s_audio_mix_state.channel_mode == ch);
        audio_mix_unlock();
    }

    if (format_unchanged && s_codec_devices_open) {
        ESP_LOGI(TAG,
                 "Skipping codec reconfigure for unchanged format rate=%" PRId32 " bits=%" PRId32 " ch=%d",
                 rate,
                 bits_cfg,
                 (int)ch);
        return ESP_OK;
    }

    esp_err_t ret = ESP_OK;
    ESP_LOGI(TAG,"rate = %" PRId32 "bits_cfg = %" PRId32, rate,bits_cfg);

    esp_codec_dev_sample_info_t fs = {
        .sample_rate = rate,
        .channel = ch,
        .bits_per_sample = bits_cfg,
    };

    if (play_dev_handle) {
        ret = esp_codec_dev_close(play_dev_handle);
    }
    if (record_dev_handle) {
        ret |= esp_codec_dev_close(record_dev_handle);
    }

    if (play_dev_handle) {
        ret |= esp_codec_dev_open(play_dev_handle, &fs);
    }
    if (record_dev_handle) {
        ret |= esp_codec_dev_open(record_dev_handle, &fs);
    }

    if ((ret == ESP_OK) && (record_dev_handle != NULL)) {
        ret |= esp_codec_dev_set_in_gain(record_dev_handle, audio_mic_gain_level_to_codec_gain(s_mic_gain_level));
    }

    if (ret == ESP_OK) {
        if (!audio_mix_lock(pdMS_TO_TICKS(1000))) {
            s_codec_devices_open = false;
            return ESP_ERR_TIMEOUT;
        }
        s_audio_mix_state.sample_rate = rate;
        s_audio_mix_state.bits_per_sample = bits_cfg;
        s_audio_mix_state.channel_mode = ch;
        s_audio_mix_state.last_media_gain = -1;
        audio_mix_unlock();
    }
    if (ret == ESP_OK && play_dev_handle) {
        ret = esp_codec_dev_set_out_vol(play_dev_handle, AUDIO_CODEC_REFERENCE_VOLUME);
    }
    s_codec_devices_open = (ret == ESP_OK);

    ESP_LOGI(TAG,"ret = 0x%x , %s",ret,strerror(ret));
    return ret;
}

esp_err_t bsp_extra_codec_set_fs_play(uint32_t rate, uint32_t bits_cfg, i2s_slot_mode_t ch)
{
    bool format_unchanged = false;
    if (audio_mix_lock(pdMS_TO_TICKS(1000))) {
        format_unchanged = (s_audio_mix_state.sample_rate == rate) &&
                           (s_audio_mix_state.bits_per_sample == bits_cfg) &&
                           (s_audio_mix_state.channel_mode == ch);
        audio_mix_unlock();
    }

    if (format_unchanged && s_codec_devices_open) {
        ESP_LOGI(TAG,
                 "Skipping play codec reconfigure for unchanged format rate=%" PRId32 " bits=%" PRId32 " ch=%d",
                 rate,
                 bits_cfg,
                 (int)ch);
        return ESP_OK;
    }

    esp_err_t ret = ESP_OK;
    ESP_LOGI(TAG,"rate = %" PRId32 "bits_cfg = %" PRId32, rate,bits_cfg);

    esp_codec_dev_sample_info_t fs = {
        .sample_rate = rate,
        .channel = ch,
        .bits_per_sample = bits_cfg,
    };

    if (play_dev_handle) {
        ret = esp_codec_dev_close(play_dev_handle);
    }

    if (play_dev_handle) {
        ret |= esp_codec_dev_open(play_dev_handle, &fs);
    }

    if (ret == ESP_OK && audio_mix_lock(pdMS_TO_TICKS(1000))) {
        s_audio_mix_state.sample_rate = rate;
        s_audio_mix_state.bits_per_sample = bits_cfg;
        s_audio_mix_state.channel_mode = ch;
        audio_mix_unlock();
    }

    if (ret == ESP_OK && play_dev_handle) {
        ret = esp_codec_dev_set_out_vol(play_dev_handle, AUDIO_CODEC_REFERENCE_VOLUME);
    }
    s_codec_devices_open = (ret == ESP_OK);

    ESP_LOGI(TAG,"ret = 0x%x , %s",ret,strerror(ret));
    return ret;
}

esp_err_t bsp_extra_codec_volume_set(int volume, int *volume_set)
{
    ESP_RETURN_ON_ERROR(bsp_extra_audio_media_volume_set(volume), TAG, "Set media volume failed");

    if (volume_set != NULL) {
        *volume_set = s_media_volume;
    }

    ESP_LOGI(TAG, "Setting volume: %d", s_media_volume);

    return ESP_OK;
}

esp_err_t bsp_extra_audio_media_volume_set(int volume)
{
    s_media_volume = audio_clamp_volume(volume);
    return ESP_OK;
}

int bsp_extra_audio_media_volume_get(void)
{
    return s_media_volume;
}

esp_err_t bsp_extra_audio_system_volume_set(int volume)
{
    s_system_volume_intensity = audio_clamp_volume(volume);
    return ESP_OK;
}

void bsp_extra_audio_print_status(void)
{
    if (!audio_mix_lock(pdMS_TO_TICKS(1000))) return;
    const int media = s_media_volume;
    const int system = s_system_volume_intensity;
    const uint32_t mixed = s_audio_mix_state.mixed_frames;
    const uint32_t standalone = s_audio_mix_state.standalone_frames;
    const int32_t gain = s_audio_mix_state.last_media_gain;
    int codec = -1;
    if (s_codec_devices_open && play_dev_handle) esp_codec_dev_get_out_vol(play_dev_handle, &codec);
    audio_mix_unlock();
    printf("[audio] media=%d system=%d codec=%d media_q15=%ld system_q15=%ld mixed=%lu standalone=%lu\r\n",
           media, system, codec, (long)gain, (long)audio_system_gain(system),
           (unsigned long)mixed, (unsigned long)standalone);
}

int bsp_extra_audio_system_volume_get(void)
{
    return s_system_volume_intensity;
}

esp_err_t bsp_extra_audio_mic_gain_set_level(int level)
{
    s_mic_gain_level = audio_clamp_mic_gain_level(level);

    if (record_dev_handle == NULL) {
        return ESP_OK;
    }

    return bsp_extra_codec_in_gain_set(audio_mic_gain_level_to_codec_gain(s_mic_gain_level));
}

int bsp_extra_audio_mic_gain_get_level(void)
{
    return s_mic_gain_level;
}

esp_err_t bsp_extra_audio_play_system_sound(bsp_extra_audio_system_sound_t sound)
{
    if (!s_system_volume_intensity) return ESP_OK;
    const audio_notification_profile_t profile = audio_get_notification_profile(sound);
    if (audio_player_get_state() != AUDIO_PLAYER_STATE_PLAYING) {
        ESP_RETURN_ON_ERROR(bsp_extra_codec_init(), TAG, "speaker codec init failed");
        // Reuse an open format, including paused or non-player PCM. Changing
        // the I2S clock for a tap would corrupt the next media buffer.
        if (!s_codec_devices_open) {
            ESP_RETURN_ON_ERROR(bsp_extra_codec_set_fs_play(CODEC_DEFAULT_SAMPLE_RATE, CODEC_DEFAULT_BIT_WIDTH,
                                                            CODEC_DEFAULT_CHANNEL),
                                TAG, "Failed to prepare codec output path for notification");
        }
        ESP_RETURN_ON_ERROR(bsp_extra_codec_mute_set(false), TAG, "Failed to unmute codec output");
    }

    if (!audio_mix_lock(pdMS_TO_TICKS(1000))) {
        return ESP_ERR_TIMEOUT;
    }

    const bool media_playing = audio_player_get_state() == AUDIO_PLAYER_STATE_PLAYING;
    const uint32_t notification_rate = s_audio_mix_state.sample_rate;
    s_audio_mix_state.notification_total_frames = (notification_rate * (uint32_t)profile.duration_ms) / 1000U;
    s_audio_mix_state.notification_remaining_frames = s_audio_mix_state.notification_total_frames;
    s_audio_mix_state.notification_phase = 0.0f;
    s_audio_mix_state.notification_phase_step = (2.0f * (float)M_PI * (float)profile.frequency_hz) /
                                               (float)notification_rate;
    s_audio_mix_state.notification_amplitude = profile.amplitude;
    s_audio_mix_state.notification_active = s_audio_mix_state.notification_remaining_frames > 0;

    const bool start_direct_task = !media_playing &&
                                   !s_audio_mix_state.notification_direct_task_running;
    if (start_direct_task) {
        s_audio_mix_state.notification_direct_task_running = true;
    }

    audio_mix_unlock();

    if (start_direct_task) {
        if (xTaskCreatePinnedToCore(audio_notification_output_task,
                                    "audio_notify",
                                    AUDIO_NOTIFICATION_TASK_STACK_SIZE,
                                    NULL,
                                    AUDIO_NOTIFICATION_TASK_PRIORITY,
                                    NULL,
                                    1) != pdPASS) {
            if (audio_mix_lock(pdMS_TO_TICKS(1000))) {
                s_audio_mix_state.notification_direct_task_running = false;
                s_audio_mix_state.notification_active = false;
                s_audio_mix_state.notification_remaining_frames = 0;
                audio_mix_unlock();
            }
            return ESP_ERR_NO_MEM;
        }
    }

    return ESP_OK;
}

int bsp_extra_codec_volume_get(void)
{
    return s_media_volume;
}

esp_err_t bsp_extra_codec_mute_set(bool enable)
{
    esp_err_t ret = ESP_OK;
    ret = esp_codec_dev_set_out_mute(play_dev_handle, enable);
    return ret;
}

esp_err_t bsp_extra_codec_dev_stop(void)
{
    esp_err_t ret = ESP_OK;

    if (play_dev_handle) {
        ret = esp_codec_dev_close(play_dev_handle);
    }

    if (record_dev_handle) {
        ret = esp_codec_dev_close(record_dev_handle);
    }
    s_codec_devices_open = false;
    return ret;
}

esp_err_t bsp_extra_codec_dev_resume(void)
{
    return bsp_extra_codec_set_fs(CODEC_DEFAULT_SAMPLE_RATE, CODEC_DEFAULT_BIT_WIDTH, CODEC_DEFAULT_CHANNEL);
}

esp_err_t bsp_extra_codec_in_gain_set(int gain)
{
    if (!record_dev_handle) {
        return ESP_ERR_INVALID_STATE;
    }

    return esp_codec_dev_set_in_gain(record_dev_handle, gain);
}

esp_err_t bsp_extra_codec_init()
{
    if (_is_audio_init) {
        return ESP_OK;
    }

    if (!s_audio_mix_state.writer) s_audio_mix_state.writer = xSemaphoreCreateMutex();
    if (!s_audio_mix_state.writer) return ESP_ERR_NO_MEM;
    play_dev_handle = bsp_audio_codec_speaker_init();
    ESP_RETURN_ON_FALSE(play_dev_handle != NULL, ESP_ERR_NO_MEM, TAG, "speaker codec init failed");

    record_dev_handle = bsp_audio_codec_microphone_init();
    if (record_dev_handle == NULL) {
        esp_codec_dev_close(play_dev_handle);
        play_dev_handle = NULL;
        return ESP_ERR_NO_MEM;
    }

    ESP_RETURN_ON_ERROR(bsp_extra_codec_set_fs(CODEC_DEFAULT_SAMPLE_RATE,
                                               CODEC_DEFAULT_BIT_WIDTH,
                                               CODEC_DEFAULT_CHANNEL),
                        TAG,
                        "Failed to set default codec sample format");

    ESP_RETURN_ON_ERROR(bsp_extra_audio_mic_gain_set_level(s_mic_gain_level), TAG, "Failed to set default mic gain");

    _is_audio_init = true;

    return ESP_OK;
}

esp_err_t bsp_extra_codec_deinit()
{
    esp_err_t ret = bsp_extra_codec_dev_stop();

    if (play_dev_handle != NULL) {
        esp_codec_dev_delete(play_dev_handle);
        play_dev_handle = NULL;
    }
    if (record_dev_handle != NULL) {
        esp_codec_dev_delete(record_dev_handle);
        record_dev_handle = NULL;
    }

    bsp_audio_deinit();
    _is_audio_init = false;
    s_codec_devices_open = false;

    return ret;
}

esp_err_t bsp_extra_player_init(void)
{
    if (_is_player_init) {
        return ESP_OK;
    }

    audio_player_config_t config = {
        .mute_fn = audio_mute_function,
        .write_fn = bsp_extra_i2s_write,
        .clk_set_fn = audio_player_clock_set,
        .priority = 5,
        .coreID = 1,
    };
    ESP_RETURN_ON_ERROR(audio_player_new(config), TAG, "audio_player_init failed");
    audio_player_callback_register(audio_callback, NULL);

    _is_player_init = true;

    return ESP_OK;
}

esp_err_t bsp_extra_player_del(void)
{
    _is_player_init = false;

    ESP_RETURN_ON_ERROR(audio_player_delete(), TAG, "audio_player_delete failed");

    return ESP_OK;
}

esp_err_t bsp_extra_file_instance_init(const char *path, file_iterator_instance_t **ret_instance)
{
    ESP_RETURN_ON_FALSE(path, ESP_FAIL, TAG, "path is NULL");
    ESP_RETURN_ON_FALSE(ret_instance, ESP_FAIL, TAG, "ret_instance is NULL");

    file_iterator_instance_t *file_iterator = file_iterator_new(path);
    ESP_RETURN_ON_FALSE(file_iterator, ESP_FAIL, TAG, "file_iterator_new failed, %s", path);

    *ret_instance = file_iterator;

    return ESP_OK;
}

esp_err_t bsp_extra_player_play_index(file_iterator_instance_t *instance, int index)
{
    ESP_RETURN_ON_FALSE(instance, ESP_FAIL, TAG, "instance is NULL");

    ESP_LOGI(TAG, "play_index(%d)", index);
    char filename[128];
    int retval = file_iterator_get_full_path_from_index(instance, index, filename, sizeof(filename));
    ESP_RETURN_ON_FALSE(retval != 0, ESP_FAIL, TAG, "file_iterator_get_full_path_from_index failed");

    return bsp_extra_player_play_file(filename);
}

esp_err_t bsp_extra_player_play_file(const char *file_path)
{
    ESP_LOGI(TAG, "opening file '%s'", file_path);
    FILE *fp = fopen(file_path, "rb");
    ESP_RETURN_ON_FALSE(fp, ESP_FAIL, TAG, "unable to open file");

    ESP_LOGI(TAG, "Playing '%s'", file_path);
    const esp_err_t ret = audio_player_play_file(fp, file_path);
    if (ret != ESP_OK) {
        // Ownership transfers to the player only after a successful enqueue.
        fclose(fp);
        ESP_LOGE(TAG, "audio_player_play_file failed: %s", esp_err_to_name(ret));
        return ret;
    }

    audio_file_path_set(file_path);

    return ESP_OK;
}

esp_err_t bsp_extra_player_stop(void)
{
    esp_err_t ret = audio_player_stop();

    if (audio_mix_lock(pdMS_TO_TICKS(1000))) {
        s_audio_mix_state.notification_active = false;
        s_audio_mix_state.notification_remaining_frames = 0;
        s_audio_mix_state.notification_total_frames = 0;
        audio_mix_unlock();
    }

    audio_file_path_set(NULL);
    return ret;
}

void bsp_extra_player_register_callback(audio_player_cb_t cb, void *user_data)
{
    audio_idle_callback = cb;
    audio_idle_cb_user_data = user_data;
}

bool bsp_extra_player_is_playing_by_path(const char *file_path)
{
    return (strcmp(audio_file_path, file_path) == 0);
}

bool bsp_extra_player_is_playing_by_index(file_iterator_instance_t *instance, int index)
{
    return (index == file_iterator_get_index(instance));
}

bool bsp_extra_player_is_active(void)
{
    if (audio_player_get_state() == AUDIO_PLAYER_STATE_PLAYING) {
        return true;
    }

    bool notification_active = false;
    if (audio_mix_lock(pdMS_TO_TICKS(20))) {
        notification_active = s_audio_mix_state.notification_active;
        audio_mix_unlock();
    }

    return notification_active;
}

esp_err_t bsp_extra_display_idle_init(void)
{
    if (s_display_idle_state.initialized) {
        return ESP_OK;
    }

    s_display_idle_state.base_brightness_percent = clamp_display_brightness_percent(s_display_idle_state.base_brightness_percent);

    BaseType_t ret = create_background_task_prefer_psram(display_idle_task,
                                                         "display_idle",
                                                         DISPLAY_IDLE_TASK_STACK_SIZE,
                                                         NULL,
                                                         DISPLAY_IDLE_TASK_PRIORITY,
                                                         NULL,
                                                         1);
    if (ret != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    s_display_idle_state.initialized = true;
    return ESP_OK;
}

void bsp_extra_display_idle_set_base_brightness(int brightness_percent)
{
    s_display_idle_state.base_brightness_percent = clamp_display_brightness_percent(brightness_percent);

    if (!s_display_idle_state.adaptive_brightness_enabled ||
        (s_display_idle_state.base_brightness_percent <= DISPLAY_ADAPTIVE_TRIGGER_BRIGHTNESS)) {
        s_display_idle_state.applied_brightness_percent = -1;
    }

    return;
}

esp_err_t bsp_extra_audio_play_system_notification(void)
{
    return bsp_extra_audio_play_system_sound(BSP_EXTRA_AUDIO_SYSTEM_SOUND_TAP);
}

void bsp_extra_display_idle_configure(bool adaptive_brightness_enabled, bool screensaver_enabled,
                                      uint32_t screen_off_timeout_sec, uint32_t sleep_timeout_sec)
{
    s_display_idle_state.adaptive_brightness_enabled = adaptive_brightness_enabled;
    s_display_idle_state.screensaver_enabled = screensaver_enabled;
    s_display_idle_state.screen_off_timeout_sec = screen_off_timeout_sec;
    s_display_idle_state.sleep_timeout_sec = sleep_timeout_sec;
    s_display_idle_state.applied_brightness_percent = -1;
}

void bsp_extra_display_idle_set_screen_off_suppressed(bool suppressed)
{
    s_display_idle_state.screen_off_suppressed = suppressed;
    s_display_idle_state.applied_brightness_percent = -1;
}

void bsp_extra_display_idle_notify_activity(void)
{
    if (bsp_display_lock(DISPLAY_IDLE_TASK_PERIOD_MS)) {
        lv_disp_t *display = lv_disp_get_default();
        if (display != NULL) {
            lv_disp_trig_activity(display);
            s_deep_sleep_warning_logged = false;

            const int target_brightness = display_idle_get_target_brightness(0);
            if (target_brightness != s_display_idle_state.applied_brightness_percent) {
                if (bsp_display_brightness_set(target_brightness) == ESP_OK) {
                    s_display_idle_state.applied_brightness_percent = target_brightness;
                } else {
                    ESP_LOGW(TAG, "Failed to restore brightness after activity: %d", target_brightness);
                }
            }
        }
        bsp_display_unlock();
    }
}
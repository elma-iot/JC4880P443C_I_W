/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sdkconfig.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_spiffs.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_ldo_regulator.h"
#include "esp_vfs_fat.h"
#include "diskio_impl.h"
#include "sdmmc_cmd.h"
#include "usb/usb_host.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"


#if CONFIG_BSP_LCD_TYPE_1024_600
#include "esp_lcd_ek79007.h"
#include "esp_lcd_st7701.h"
#else
#include "esp_lcd_ili9881c.h"
#endif

#include "bsp/esp32_p4_function_ev_board.h"
#include "bsp/display.h"
#include "bsp/touch.h"
#include "esp_lcd_touch_gt911.h"
#include "bsp_err_check.h"
#include "esp_codec_dev_defaults.h"
#include "lvgl.h"

static const char *TAG = "ESP32_P4_EV";

#if (BSP_CONFIG_NO_GRAPHIC_LIB == 0)
static lv_indev_t *disp_indev = NULL;
static esp_lcd_touch_handle_t disp_touch = NULL;

typedef struct {
    bool swap_xy;
    bool mirror_x;
    bool mirror_y;
} bsp_rotation_flags_t;

static const bsp_rotation_flags_t s_default_display_rotation = {
    .swap_xy = true,
    .mirror_x = false,
    .mirror_y = false,
};
static const bsp_rotation_flags_t s_default_touch_rotation = {
    .swap_xy = false,
    .mirror_x = false,
    .mirror_y = false,
};
static bsp_rotation_flags_t s_startup_display_rotation = {
    .swap_xy = true,
    .mirror_x = false,
    .mirror_y = false,
};
static bsp_rotation_flags_t s_startup_touch_rotation = {
    .swap_xy = false,
    .mirror_x = false,
    .mirror_y = false,
};

static bsp_rotation_flags_t bsp_rotation_flags_from_base(const bsp_rotation_flags_t *base, lv_disp_rotation_t rotation)
{
    bsp_rotation_flags_t result = *base;

    switch (rotation) {
    case LV_DISP_ROT_90:
        result.swap_xy = !base->swap_xy;
        if (base->swap_xy) {
            result.mirror_x = !base->mirror_x;
            result.mirror_y = base->mirror_y;
        } else {
            result.mirror_x = base->mirror_x;
            result.mirror_y = !base->mirror_y;
        }
        break;
    case LV_DISP_ROT_180:
        result.swap_xy = base->swap_xy;
        result.mirror_x = !base->mirror_x;
        result.mirror_y = !base->mirror_y;
        break;
    case LV_DISP_ROT_270:
        result.swap_xy = !base->swap_xy;
        if (base->swap_xy) {
            result.mirror_x = base->mirror_x;
            result.mirror_y = !base->mirror_y;
        } else {
            result.mirror_x = !base->mirror_x;
            result.mirror_y = base->mirror_y;
        }
        break;
    case LV_DISP_ROT_NONE:
    default:
        break;
    }

    return result;
}
#endif // (BSP_CONFIG_NO_GRAPHIC_LIB == 0)

sdmmc_card_t *bsp_sdcard = NULL;    // Global uSD card handler
static sd_pwr_ctrl_handle_t s_sd_pwr_ctrl_handle = NULL;
static bool s_sdcard_mounted = false;
static bool i2c_initialized = false;
static TaskHandle_t usb_host_task;  // USB Host Library task
#if (ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 3, 0))
static i2c_master_bus_handle_t i2c_handle = NULL;  // I2C Handle
#endif
static i2s_chan_handle_t i2s_tx_chan = NULL;
static i2s_chan_handle_t i2s_rx_chan = NULL;
static const audio_codec_data_if_t *i2s_data_if = NULL;  /* Codec data interface */
static const audio_codec_gpio_if_t *speaker_gpio_if = NULL;
static const audio_codec_ctrl_if_t *speaker_ctrl_if = NULL;
static const audio_codec_if_t *speaker_codec_if = NULL;
static const audio_codec_gpio_if_t *microphone_gpio_if = NULL;
static const audio_codec_ctrl_if_t *microphone_ctrl_if = NULL;
static const audio_codec_if_t *microphone_codec_if = NULL;

static void bsp_audio_release_channels(void)
{
    if (i2s_tx_chan != NULL) {
        i2s_channel_disable(i2s_tx_chan);
        i2s_del_channel(i2s_tx_chan);
        i2s_tx_chan = NULL;
    }

    if (i2s_rx_chan != NULL) {
        i2s_channel_disable(i2s_rx_chan);
        i2s_del_channel(i2s_rx_chan);
        i2s_rx_chan = NULL;
    }

    i2s_data_if = NULL;
}

/* Can be used for `i2s_std_gpio_config_t` and/or `i2s_std_config_t` initialization */
#define BSP_I2S_GPIO_CFG       \
    {                          \
        .mclk = BSP_I2S_MCLK,  \
        .bclk = BSP_I2S_SCLK,  \
        .ws = BSP_I2S_LCLK,    \
        .dout = BSP_I2S_DOUT,  \
        .din = BSP_I2S_DSIN,   \
        .invert_flags = {      \
            .mclk_inv = false, \
            .bclk_inv = false, \
            .ws_inv = false,   \
        },                     \
    }

/* This configuration is used by default in `bsp_extra_audio_init()` */
#define BSP_I2S_DUPLEX_MONO_CFG(_sample_rate)                                                         \
    {                                                                                                 \
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(_sample_rate),                                          \
        .slot_cfg = I2S_STD_PHILIP_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO), \
        .gpio_cfg = BSP_I2S_GPIO_CFG,                                                                 \
    }

esp_err_t bsp_i2c_init(void)
{
    /* I2C was initialized before */
    if (i2c_initialized) {
        return ESP_OK;
    }

    i2c_master_bus_config_t i2c_bus_conf = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .sda_io_num = BSP_I2C_SDA,
        .scl_io_num = BSP_I2C_SCL,
        .i2c_port = BSP_I2C_NUM,
    };
    BSP_ERROR_CHECK_RETURN_ERR(i2c_new_master_bus(&i2c_bus_conf, &i2c_handle));

    i2c_initialized = true;

    return ESP_OK;
}

esp_err_t bsp_i2c_deinit(void)
{
    BSP_ERROR_CHECK_RETURN_ERR(i2c_del_master_bus(i2c_handle));
    i2c_initialized = false;
    return ESP_OK;
}

i2c_master_bus_handle_t bsp_i2c_get_handle(void)
{
    return i2c_handle;
}

static esp_err_t sdcard_release_slot(int slot)
{
    // FATFS invokes deinit_p even when init_slot fails before acquiring a
    // reference. IDF 5.5 decrements the shared host count unconditionally.
    // Never release the C6's last reference on behalf of the card.
    sdmmc_host_state_t state = {0};
    if (slot != SDMMC_HOST_SLOT_0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (sdmmc_host_get_state(&state) == ESP_OK && state.num_of_init_slots == 1 &&
        sdmmc_host_get_slot_width(SDMMC_HOST_SLOT_1) != 0) {
        return ESP_OK;
    }
    return sdmmc_host_deinit_slot(slot);
}

static const struct {
    int width;
    int max_freq_khz;
    bool use_ldo;
} s_profiles[] = {
    {4, SDMMC_FREQ_DEFAULT, true},
    {4, SDMMC_FREQ_DEFAULT, false},
    {1, 10000, false},
};
static uint8_t s_mounted_profile;

static bsp_sdcard_target_t sdcard_target(const sdmmc_card_t *card, uint8_t profile, bool mounted)
{
    return (bsp_sdcard_target_t) {
        .cid = card->cid, .sectors = card->csd.capacity, .sector_size = card->csd.sector_size,
        .profile = profile, .mounted = mounted,
    };
}

bool bsp_sdcard_same_target(const bsp_sdcard_target_t *a, const bsp_sdcard_target_t *b)
{
    return a->sectors && a->sectors == b->sectors && a->sector_size == b->sector_size &&
           a->mounted == b->mounted && memcmp(&a->cid, &b->cid, sizeof(a->cid)) == 0;
}

// FatFS can skip an unreadable MBR partition and report FR_NO_FILESYSTEM
// after checking later empty entries. Remember *any* failed sector read.
// The storage task owns this private drive and never exposes it to the VFS.
static sdmmc_card_t *s_probe_card;
static bool s_probe_failed;

// A private drive is read-only unless the confirmed, revalidated card is
// inside f_mkfs. Read back each transfer, including backup sectors for
// which FatFS itself doesn't check the write result.
typedef struct {
    BYTE *verify;
    UINT buffer_size;
    uint32_t total;
    uint32_t verified;
    esp_err_t error;
    bsp_sdcard_progress_cb_t progress;
} sd_format_io_t;
static sd_format_io_t *s_format_io;

static DSTATUS probe_status(BYTE drive)
{
    if (sdmmc_get_status(s_probe_card) != ESP_OK) {
        s_probe_failed = true;
    }
    return s_probe_failed ? STA_NOINIT : 0;
}

static DRESULT probe_read(BYTE drive, BYTE *data, DWORD sector, UINT count)
{
    if (sdmmc_read_sectors(s_probe_card, data, sector, count) != ESP_OK) {
        s_probe_failed = true;
    }
    return s_probe_failed ? RES_ERROR : RES_OK;
}

static DRESULT probe_write(BYTE drive, const BYTE *data, DWORD sector, UINT count)
{
    sd_format_io_t *io = s_format_io;
    if (!io || !io->verify) {
        return RES_WRPRT;
    }
    if (io->error != ESP_OK || s_probe_failed) {
        return RES_ERROR;
    }
    if (count == 0 || count > io->buffer_size / 512) {
        io->error = ESP_ERR_INVALID_SIZE;
        return RES_PARERR;
    }
    if (io->total == 0) {
        // The first write of a FAT/FAT32 quick format is the boot sector.
        // Its BPB describes the two FATs and root directory. Include the
        // MBR, VBR and, for FAT32, backup VBR and two FSInfo sectors.
        const uint32_t fat16 = data[22] | ((uint32_t)data[23] << 8);
        const uint32_t fat32 = data[36] | ((uint32_t)data[37] << 8) |
                               ((uint32_t)data[38] << 16) | ((uint32_t)data[39] << 24);
        const uint32_t root_entries = data[17] | ((uint32_t)data[18] << 8);
        io->total = fat16 ? 2 + data[16] * fat16 + (root_entries + 15) / 16 :
                            5 + data[16] * fat32 + data[13];
    }
    io->error = sdmmc_write_sectors(s_probe_card, data, sector, count);
    if (io->error == ESP_OK) {
        io->error = sdmmc_read_sectors(s_probe_card, io->verify, sector, count);
        if (io->error == ESP_OK && memcmp(data, io->verify, count * 512) != 0) {
            io->error = ESP_ERR_INVALID_RESPONSE;
        }
    }
    if (io->error != ESP_OK) {
        ESP_LOGE(TAG, "SD write/verify at sector %lu (%u blocks): %s",
                 (unsigned long)sector, count, esp_err_to_name(io->error));
        return RES_ERROR;
    }
    io->verified += count;
    if (io->progress) {
        io->progress(io->verified, io->total);
    }
    return RES_OK;
}

static DRESULT probe_ioctl(BYTE drive, BYTE cmd, void *data)
{
    switch (cmd) {
        case GET_SECTOR_SIZE: *(WORD *)data = s_probe_card->csd.sector_size; return RES_OK;
        case GET_SECTOR_COUNT: *(DWORD *)data = s_probe_card->csd.capacity; return RES_OK;
        case GET_BLOCK_SIZE: *(DWORD *)data = 1; return RES_OK;
        case CTRL_SYNC: return probe_status(drive) == 0 ? RES_OK : RES_ERROR;
        default: return RES_PARERR; // No whole-volume erase/TRIM for a quick format.
    }
}

static esp_err_t sdcard_create_fat(const char *drive)
{
    sd_format_io_t *io = s_format_io;
    if (!io) {
        return ESP_ERR_INVALID_STATE;
    }
    // Unaligned PSRAM buffers make SDMMC fall back to one sector per
    // transaction. Allocate both DMA buffers before the first write.
    BYTE *work = NULL;
    // IDF FatFS clears FF_MAX_SS bytes while creating an MBR, even on
    // media that use 512-byte sectors.
    for (UINT size = 8192; size >= FF_MAX_SS; size /= 2) {
        work = heap_caps_aligned_alloc(128, 2 * size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (work) {
            io->buffer_size = size;
            io->verify = work + size;
            break;
        }
    }
    if (!work) {
        // The P4 can transfer cache-line-aligned buffers in external RAM.
        io->buffer_size = 8192;
        work = heap_caps_aligned_alloc(128, 2 * io->buffer_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!work) {
            return ESP_ERR_NO_MEM;
        }
        io->verify = work + io->buffer_size;
    }
    const MKFS_PARM options = {.fmt = FM_FAT | FM_FAT32, .n_fat = 2};
    const FRESULT res = f_mkfs(drive, &options, work, io->buffer_size);
    io->verify = NULL;
    free(work);
    ESP_LOGI(TAG, "SD format FatFS=%d verified=%lu/%lu buffer=%u", (int)res,
             (unsigned long)io->verified, (unsigned long)io->total, io->buffer_size);
    if (io->error != ESP_OK) {
        return io->error;
    }
    if (res == FR_WRITE_PROTECTED) {
        return ESP_ERR_NOT_ALLOWED;
    }
    return res == FR_OK && !s_probe_failed && io->verified > 0 ? ESP_OK : ESP_FAIL;
}

// IDF's normal mount reduces all FatFS errors to ESP_FAIL. Use a private,
// short-lived FatFS drive to distinguish FR_NO_FILESYSTEM from an I/O fault.
// Only a separate, confirmed request can write, in this same card session.
static esp_err_t sdcard_check_filesystem(sdmmc_card_t *card, uint8_t profile,
                                         bsp_sdcard_target_t *detected,
                                         const bsp_sdcard_target_t *confirmed)
{
    if (!card->csd.capacity || card->csd.sector_size != 512 || card->is_mmc || card->is_sdio) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    BYTE pdrv;
    esp_err_t ret = ff_diskio_get_drive(&pdrv);
    if (ret != ESP_OK) {
        return ret;
    }
    const char drive[] = {(char)('0' + pdrv), ':', 0};
    FATFS *fs = calloc(1, sizeof(*fs));
    if (!fs) {
        return ESP_ERR_NO_MEM;
    }
    static const ff_diskio_impl_t private_drive = {
        .init = probe_status, .status = probe_status, .read = probe_read,
        .write = probe_write, .ioctl = probe_ioctl,
    };
    s_probe_card = card;
    s_probe_failed = false;
    ff_diskio_register(pdrv, &private_drive);
    FRESULT result = f_mount(fs, drive, 1);
    f_mount(NULL, drive, 0);
    free(fs);
    ret = ESP_FAIL;
    if (!s_probe_failed && (result == FR_NO_FILESYSTEM || result == FR_OK) && sdmmc_get_status(card) == ESP_OK) {
        bsp_sdcard_target_t current = sdcard_target(card, profile, result == FR_OK);
        if (!confirmed) {
            if (result == FR_NO_FILESYSTEM) {
                *detected = current;
            }
        } else if (!bsp_sdcard_same_target(&current, confirmed)) {
            ret = ESP_ERR_INVALID_STATE;
        } else {
            ret = sdcard_create_fat(drive);
        }
    } else if (confirmed) {
        ESP_LOGW(TAG, "SD format pre-check failed: FatFS=%d read_fault=%d", (int)result, s_probe_failed);
    }
    ff_diskio_unregister(pdrv);
    s_probe_card = NULL;
    return ret;
}

static esp_err_t sdcard_try_profile(uint8_t profile, bsp_sdcard_target_t *detected,
                                     const bsp_sdcard_target_t *confirmed)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
    host.deinit_p = sdcard_release_slot;
    host.max_freq_khz = confirmed ? 10000 : s_profiles[profile].max_freq_khz;

    if (s_profiles[profile].use_ldo) {
        sd_pwr_ctrl_ldo_config_t ldo_config = {
            .ldo_chan_id = 4,
        };
        if (s_sd_pwr_ctrl_handle == NULL) {
            esp_err_t ret = sd_pwr_ctrl_new_on_chip_ldo(&ldo_config, &s_sd_pwr_ctrl_handle);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "Failed to create on-chip SD LDO power control driver: %s", esp_err_to_name(ret));
                return ret;
            }
        }
        host.pwr_ctrl_handle = s_sd_pwr_ctrl_handle;
        vTaskDelay(pdMS_TO_TICKS(20));
    }

    sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config.cd = SDMMC_SLOT_NO_CD;
    slot_config.wp = SDMMC_SLOT_NO_WP;
    slot_config.width = s_profiles[profile].width;
    slot_config.flags = SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    esp_err_t ret = ESP_FAIL;
    if (!confirmed) {
        const esp_vfs_fat_sdmmc_mount_config_t config = {
            .format_if_mount_failed = false,
            .max_files = 5,
        };
        ret = esp_vfs_fat_sdmmc_mount(BSP_SD_MOUNT_POINT, &host, &slot_config, &config, &bsp_sdcard);
        if (ret == ESP_OK) {
            s_sdcard_mounted = true;
            s_mounted_profile = profile;
            *detected = sdcard_target(bsp_sdcard, profile, true);
            return ESP_OK;
        }
        bsp_sdcard = NULL; // IDF already released slot 0 on failure.
    }
    if (confirmed || ret == ESP_FAIL) {
        ret = host.init();
        if (ret == ESP_OK) {
            ret = sdmmc_host_init_slot(host.slot, &slot_config);
            if (ret == ESP_OK) {
                sdmmc_card_t card = {0};
                ret = sdmmc_card_init(&host, &card);
                if (ret == ESP_OK) {
                    ret = sdcard_check_filesystem(&card, profile, detected, confirmed);
                }
            }
            sdcard_release_slot(host.slot);
        }
    }
    if (s_sd_pwr_ctrl_handle != NULL) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(sd_pwr_ctrl_del_on_chip_ldo(s_sd_pwr_ctrl_handle));
        s_sd_pwr_ctrl_handle = NULL;
    }
    return ret;
}

esp_err_t bsp_sdcard_probe(bsp_sdcard_target_t *target)
{
    *target = (bsp_sdcard_target_t){0};
    if (s_sdcard_mounted && (bsp_sdcard != NULL)) {
        *target = sdcard_target(bsp_sdcard, s_mounted_profile, true);
        return ESP_OK;
    }
    esp_err_t last_error = ESP_FAIL;
    for (size_t index = 0; index < sizeof(s_profiles) / sizeof(s_profiles[0]); ++index) {
        last_error = sdcard_try_profile(index, target, NULL);
        if (last_error == ESP_OK || target->sectors) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(30));
    }

    return last_error;
}

esp_err_t bsp_sdcard_mount(void)
{
    bsp_sdcard_target_t unused;
    return bsp_sdcard_probe(&unused);
}

esp_err_t bsp_sdcard_format(const bsp_sdcard_target_t *confirmed, bsp_sdcard_progress_cb_t progress)
{
    if (!confirmed || !confirmed->sectors || confirmed->profile >= sizeof(s_profiles) / sizeof(s_profiles[0]) ||
        confirmed->mounted != s_sdcard_mounted) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = bsp_sdcard_unmount();
    if (ret != ESP_OK) {
        return ret;
    }
    sd_format_io_t io = {.progress = progress};
    s_format_io = &io;
    ret = sdcard_try_profile(confirmed->profile, NULL, confirmed);
    s_format_io = NULL;
    return ret;
}

esp_err_t bsp_sdcard_unmount(void)
{
    if (!s_sdcard_mounted || (bsp_sdcard == NULL)) {
        bsp_sdcard = NULL;
        s_sdcard_mounted = false;
        return ESP_OK;
    }

    esp_err_t ret = esp_vfs_fat_sdcard_unmount(BSP_SD_MOUNT_POINT, bsp_sdcard);
    // IDF frees the card before returning the VFS unregister result.
    bsp_sdcard = NULL;
    s_sdcard_mounted = false;
    if (s_sd_pwr_ctrl_handle != NULL) {
        esp_err_t ldo_ret = sd_pwr_ctrl_del_on_chip_ldo(s_sd_pwr_ctrl_handle);
        if (ldo_ret != ESP_OK) {
            ESP_LOGW(TAG, "Failed to release on-chip SD LDO during unmount: %s", esp_err_to_name(ldo_ret));
        }
        s_sd_pwr_ctrl_handle = NULL;
    }

    return ret;
}

esp_err_t bsp_spiffs_mount(void)
{
    esp_vfs_spiffs_conf_t conf = {
        .base_path = CONFIG_BSP_SPIFFS_MOUNT_POINT,
        .partition_label = CONFIG_BSP_SPIFFS_PARTITION_LABEL,
        .max_files = CONFIG_BSP_SPIFFS_MAX_FILES,
#ifdef CONFIG_BSP_SPIFFS_FORMAT_ON_MOUNT_FAIL
        .format_if_mount_failed = true,
#else
        .format_if_mount_failed = false,
#endif
    };

    esp_err_t ret_val = esp_vfs_spiffs_register(&conf);

    BSP_ERROR_CHECK_RETURN_ERR(ret_val);

    size_t total = 0, used = 0;
    ret_val = esp_spiffs_info(conf.partition_label, &total, &used);
    if (ret_val != ESP_OK) {
        ESP_LOGE(TAG, "Failed to get SPIFFS partition information (%s)", esp_err_to_name(ret_val));
    } else {
        ESP_LOGI(TAG, "Partition size: total: %d, used: %d", total, used);
    }

    return ret_val;
}

esp_err_t bsp_spiffs_unmount(void)
{
    return esp_vfs_spiffs_unregister(CONFIG_BSP_SPIFFS_PARTITION_LABEL);
}

esp_err_t bsp_audio_init(const i2s_std_config_t *i2s_config)
{
    if (i2s_tx_chan && i2s_rx_chan) {
        /* Audio was initialized before */
        return ESP_OK;
    }

    /* Setup I2S peripheral */
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(CONFIG_BSP_I2S_NUM, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true; // Auto clear the legacy data in the DMA buffer
    esp_err_t ret = i2s_new_channel(&chan_cfg, &i2s_tx_chan, &i2s_rx_chan);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to allocate I2S channels: %s", esp_err_to_name(ret));
        bsp_audio_release_channels();
        return ret;
    }

    /* Setup I2S channels */
    const i2s_std_config_t std_cfg_default = BSP_I2S_DUPLEX_MONO_CFG(44100);
    const i2s_std_config_t *p_i2s_cfg = &std_cfg_default;
    if (i2s_config != NULL) {
        p_i2s_cfg = i2s_config;
    }

    if (i2s_tx_chan != NULL) {
        ret = i2s_channel_init_std_mode(i2s_tx_chan, p_i2s_cfg);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize I2S TX channel: %s", esp_err_to_name(ret));
            bsp_audio_release_channels();
            return ret;
        }

        ret = i2s_channel_enable(i2s_tx_chan);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to enable I2S TX channel: %s", esp_err_to_name(ret));
            bsp_audio_release_channels();
            return ret;
        }
    }

    if (i2s_rx_chan != NULL) {
        ret = i2s_channel_init_std_mode(i2s_rx_chan, p_i2s_cfg);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize I2S RX channel: %s", esp_err_to_name(ret));
            bsp_audio_release_channels();
            return ret;
        }

        ret = i2s_channel_enable(i2s_rx_chan);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to enable I2S RX channel: %s", esp_err_to_name(ret));
            bsp_audio_release_channels();
            return ret;
        }
    }

    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = CONFIG_BSP_I2S_NUM,
        .tx_handle = i2s_tx_chan,
        .rx_handle = i2s_rx_chan,
    };
    i2s_data_if = audio_codec_new_i2s_data(&i2s_cfg);
    if (i2s_data_if == NULL) {
        ESP_LOGE(TAG, "Failed to allocate audio codec I2S data interface");
        bsp_audio_release_channels();
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

esp_err_t bsp_audio_deinit(void)
{
    if (speaker_codec_if != NULL) {
        audio_codec_delete_codec_if(speaker_codec_if);
        speaker_codec_if = NULL;
    }
    if (microphone_codec_if != NULL) {
        audio_codec_delete_codec_if(microphone_codec_if);
        microphone_codec_if = NULL;
    }
    if (speaker_ctrl_if != NULL) {
        audio_codec_delete_ctrl_if(speaker_ctrl_if);
        speaker_ctrl_if = NULL;
    }
    if (microphone_ctrl_if != NULL) {
        audio_codec_delete_ctrl_if(microphone_ctrl_if);
        microphone_ctrl_if = NULL;
    }
    if (speaker_gpio_if != NULL) {
        audio_codec_delete_gpio_if(speaker_gpio_if);
        speaker_gpio_if = NULL;
    }
    if (microphone_gpio_if != NULL) {
        audio_codec_delete_gpio_if(microphone_gpio_if);
        microphone_gpio_if = NULL;
    }
    if (i2s_data_if != NULL) {
        audio_codec_delete_data_if(i2s_data_if);
        i2s_data_if = NULL;
    }

    bsp_audio_release_channels();

    return ESP_OK;
}

esp_codec_dev_handle_t bsp_audio_codec_speaker_init(void)
{
    if (i2s_data_if == NULL) {
        /* Initilize I2C */
        if (bsp_i2c_init() != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize audio I2C bus");
            return NULL;
        }
        /* Configure I2S peripheral and Power Amplifier */
        if (bsp_audio_init(NULL) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize audio I2S for speaker path");
            return NULL;
        }
    }
    if (i2s_data_if == NULL) {
        ESP_LOGE(TAG, "Audio I2S data interface is unavailable for speaker path");
        return NULL;
    }

    if (speaker_gpio_if == NULL) {
        speaker_gpio_if = audio_codec_new_gpio();
    }
    if (speaker_gpio_if == NULL) {
        ESP_LOGE(TAG, "Failed to create speaker codec GPIO interface");
        return NULL;
    }

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = BSP_I2C_NUM,
        .addr = ES8311_CODEC_DEFAULT_ADDR,
        .bus_handle = i2c_handle,
    };
    if (speaker_ctrl_if == NULL) {
        speaker_ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    }
    if (speaker_ctrl_if == NULL) {
        ESP_LOGE(TAG, "Failed to create speaker codec I2C control interface");
        return NULL;
    }

    esp_codec_dev_hw_gain_t gain = {
        .pa_voltage = 5.0,
        .codec_dac_voltage = 3.3,
    };

    es8311_codec_cfg_t es8311_cfg = {
        .ctrl_if = speaker_ctrl_if,
        .gpio_if = speaker_gpio_if,
        .codec_mode = ESP_CODEC_DEV_TYPE_OUT,
        .pa_pin = BSP_POWER_AMP_IO,
        .pa_reverted = false,
        .master_mode = false,
        .use_mclk = true,
        .digital_mic = false,
        .invert_mclk = false,
        .invert_sclk = false,
        .hw_gain = gain,
    };
    if (speaker_codec_if == NULL) {
        speaker_codec_if = es8311_codec_new(&es8311_cfg);
    }
    if (speaker_codec_if == NULL) {
        ESP_LOGE(TAG, "Failed to create ES8311 speaker codec device");
        return NULL;
    }

    esp_codec_dev_cfg_t codec_dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN_OUT,
        .codec_if = speaker_codec_if,
        .data_if = i2s_data_if,
    };
    esp_codec_dev_handle_t codec_dev = esp_codec_dev_new(&codec_dev_cfg);
    if (codec_dev == NULL) {
        ESP_LOGE(TAG, "Failed to create speaker codec device handle");
    }

    return codec_dev;
}

esp_codec_dev_handle_t bsp_audio_codec_microphone_init(void)
{
    if (i2s_data_if == NULL) {
        /* Initilize I2C */
        if (bsp_i2c_init() != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize audio I2C bus");
            return NULL;
        }
        /* Configure I2S peripheral and Power Amplifier */
        if (bsp_audio_init(NULL) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize audio I2S for microphone path");
            return NULL;
        }
    }
    if (i2s_data_if == NULL) {
        ESP_LOGE(TAG, "Audio I2S data interface is unavailable for microphone path");
        return NULL;
    }

    if (microphone_gpio_if == NULL) {
        microphone_gpio_if = audio_codec_new_gpio();
    }
    if (microphone_gpio_if == NULL) {
        ESP_LOGE(TAG, "Failed to create microphone codec GPIO interface");
        return NULL;
    }

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = BSP_I2C_NUM,
        .addr = ES8311_CODEC_DEFAULT_ADDR,
        .bus_handle = i2c_handle,
    };
    if (microphone_ctrl_if == NULL) {
        microphone_ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    }
    if (microphone_ctrl_if == NULL) {
        ESP_LOGE(TAG, "Failed to create microphone codec I2C control interface");
        return NULL;
    }

    esp_codec_dev_hw_gain_t gain = {
        .pa_voltage = 5.0,
        .codec_dac_voltage = 3.3,
    };

    es8311_codec_cfg_t es8311_cfg = {
        .ctrl_if = microphone_ctrl_if,
        .gpio_if = microphone_gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH,
        .pa_pin = BSP_POWER_AMP_IO,
        .pa_reverted = false,
        .master_mode = false,
        .use_mclk = true,
        .digital_mic = false,
        .invert_mclk = false,
        .invert_sclk = false,
        .hw_gain = gain,
    };

    if (microphone_codec_if == NULL) {
        microphone_codec_if = es8311_codec_new(&es8311_cfg);
    }
    if (microphone_codec_if == NULL) {
        ESP_LOGE(TAG, "Failed to create ES8311 microphone codec device");
        return NULL;
    }

    esp_codec_dev_cfg_t codec_es8311_dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN,
        .codec_if = microphone_codec_if,
        .data_if = i2s_data_if,
    };
    esp_codec_dev_handle_t codec_dev = esp_codec_dev_new(&codec_es8311_dev_cfg);
    if (codec_dev == NULL) {
        ESP_LOGE(TAG, "Failed to create microphone codec device handle");
    }

    return codec_dev;
}

// Bit number used to represent command and parameter
#define LCD_LEDC_CH            CONFIG_BSP_DISPLAY_BRIGHTNESS_LEDC_CH

esp_err_t bsp_display_brightness_init(void)
{
    // Setup LEDC peripheral for PWM backlight control
    const ledc_channel_config_t LCD_backlight_channel = {
        .gpio_num = BSP_LCD_BACKLIGHT,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LCD_LEDC_CH,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = 1,
        .duty = 0,
        .hpoint = 0
    };
    const ledc_timer_config_t LCD_backlight_timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = 1,
        .freq_hz = 20000,
        .clk_cfg = LEDC_AUTO_CLK
    };

    BSP_ERROR_CHECK_RETURN_ERR(ledc_timer_config(&LCD_backlight_timer));
    BSP_ERROR_CHECK_RETURN_ERR(ledc_channel_config(&LCD_backlight_channel));
    return ESP_OK;
}

esp_err_t bsp_display_brightness_set(int brightness_percent)
{
    if (brightness_percent > 100) {
        brightness_percent = 100;
    }
    if (brightness_percent < 0) {
        brightness_percent = 0;
    }

    ESP_LOGI(TAG, "Setting LCD backlight: %d%%", brightness_percent);
    uint32_t duty_cycle = (1023 * brightness_percent) / 100; // LEDC resolution set to 10bits, thus: 100% = 1023
    BSP_ERROR_CHECK_RETURN_ERR(ledc_set_duty(LEDC_LOW_SPEED_MODE, LCD_LEDC_CH, duty_cycle));
    BSP_ERROR_CHECK_RETURN_ERR(ledc_update_duty(LEDC_LOW_SPEED_MODE, LCD_LEDC_CH));
    return ESP_OK;
}

esp_err_t bsp_display_backlight_off(void)
{
    return bsp_display_brightness_set(0);
}

esp_err_t bsp_display_backlight_on(void)
{
    return bsp_display_brightness_set(100);
}

static esp_err_t bsp_enable_dsi_phy_power(void)
{
#if BSP_MIPI_DSI_PHY_PWR_LDO_CHAN > 0
    // Turn on the power for MIPI DSI PHY, so it can go from "No Power" state to "Shutdown" state
    static esp_ldo_channel_handle_t phy_pwr_chan = NULL;
    esp_ldo_channel_config_t ldo_cfg = {
        .chan_id = BSP_MIPI_DSI_PHY_PWR_LDO_CHAN,
        .voltage_mv = BSP_MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV,
    };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &phy_pwr_chan), TAG, "Acquire LDO channel for DPHY failed");
    ESP_LOGI(TAG, "MIPI DSI PHY Powered on");
#endif // BSP_MIPI_DSI_PHY_PWR_LDO_CHAN > 0

    return ESP_OK;
}

esp_err_t bsp_display_new(const bsp_display_config_t *config, esp_lcd_panel_handle_t *ret_panel, esp_lcd_panel_io_handle_t *ret_io)
{
    esp_err_t ret = ESP_OK;
    bsp_lcd_handles_t handles;
    ret = bsp_display_new_with_handles(config, &handles);

    *ret_panel = handles.panel;
    *ret_io = handles.io;

    return ret;
}

// static const st7701_lcd_init_cmd_t lcd_cmd[] = {

//     {0xFF, (uint8_t []){0x77,0x01,0x00,0x00,0x13},5,0},
//     {0xEF, (uint8_t []){0x08}, 1, 0},
//     {0xFF, (uint8_t []){0x77,0x01,0x00,0x00,0x10},5,0},
//     {0xC0, (uint8_t []){0x63, 0x00}, 2, 0},
//     {0xC1, (uint8_t []){0x0D, 0x02}, 2, 0},
//     {0xC2, (uint8_t []){0x10, 0x08}, 2, 0},
//     {0xCC, (uint8_t []){0x10}, 1, 0},

//     {0xB0, (uint8_t []){0x80, 0x09, 0x53, 0x0C, 0xD0, 0x07, 0x0C, 0x09, 0x09, 0x28, 0x06, 0xD4, 0x13, 0x69, 0x2B, 0x71}, 16, 0},
//     {0xB1, (uint8_t []){0x80, 0x94, 0x5A, 0x10, 0xD3, 0x06, 0x0A, 0x08, 0x08, 0x25, 0x03, 0xD3, 0x12, 0x66, 0x6A, 0x0D}, 16, 0},
//     {0xFF, (uint8_t []){0x77, 0x01, 0x00, 0x00, 0x11}, 5, 0},

//     {0xB0, (uint8_t []){0x5D}, 1, 0},
//     {0xB1, (uint8_t []){0x58}, 1, 0},
//     {0xB2, (uint8_t []){0x87}, 1, 0},
//     {0xB3, (uint8_t []){0x80}, 1, 0},
//     {0xB5, (uint8_t []){0x4E}, 1, 0},
//     {0xB7, (uint8_t []){0x85}, 1, 0},
//     {0xB8, (uint8_t []){0x21}, 1, 0},
//     {0xB9, (uint8_t []){0x10, 0x1F}, 2, 0},
//     {0xBB, (uint8_t []){0x03}, 1,0},
//     {0xBC, (uint8_t []){0x00}, 1,0},
    
//     {0xC1, (uint8_t []){0x78}, 1, 0},
//     {0xC2, (uint8_t []){0x78}, 1, 0},
//     {0xD0, (uint8_t []){0x88}, 1, 0},

//     {0xE0, (uint8_t []){0x00, 0x3A, 0x02}, 3, 0},
//     {0xE1, (uint8_t []){0x04, 0xA0, 0x00, 0xA0, 0x05,0xA0, 0x00, 0xA0, 0x00, 0x40, 0x40}, 11, 0},
//     {0xE2, (uint8_t []){0x30, 0x00, 0x40, 0x40, 0x32, 0xA0, 0x00, 0xA0, 0x00, 0xA0, 0x00, 0xA0, 0x00}, 13, 0},
//     {0xE3, (uint8_t []){0x00, 0x00, 0x33, 0x33}, 4, 0},
//     {0xE4, (uint8_t []){0x44, 0x44}, 2, 0},
//     {0xE5, (uint8_t []){0x09, 0x2E, 0xA0, 0xA0, 0x0B, 0x30, 0xA0, 0xA0, 0x05, 0x2A, 0xA0, 0xA0, 0x07, 0x2C, 0xA0, 0xA0}, 16, 0},
//     {0xE6, (uint8_t []){0x00, 0x00, 0x33, 0x33}, 4, 0},
//     {0xE7, (uint8_t []){0x44, 0x44}, 2, 0},
//     {0xE8, (uint8_t []){0x08, 0x2D, 0xA0, 0xA0, 0x0A, 0x2F, 0xA0, 0xA0, 0x04, 0x29, 0xA0, 0xA0, 0x06, 0x2B, 0xA0, 0xA0}, 16, 0},

//     {0xEB, (uint8_t []){0x00, 0x00, 0x4E, 0x4E, 0x00, 0x00, 0x00}, 7, 0},
//     {0xEC, (uint8_t []){0x08, 0x01}, 2, 0},

//     {0xED, (uint8_t []){0xB0, 0x2B, 0x98, 0xA4, 0x56, 0x7F, 0xFF, 0xFF, 0xFF, 0xFF, 0xF7, 0x65, 0x4A, 0x89, 0xB2, 0x0B}, 16, 0},
//     {0xEF, (uint8_t []){0x08, 0x08, 0x08, 0x45, 0x3F, 0x54}, 6, 0},
//     {0xFF, (uint8_t []){0x77, 0x01, 0x00, 0x00, 0x00}, 5, 0},

//     {0x3A, (uint8_t []){0x66}, 1, 0},
//     {0x11, (uint8_t []){0x00}, 1, 120},
//     {0x29, (uint8_t []){0x00}, 1, 20},
// };

esp_err_t bsp_display_new_with_handles(const bsp_display_config_t *config, bsp_lcd_handles_t *ret_handles)
{
    esp_err_t ret = ESP_OK;

    ESP_RETURN_ON_ERROR(bsp_display_brightness_init(), TAG, "Brightness init failed");
    ESP_RETURN_ON_ERROR(bsp_enable_dsi_phy_power(), TAG, "DSI PHY power failed");

    /* create MIPI DSI bus first, it will initialize the DSI PHY as well */
    esp_lcd_dsi_bus_handle_t mipi_dsi_bus;
    esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .num_data_lanes = BSP_LCD_MIPI_DSI_LANE_NUM,
        .phy_clk_src = MIPI_DSI_PHY_CLK_SRC_DEFAULT,
        .lane_bit_rate_mbps = 750,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &mipi_dsi_bus), TAG, "New DSI bus init failed");

    ESP_LOGI(TAG, "Install MIPI DSI LCD control panel");
    // we use DBI interface to send LCD commands and parameters
    esp_lcd_panel_io_handle_t io;
    esp_lcd_dbi_io_config_t dbi_config = {
        .virtual_channel = 0,
        .lcd_cmd_bits = 8,   // according to the LCD ILI9881C spec
        .lcd_param_bits = 8, // according to the LCD ILI9881C spec
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_dbi(mipi_dsi_bus, &dbi_config, &io), err, TAG, "New panel IO failed");

    esp_lcd_panel_handle_t disp_panel = NULL;
#if CONFIG_BSP_LCD_TYPE_1024_600
    // create EK79007 control panel
    ESP_LOGI(TAG, "Install EK79007 LCD control panel");

#if CONFIG_BSP_LCD_COLOR_FORMAT_RGB888
    esp_lcd_dpi_panel_config_t dpi_config = ST7701_480_360_PANEL_60HZ_DPI_CONFIG(LCD_COLOR_PIXEL_FORMAT_RGB888);
#else
    esp_lcd_dpi_panel_config_t dpi_config = ST7701_480_360_PANEL_60HZ_DPI_CONFIG(LCD_COLOR_PIXEL_FORMAT_RGB565);
#endif
    dpi_config.num_fbs = CONFIG_BSP_LCD_DPI_BUFFER_NUMS;

    st7701_vendor_config_t vendor_config = {
        // .init_cmds = lcd_cmd,
        // .init_cmds_size = sizeof(lcd_cmd) / sizeof(st7701_lcd_init_cmd_t),
        .mipi_config = {
            .dsi_bus = mipi_dsi_bus,
            .dpi_config = &dpi_config,
        },
        .flags = {
            .use_mipi_interface = 1,
        }
    };
    esp_lcd_panel_dev_config_t lcd_dev_config = {
        .bits_per_pixel = 16,
        .rgb_ele_order = BSP_LCD_COLOR_SPACE,
        .reset_gpio_num = BSP_LCD_RST,
        .vendor_config = &vendor_config,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_st7701(io, &lcd_dev_config, &disp_panel), err, TAG, "New LCD panel ST7701 failed");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_reset(disp_panel), err, TAG, "LCD panel reset failed");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(disp_panel), err, TAG, "LCD panel init failed");
    // ESP_GOTO_ON_ERROR(esp_lcd_panel_disp_on_off(disp_panel, true), err, TAG, "LCD panel ON failed");
    // ESP_GOTO_ON_ERROR(esp_lcd_panel_disp_sleep(disp_panel, false), err, TAG, "LCD Sleep ON failed");
    
#else
    // create ILI9881C control panel
    ESP_LOGI(TAG, "Install ILI9881C LCD control panel");
#if CONFIG_BSP_LCD_COLOR_FORMAT_RGB888
    esp_lcd_dpi_panel_config_t dpi_config = ILI9881C_800_1280_PANEL_60HZ_DPI_CONFIG(LCD_COLOR_PIXEL_FORMAT_RGB888);
#else
    esp_lcd_dpi_panel_config_t dpi_config = ILI9881C_800_1280_PANEL_60HZ_DPI_CONFIG(LCD_COLOR_PIXEL_FORMAT_RGB565);
#endif
    dpi_config.num_fbs = CONFIG_BSP_LCD_DPI_BUFFER_NUMS;

    ili9881c_vendor_config_t vendor_config = {
        .mipi_config = {
            .dsi_bus = mipi_dsi_bus,
            .dpi_config = &dpi_config,
            .lane_num = BSP_LCD_MIPI_DSI_LANE_NUM,
        },
    };
    const esp_lcd_panel_dev_config_t lcd_dev_config = {
        .reset_gpio_num = BSP_LCD_RST,
        .rgb_ele_order = BSP_LCD_COLOR_SPACE,
        .bits_per_pixel = 16,
        .vendor_config = &vendor_config,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_ili9881c(io, &lcd_dev_config, &disp_panel), err, TAG, "New LCD panel ILI9881C failed");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_reset(disp_panel), err, TAG, "LCD panel reset failed");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(disp_panel), err, TAG, "LCD panel init failed");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_disp_on_off(disp_panel, true), err, TAG, "LCD panel ON failed");
#endif

    /* Return all handles */
    ret_handles->io = io;
    ret_handles->mipi_dsi_bus = mipi_dsi_bus;
    ret_handles->panel = disp_panel;
    ret_handles->control = NULL;

    ESP_LOGI(TAG, "Display initialized");

    return ret;

err:
    if (disp_panel) {
        esp_lcd_panel_del(disp_panel);
    }
    if (io) {
        esp_lcd_panel_io_del(io);
    }
    if (mipi_dsi_bus) {
        esp_lcd_del_dsi_bus(mipi_dsi_bus);
    }
    return ret;
}

esp_err_t bsp_touch_new(const bsp_touch_config_t *config, esp_lcd_touch_handle_t *ret_touch)
{
    (void)config;

    /* Initilize I2C */
    BSP_ERROR_CHECK_RETURN_ERR(bsp_i2c_init());

    /* Initialize touch */
    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = BSP_LCD_H_RES,
        .y_max = BSP_LCD_V_RES,
        .rst_gpio_num = BSP_LCD_TOUCH_RST, // Shared with LCD reset
        .int_gpio_num = BSP_LCD_TOUCH_INT,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = s_startup_touch_rotation.swap_xy,
            .mirror_x = s_startup_touch_rotation.mirror_x,
            .mirror_y = s_startup_touch_rotation.mirror_y,
        },
    };
    esp_lcd_panel_io_handle_t tp_io_handle = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_config = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
    tp_io_config.scl_speed_hz = CONFIG_BSP_I2C_CLK_SPEED_HZ;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(i2c_handle, &tp_io_config, &tp_io_handle), TAG, "");
    return esp_lcd_touch_new_i2c_gt911(tp_io_handle, &tp_cfg, ret_touch);
}

#if (BSP_CONFIG_NO_GRAPHIC_LIB == 0)
static lv_display_t *bsp_display_lcd_init(const bsp_display_cfg_t *cfg)
{
    assert(cfg != NULL);
    bsp_lcd_handles_t lcd_panels;
    BSP_ERROR_CHECK_RETURN_NULL(bsp_display_new_with_handles(NULL, &lcd_panels));

    /* Add LCD screen */
    ESP_LOGD(TAG, "Add LCD screen");
    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = lcd_panels.io,
        .panel_handle = lcd_panels.panel,
        .control_handle = lcd_panels.control,
        .buffer_size = cfg->buffer_size,
        .double_buffer = cfg->double_buffer,
        .hres = BSP_LCD_H_RES,
        .vres = BSP_LCD_V_RES,
        .monochrome = false,
        /* Rotation values must be same as used in esp_lcd for initial settings of the screen */
        .rotation = {
            .swap_xy = cfg->flags.sw_rotate ? false : s_startup_display_rotation.swap_xy,
            .mirror_x = s_startup_display_rotation.mirror_x,
            .mirror_y = s_startup_display_rotation.mirror_y,
        },
#if LVGL_VERSION_MAJOR >= 9
#if CONFIG_BSP_LCD_COLOR_FORMAT_RGB888
        .color_format = LV_COLOR_FORMAT_RGB888,
#else
        .color_format = LV_COLOR_FORMAT_RGB565,
#endif
#endif
        .flags = {
            .buff_dma = cfg->flags.buff_dma,
            .buff_spiram = cfg->flags.buff_spiram,
#if LVGL_VERSION_MAJOR >= 9
            .swap_bytes = (BSP_LCD_BIGENDIAN ? true : false),
#endif
#if CONFIG_BSP_DISPLAY_LVGL_AVOID_TEAR
            .sw_rotate = false,                /* Avoid tearing is not supported for SW rotation */
#else
            .sw_rotate = cfg->flags.sw_rotate, /* Only SW rotation is supported for 90° and 270° */
#endif
#if CONFIG_BSP_DISPLAY_LVGL_FULL_REFRESH
            .full_refresh = true,
#elif CONFIG_BSP_DISPLAY_LVGL_DIRECT_MODE
            .direct_mode = true,
#endif
        }
    };

    const lvgl_port_display_dsi_cfg_t dpi_cfg = {
        .flags = {
#if CONFIG_BSP_DISPLAY_LVGL_AVOID_TEAR
            .avoid_tearing = true,
#else
            .avoid_tearing = false,
#endif
        }
    };

    return lvgl_port_add_disp_dsi(&disp_cfg, &dpi_cfg);
}

static lv_indev_t *bsp_display_indev_init(lv_display_t *disp)
{
    esp_lcd_touch_handle_t tp;
    esp_err_t ret = bsp_touch_new(NULL, &tp);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Touch initialization failed with error: 0x%x", ret);
        ESP_LOGI(TAG, "Continuing without touch functionality...");
        return NULL; // Return NULL as touch is not available
    }

    /* Add touch input (for selected screen) */
    const lvgl_port_touch_cfg_t touch_cfg = {
        .disp = disp,
        .handle = tp,
    };

    disp_touch = tp;

    return lvgl_port_add_touch(&touch_cfg);
}

lv_display_t *bsp_display_start(void)
{
    bsp_display_cfg_t cfg = {
        .lvgl_port_cfg = ESP_LVGL_PORT_INIT_CONFIG(),
        .buffer_size = BSP_LCD_DRAW_BUFF_SIZE,
        .double_buffer = BSP_LCD_DRAW_BUFF_DOUBLE,
        .flags = {
#if CONFIG_BSP_LCD_COLOR_FORMAT_RGB888
            .buff_dma = false,
#else
            .buff_dma = true,
#endif
            .buff_spiram = false,
            .sw_rotate = true,
        }
    };
    return bsp_display_start_with_config(&cfg);
}

void bsp_display_set_startup_rotation(lv_disp_rotation_t rotation)
{
    s_startup_display_rotation = bsp_rotation_flags_from_base(&s_default_display_rotation, rotation);
    s_startup_touch_rotation = bsp_rotation_flags_from_base(&s_default_touch_rotation, rotation);
}

lv_display_t *bsp_display_start_with_config(const bsp_display_cfg_t *cfg)
{
    lv_display_t *disp;

    assert(cfg != NULL);
    BSP_ERROR_CHECK_RETURN_NULL(lvgl_port_init(&cfg->lvgl_port_cfg));

    // bsp_display_new_with_handles initializes the PWM channel once.
    BSP_NULL_CHECK(disp = bsp_display_lcd_init(cfg), NULL);
    // bsp_display_lock(-1);
    // lv_disp_set_rotation(disp,LV_DISPLAY_ROTATION_90);
    // bsp_display_unlock();

    bsp_display_indev_init(disp); // Don't require touch to be present

    return disp;
}

lv_indev_t *bsp_display_get_input_dev(void)
{
    return disp_indev;
}

esp_lcd_touch_handle_t bsp_display_get_touch_handle(void)
{
    return disp_touch;
}

void bsp_display_rotate(lv_display_t *disp, lv_disp_rotation_t rotation)
{
#if CONFIG_BSP_DISPLAY_LVGL_AVOID_TEAR
    (void)disp;
    ESP_LOGW(TAG, "Ignoring runtime display rotation %d under avoid-tear mode; use bsp_display_set_startup_rotation() before display init instead", (int)rotation);
    return;
#else
    lv_disp_set_rotation(disp, rotation);
#endif
}

bool bsp_display_lock(uint32_t timeout_ms)
{
    return lvgl_port_lock(timeout_ms);
}

void bsp_display_unlock(void)
{
    lvgl_port_unlock();
}

#endif // (BSP_CONFIG_NO_GRAPHIC_LIB == 0)

static void usb_lib_task(void *arg)
{
    while (1) {
        // Start handling system events
        uint32_t event_flags;
        usb_host_lib_handle_events(portMAX_DELAY, &event_flags);
        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            ESP_ERROR_CHECK(usb_host_device_free_all());
        }
        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_ALL_FREE) {
            ESP_LOGI(TAG, "USB: All devices freed");
            // Continue handling USB events to allow device reconnection
            // The only way this task can be stopped is by calling bsp_usb_host_stop()
        }
    }
}

static BaseType_t create_board_task_prefer_psram(TaskFunction_t task,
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

esp_err_t bsp_usb_host_start(bsp_usb_host_power_mode_t mode, bool limit_500mA)
{
    //Install USB Host driver. Should only be called once in entire application
    ESP_LOGI(TAG, "Installing USB Host");
    const usb_host_config_t host_config = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LEVEL1,
    };
    BSP_ERROR_CHECK_RETURN_ERR(usb_host_install(&host_config));

    // Create a task that will handle USB library events
    if (create_board_task_prefer_psram(usb_lib_task,
                                       "usb_lib",
                                       4096,
                                       NULL,
                                       10,
                                       &usb_host_task,
                                       tskNO_AFFINITY) != pdPASS) {
        ESP_LOGE(TAG, "Creating USB host lib task failed");
        abort();
    }

    return ESP_OK;
}

esp_err_t bsp_usb_host_stop(void)
{
    usb_host_uninstall();
    if (usb_host_task) {
        vTaskSuspend(usb_host_task);
        vTaskDelete(usb_host_task);
    }
    return ESP_OK;
}

#include "sdcard.hpp"
#include "storage_access.h"

#include <atomic>
#include <cstdio>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "bsp/esp-bsp.h"
#include "esp_log.h"
#include "lvgl.h"
#include "sdmmc_cmd.h"
#if CONFIG_JC4880_FEATURE_SECURITY
#include "device_security.hpp"
#endif

std::mutex sdcardSlotMutex;

namespace {

enum class State { Missing, Unrecognized, Mounted, Unhealthy, Formatting };
enum class Dialog { Offer, Confirm, Progress, Notice };

// Only the monitor touches the slot. Apps read a snapshot even when an
// initialization or a format is in progress. The display lock serializes
// dialog callbacks with changes to the card the user is being shown.
std::atomic<State> state{State::Missing};
TaskHandle_t monitor = nullptr;
bool (*storageBusy)() = nullptr;
bsp_sdcard_target_t current{};
bool offered = false;
lv_obj_t *box = nullptr;
Dialog dialog = Dialog::Notice;
lv_obj_t *progressBar = nullptr;
lv_obj_t *progressLabel = nullptr;
lv_timer_t *progressTimer = nullptr;
std::atomic<unsigned> progress{0};
const char *lastResult = "none";

// The SD driver runs on the monitor task. Only the LVGL timer touches
// widgets while writes are in flight, independently of the slot mutex.
void verifiedSectors(uint32_t verified, uint32_t total)
{
    if (total) {
        const unsigned percent = static_cast<unsigned>(uint64_t(verified) * 96 / total);
        progress = percent > 96 ? 96 : percent;
    }
}

void drawProgress(lv_timer_t *)
{
    if (!progressBar || !progressLabel) {
        return;
    }
    const unsigned value = progress.load();
    const char *stage = value == 100 ? "Verified" : value >= 97 ? "Remounting card" :
                        value ? "Writing and verifying" : "Checking card";
    lv_bar_set_value(progressBar, value, LV_ANIM_OFF);
    lv_label_set_text_fmt(progressLabel, "%s   %u%%", stage, value);
}

void stopProgress()
{
    if (progressTimer) {
        lv_timer_del(progressTimer);
        progressTimer = nullptr;
    }
    progressBar = progressLabel = nullptr;
}

const char *offerButtons[] = {"Cancel", "Format...", ""};
// Keep the destructive action away from the previous tap position.
const char *confirmButtons[] = {"Erase and format", "Cancel", ""};
const char *okButtons[] = {"OK", ""};

void onDialog(lv_event_t *event);

void dismiss()
{
    if (box) {
        stopProgress();
        lv_msgbox_close_async(box);
        box = nullptr;
    }
}

void show(Dialog kind, const char *title, const char *body, const char **buttons = okButtons)
{
    dismiss();
    dialog = kind;
    box = lv_msgbox_create(nullptr, title, body, buttons, false);
    if (!box) {
        return;
    }
    lv_obj_set_width(box, 420);
    if (buttons) {
        lv_obj_t *matrix = lv_msgbox_get_btns(box);
        lv_obj_set_size(matrix, lv_pct(100), 56);
        if (kind == Dialog::Confirm) {
            lv_btnmatrix_set_selected_btn(matrix, 1);
        }
    } else if (kind == Dialog::Progress) {
        progressBar = lv_bar_create(box);
        lv_obj_set_size(progressBar, lv_pct(100), 18);
        lv_bar_set_range(progressBar, 0, 100);
        lv_obj_set_style_bg_color(progressBar, lv_color_hex(0xCBD5E1), LV_PART_MAIN);
        lv_obj_set_style_bg_color(progressBar, lv_color_hex(0x0F766E), LV_PART_INDICATOR);
        progressLabel = lv_label_create(box);
        lv_obj_set_width(progressLabel, lv_pct(100));
        lv_obj_set_style_text_align(progressLabel, LV_TEXT_ALIGN_CENTER, 0);
        drawProgress(nullptr);
        progressTimer = lv_timer_create(drawProgress, 100, nullptr);
    }
    lv_obj_add_event_cb(box, onDialog, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_obj_add_event_cb(box, [](lv_event_t *e) {
        if (lv_event_get_target(e) == box) {
            stopProgress();
            box = nullptr;
        }
    }, LV_EVENT_DELETE, nullptr);
    lv_obj_center(box);
}

bool securityPrompt()
{
#if CONFIG_JC4880_FEATURE_SECURITY
    return device_security::isPromptActive();
#else
    return false;
#endif
}

unsigned capacityMB()
{
    return static_cast<unsigned>(static_cast<uint64_t>(current.sectors) * current.sector_size / 1000000);
}

void offerFormat()
{
    offered = true;
    char body[260];
    std::snprintf(body, sizeof(body),
                  "%u MB SD card. %s\n\nFormatting erases all files and partitions. "
                  "Cancel if you need to recover or back up data.",
                  capacityMB(), current.mounted ? "A readable filesystem is already present." :
                  "No supported FAT filesystem found. The card may be unformatted, damaged or in another format.");
    show(Dialog::Offer, "Format SD card?", body, offerButtons);
}

void onDialog(lv_event_t *event)
{
    if (lv_event_get_current_target(event) != box || dialog == Dialog::Progress) {
        return;
    }
    const auto button = lv_msgbox_get_active_btn(box);
    dismiss();
    if (securityPrompt()) {
        return;
    }
    if (dialog == Dialog::Offer && button == 1) {
        char body[180];
        std::snprintf(body, sizeof(body),
                      "Erase everything on the %u MB SD card and create a new FAT filesystem? "
                      "This cannot be undone.", capacityMB());
        show(Dialog::Confirm, "Erase SD card?", body, confirmButtons);
    } else if (dialog == Dialog::Confirm && button == 0) {
        if (storageBusy()) {
            show(Dialog::Notice, "SD card in use",
                 "Stop recording, playback, games and the web server. Wait for downloads, indexing and updates "
                 "to finish. Then try again in Settings.");
            return;
        }
        progress = 0;
        lastResult = "pending";
        show(Dialog::Progress, "Formatting SD card", "Leave the card inserted and keep the device powered on.", nullptr);
        if (!box || !progressTimer) {
            lastResult = "display-error";
            show(Dialog::Notice, "Format cancelled", "Unable to display progress. Restart the device and try again.");
            return;
        }
        state = State::Formatting;
        xTaskNotifyGive(monitor);
    }
}

// Called with the display lock. Invalidate both steps of a pending
// confirmation on removal, identity change, read error or a new filesystem.
void publish(const bsp_sdcard_target_t &sample, bool healthy)
{
    const bool same = bsp_sdcard_same_target(&current, &sample);
    if (!same || !healthy) {
        if (dialog == Dialog::Offer || dialog == Dialog::Confirm) {
            dismiss();
        }
        offered = false;
    }
    current = sample;
    if (sample.mounted) {
        state = healthy ? State::Mounted : State::Unhealthy;
    } else if (!sample.sectors) {
        state = State::Missing;
    } else {
        state = State::Unrecognized;
        // Require two independent reads. A cancellation lasts for this insertion.
        if (same && !offered && !box && !securityPrompt()) {
#if CONFIG_JC4880_FEATURE_SECURITY
            if (device_security::isLockEnabled(device_security::LockType::Settings)) {
                offered = true;
                show(Dialog::Notice, "SD card detected",
                     "No supported FAT filesystem found. To format the card, unlock Settings and open Hardware.");
                return;
            }
#endif
            offerFormat();
        }
    }
}

bsp_sdcard_target_t probe()
{
    // This slot has no card-detect pin. Missing media is a normal poll.
    const auto previous = esp_log_level_get("sdmmc_periph");
    const auto common = esp_log_level_get("sdmmc_common");
    const auto vfs = esp_log_level_get("vfs_fat_sdmmc");
    esp_log_level_set("sdmmc_periph", ESP_LOG_NONE);
    esp_log_level_set("sdmmc_common", ESP_LOG_NONE);
    esp_log_level_set("vfs_fat_sdmmc", ESP_LOG_NONE);
    bsp_sdcard_target_t sample{};
    bsp_sdcard_probe(&sample);
    esp_log_level_set("sdmmc_periph", previous);
    esp_log_level_set("sdmmc_common", common);
    esp_log_level_set("vfs_fat_sdmmc", vfs);
    return sample;
}

void monitorTask(void *)
{
    uint8_t failures = 0;
    for (;;) {
        std::unique_lock<std::mutex> slotLock(sdcardSlotMutex);
        if (state == State::Formatting) {
            // The BSP reinitializes the card and checks CID, capacity and
            // filesystem again in the exact session that will run f_mkfs.
            ESP_LOGI("sdcard", "Checking %u MB card before format (profile %u)", capacityMB(), current.profile);
            const esp_err_t result = bsp_sdcard_format(&current, verifiedSectors);
            if (result == ESP_OK) {
                progress = 97;
                vTaskDelay(pdMS_TO_TICKS(200));
            }
            auto sample = probe();
            // Give slow cards time to become ready. Retry mounting only,
            // never repeat a format or continue on another card.
            for (unsigned i = 0; result == ESP_OK && !sample.mounted && i < 2; ++i) {
                auto identity = current;
                identity.mounted = false;
                if (sample.sectors && !bsp_sdcard_same_target(&identity, &sample)) {
                    break;
                }
                progress = 98 + i;
                vTaskDelay(pdMS_TO_TICKS(400));
                sample = probe();
            }
            const bool unchanged = bsp_sdcard_same_target(&current, &sample);
            auto expected = current;
            expected.mounted = true;
            const bool verified = bsp_sdcard_same_target(&expected, &sample);
            failures = 0;
            if (result == ESP_OK && verified) {
                progress = 100;
                vTaskDelay(pdMS_TO_TICKS(500));
            }
            bsp_display_lock(0);
            dismiss();
            current = {};
            publish(sample, true);
            offered = unchanged;
            if (result != ESP_OK) {
                lastResult = esp_err_to_name(result);
                ESP_LOGW("sdcard", "Format failed or cancelled: %s", esp_err_to_name(result));
                const char *reason = "Card I/O failed. Check the card and its contacts.";
                if (result == ESP_ERR_INVALID_RESPONSE) {
                    reason = "The card did not retain the data written to it. It may be read-only or failing.";
                } else if (result == ESP_ERR_INVALID_STATE) {
                    reason = "The card or its filesystem changed. Formatting was cancelled.";
                } else if (result == ESP_ERR_TIMEOUT) {
                    reason = "The card stopped responding. Check its contacts or try a different card.";
                } else if (result == ESP_ERR_NO_MEM) {
                    reason = "Insufficient memory. Close other apps and try again.";
                } else if (result == ESP_ERR_NOT_ALLOWED) {
                    reason = "The card is write protected.";
                }
                char message[220];
                std::snprintf(message, sizeof(message), "%s\n\n%s (%u%%)", reason, lastResult, progress.load());
                show(Dialog::Notice, "Format not completed", message);
            } else if (!verified) {
                lastResult = "remount-failed";
                show(Dialog::Notice, "Check SD card", "Formatting finished but the card could not be remounted.");
            } else {
                lastResult = "verified";
                show(Dialog::Notice, "SD card ready", "The card was formatted and mounted successfully.");
            }
            bsp_display_unlock();
        } else {
            auto sample = current;
            if (bsp_sdcard) {
                // A busy card may miss one status command. Avoid unmounting
                // the filesystem until three independent checks have failed.
                if (sdmmc_get_status(bsp_sdcard) == ESP_OK) {
                    failures = 0;
                } else if (++failures >= 3) {
                    ESP_ERROR_CHECK_WITHOUT_ABORT(bsp_sdcard_unmount());
                    failures = 0;
                    sample = {};
                }
            } else {
                sample = probe();
            }
            bsp_display_lock(0);
            // Confirmation may have arrived while the slot was being polled.
            if (state != State::Formatting || failures || !bsp_sdcard_same_target(&current, &sample)) {
                if (state == State::Formatting) {
                    lastResult = "card-changed";
                    show(Dialog::Notice, "Format cancelled", "The SD card changed or stopped responding.");
                }
                publish(sample, failures == 0);
            }
            bsp_display_unlock();
        }
        slotLock.unlock();
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(bsp_sdcard ? 1000 : 2000));
    }
}
} // namespace

void print_sdcard_detail()
{
    bsp_display_lock(0);
    const State status = state.load();
    const char *name = status == State::Mounted ? "mounted" : status == State::Unrecognized ? "no-fat" :
                       status == State::Formatting ? "formatting" : status == State::Unhealthy ? "unhealthy" : "missing";
    const char *visible = !box ? "none" : dialog == Dialog::Offer ? "offer" : dialog == Dialog::Confirm ? "confirm" :
                          dialog == Dialog::Progress ? "progress" : "notice";
    const auto mb = capacityMB();
    const unsigned percent = progress.load();
    const int bar = progressBar ? lv_bar_get_value(progressBar) : -1;
    const char *result = lastResult;
    bsp_display_unlock();
    printf("[sd-format] card=%s size_mb=%u dialog=%s progress=%u bar=%d result=%s\r\n",
           name, mb, visible, percent, bar, result);
}

void start_sdcard_monitor(bool (*storage_busy)())
{
    storageBusy = storage_busy;
    if (xTaskCreate(monitorTask, "sdcard", 8192, nullptr, 2, &monitor) != pdPASS) {
        ESP_LOGE("sdcard", "Unable to start SD card monitor");
    }
}

extern "C" bool app_storage_is_sdcard_mounted(void)
{
    // Stop new app I/O on the first status failure, well before teardown.
    return state == State::Mounted;
}

extern "C" bool app_storage_ensure_sdcard_available(void)
{
    return app_storage_is_sdcard_mounted();
}

extern "C" bool app_storage_sdcard_needs_format(void)
{
    return state == State::Unrecognized;
}

extern "C" void app_storage_request_sdcard_format(void)
{
    if (box || securityPrompt() || state == State::Formatting) {
        return;
    }
    if (state != State::Mounted && state != State::Unrecognized) {
        show(Dialog::Notice, "SD card unavailable",
             "No responding SD card detected. Check the card, wait a few seconds and try again.");
        return;
    }
    offerFormat();
}

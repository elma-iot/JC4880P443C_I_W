/*
 * SPDX-FileCopyrightText: 2023-2024 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "Camera.hpp"
#include "CameraPhoto.hpp"
#include "CameraSensor.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include "bsp_board_extra.h"
#include "driver/ppa.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

LV_IMG_DECLARE(img_app_camera);

namespace {
using jc_camera::Sensor;
constexpr char tag[] = "Camera";
constexpr int imageWidth = 1280;
constexpr int imageHeight = 720;
constexpr size_t alignment = 128;
constexpr size_t photoBytes = imageWidth * imageHeight * sizeof(uint16_t);
static_assert(sizeof(lv_color_t) == sizeof(uint16_t), "Camera preview requires RGB565");

uint16_t *allocate(size_t bytes)
{
    return static_cast<uint16_t *>(heap_caps_aligned_alloc(alignment, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
}

// PPA scales before rotating. Integer sixteenths produce exact dimensions
// for both axes of the 720p crop without padding a row of LVGL pixels.
int scaleFor(int width, int height, int turn)
{
    return std::min((turn & 1 ? height : width) / 80, (turn & 1 ? width : height) / 45);
}

esp_err_t transform(ppa_client_handle_t ppa, const uint16_t *source, uint16_t *out,
                    size_t capacity, int scale, int turn)
{
    static constexpr ppa_srm_rotation_angle_t angles[] = {
        PPA_SRM_ROTATION_ANGLE_0, PPA_SRM_ROTATION_ANGLE_270,
        PPA_SRM_ROTATION_ANGLE_180, PPA_SRM_ROTATION_ANGLE_90
    };
    if (scale < 1 || scale > 16 || turn < 0 || turn > 3) return ESP_ERR_INVALID_ARG;
    ppa_srm_oper_config_t op = {};
    op.in.buffer = source;
    op.in.pic_w = Sensor::width;
    op.in.pic_h = Sensor::height;
    op.in.block_offset_x = (Sensor::width - imageWidth) / 2;
    op.in.block_offset_y = (Sensor::height - imageHeight) / 2;
    op.in.block_w = imageWidth;
    op.in.block_h = imageHeight;
    op.in.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
    op.out.buffer = out;
    op.out.buffer_size = capacity;
    op.out.pic_w = (turn & 1 ? 45 : 80) * scale;
    op.out.pic_h = (turn & 1 ? 80 : 45) * scale;
    op.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
    op.rotation_angle = angles[turn];
    op.scale_x = op.scale_y = scale / 16.0f;
    op.mode = PPA_TRANS_MODE_BLOCKING;
    return ppa_do_scale_rotate_mirror(ppa, &op);
}

void labelStyle(lv_obj_t *obj, const lv_font_t *font)
{
    lv_obj_set_style_text_font(obj, font, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(0xF4F6FA), 0);
    lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, 0);
}
} // namespace

Camera::Camera() : ESP_Brookesia_PhoneApp("Camera", &img_app_camera, true, false, false) {}
Camera::~Camera() { stop(); }

bool Camera::run()
{
    const int width = lv_disp_get_hor_res(nullptr);
    const int height = lv_disp_get_ver_res(nullptr);
    const bool landscape = width > height;
    root = lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, width, height);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(root, lv_color_hex(0x080B10), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    viewTop = 48;
    viewLeft = 0;
    viewWidth = width - (landscape ? 116 : 0);
    viewHeight = height - viewTop - (landscape ? 0 : 116);
    status = lv_label_create(root);
    labelStyle(status, &lv_font_montserrat_18);
    lv_obj_set_width(status, viewWidth - 10);
    lv_obj_set_pos(status, 5, 13);
    lv_label_set_long_mode(status, LV_LABEL_LONG_DOT);

    auto control = [this, width, height, landscape](int offset, int size, const char *symbol) {
        lv_obj_t *button = lv_btn_create(root);
        lv_obj_set_size(button, size, size);
        lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(button, lv_color_hex(0x242931), LV_STATE_DEFAULT);
        lv_obj_set_style_bg_color(button, lv_color_hex(0x456581), LV_STATE_PRESSED);
        lv_obj_set_style_shadow_width(button, 0, 0);
        lv_obj_set_style_pad_all(button, 0, 0);
        const int x = landscape ? width - 58 : width / 2 + offset;
        const int y = landscape ? height / 2 + offset : height - 62;
        lv_obj_set_pos(button, x - size / 2, y - size / 2);
        lv_obj_add_event_cb(button, onButton, LV_EVENT_CLICKED, this);
        auto *icon = lv_label_create(button);
        labelStyle(icon, &lv_font_montserrat_26);
        lv_label_set_text(icon, symbol);
        lv_obj_center(icon);
        return button;
    };
    rotateButton = control(-140, 62, LV_SYMBOL_REFRESH);
    control(140, 62, LV_SYMBOL_CLOSE);
    shutter = control(0, 84, LV_SYMBOL_IMAGE);
    shutterIcon = lv_obj_get_child(shutter, 0);
    lv_obj_set_style_bg_color(shutter, lv_color_hex(0xFFFFFF), LV_STATE_DEFAULT);
    lv_obj_set_style_bg_color(shutter, lv_color_hex(0x65E2BC), LV_STATE_PRESSED);
    lv_obj_set_style_border_color(shutter, lv_color_hex(0x080B10), 0);
    lv_obj_set_style_border_width(shutter, 4, 0);
    lv_obj_set_style_outline_color(shutter, lv_color_hex(0xF4F6FA), 0);
    lv_obj_set_style_outline_width(shutter, 3, 0);
    lv_obj_set_style_text_color(shutterIcon, lv_color_hex(0x151B24), 0);

    timer = lv_timer_create([](lv_timer_t *t) { static_cast<Camera *>(t->user_data)->tick(); }, 20, this);
    if (!timer) return false;
    start();
    return true;
}

void Camera::start()
{
    if (running.load()) return;
    canvas = lv_canvas_create(root);
    lv_obj_add_flag(canvas, LV_OBJ_FLAG_HIDDEN);
    const int scale = std::max(scaleFor(viewWidth, viewHeight, 0), scaleFor(viewWidth, viewHeight, 1));
    previewBytes = (80 * 45 * scale * scale * sizeof(uint16_t) + alignment - 1) & ~(alignment - 1);
    front = allocate(previewBytes);
    backBuffer = allocate(previewBytes);
    pending = Shot::None;
    result = Result::None;
    stopping = false;
    ready = false;
    state = displayed = State::Starting;
    visibleAngle = -1;
    captured = changed = presented = 0;
    showStatus("Starting camera...");
    lv_obj_add_state(shutter, LV_STATE_DISABLED);
    lv_obj_add_state(rotateButton, LV_STATE_DISABLED);
    running = true;
    if (!front || !backBuffer ||
        xTaskCreatePinnedToCore([](void *arg) {
            auto *app = static_cast<Camera *>(arg);
            app->capture();
            app->running = false;
            vTaskDelete(nullptr);
        }, "camera", 8192, this, 4, nullptr, 1) != pdPASS) {
        running = false;
        state = State::Error;
    }
}

void Camera::stop()
{
    stopping = true;
    while (running.load()) vTaskDelay(1);
    if (canvas) {
        lv_obj_del(canvas);
        canvas = nullptr;
    }
    heap_caps_free(front);
    heap_caps_free(backBuffer);
    front = backBuffer = nullptr;
    ready = false;
}

bool Camera::pause()
{
    if (timer) lv_timer_pause(timer);
    stop();
    return true;
}

bool Camera::resume()
{
    if (!timer) return false;
    if (!canvas) start();
    lv_timer_resume(timer);
    return true;
}

bool Camera::back() { return notifyCoreClosed(); }

bool Camera::close()
{
    if (timer) lv_timer_del(timer);
    timer = nullptr;
    stop();
    root = status = rotateButton = shutter = shutterIcon = nullptr;
    return true;
}

void Camera::showStatus(const char *text, uint32_t duration)
{
    lv_label_set_text(status, text);
    clearAt = duration ? lv_tick_get() + duration : 0;
}

void Camera::rotate()
{
    if (state == State::Live && pending == Shot::None && result == Result::None) {
        angle = (angle.load() + 1) % 4;
        lv_obj_add_state(shutter, LV_STATE_DISABLED);
    }
}

bool Camera::request(Shot shot)
{
    if (state != State::Live || visibleAngle != angle || pending != Shot::None || result != Result::None)
        return false;
    lv_obj_add_state(shutter, LV_STATE_DISABLED);
    lv_obj_add_state(rotateButton, LV_STATE_DISABLED);
    showStatus(shot == Shot::Check ? "Checking JPEG..." : "Saving photo...");
    pending = shot;
    return true;
}

void Camera::onButton(lv_event_t *event)
{
    auto *app = static_cast<Camera *>(lv_event_get_user_data(event));
    auto *button = lv_event_get_target(event);
    if (button == app->rotateButton) {
        app->rotate();
    } else if (button == app->shutter) {
        if (!app->running) {
            app->stop();
            app->start();
        } else {
            app->request(Shot::Save);
        }
    } else {
        app->back();
    }
}

void Camera::diagnostic(const char *command)
{
    if (strcmp(command, "camera.rotate") == 0) rotate();
    if (strcmp(command, "camera.check") == 0) {
        printf("[camera] check=%s\r\n", request(Shot::Check) ? "queued" : "unavailable");
    }
    printf("[camera] live=%s captured=%u presented=%u changes=%u rotation=%d\r\n",
           state == State::Live ? "yes" : "no", captured.load(), presented, changed.load(), visibleAngle * 90);
}

void Camera::tick()
{
    const State current = state.load();
    if (current == State::Error || current == State::Absent) {
        if (displayed != current) {
            displayed = current;
            lv_obj_add_flag(canvas, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_state(rotateButton, LV_STATE_DISABLED);
            lv_label_set_text(shutterIcon, LV_SYMBOL_REFRESH);
            showStatus(current == State::Absent ? "No OV02C10 camera detected" : "Camera unavailable. Tap retry.");
        }
        if (!running) lv_obj_clear_state(shutter, LV_STATE_DISABLED);
        return;
    }
    if (ready.load()) {
        std::swap(front, backBuffer);
        visibleAngle = frameAngle;
        lv_canvas_set_buffer(canvas, front, frameWidth, frameHeight, LV_IMG_CF_TRUE_COLOR);
        lv_obj_set_pos(canvas, viewLeft + (viewWidth - frameWidth) / 2, viewTop + (viewHeight - frameHeight) / 2);
        lv_obj_clear_flag(canvas, LV_OBJ_FLAG_HIDDEN);
        lv_obj_invalidate(canvas);
        ++presented;
        ready = false;
    }
    if (current != State::Live) return;
    if (displayed != current) {
        displayed = current;
        lv_label_set_text(shutterIcon, LV_SYMBOL_IMAGE);
        showStatus("Camera   /   720p");
    }
    const Result completed = result.exchange(Result::None);
    switch (completed) {
        case Result::Saved: {
            char message[60];
            snprintf(message, sizeof(message), "Saved to Gallery   /   %s", filename);
            showStatus(message, 3200);
            break;
        }
        case Result::NoCard: showStatus("Insert a microSD card to save photos", 3600); break;
        case Result::Failed: showStatus("Photo failed. Check camera and storage.", 3600); break;
        case Result::Checked: showStatus("JPEG verified in memory", 1800); break;
        default: break;
    }
    if (clearAt && static_cast<int32_t>(lv_tick_get() - clearAt) >= 0) showStatus("Camera   /   720p");
    if (pending == Shot::None && result == Result::None) {
        lv_obj_clear_state(rotateButton, LV_STATE_DISABLED);
        if (visibleAngle == angle) lv_obj_clear_state(shutter, LV_STATE_DISABLED);
    }
}

void Camera::capture()
{
    Sensor sensor;
    esp_err_t err = sensor.start();
    if (err != ESP_OK) {
        ESP_LOGW(tag, "Sensor start: %s", esp_err_to_name(err));
        state = err == ESP_ERR_NOT_FOUND ? State::Absent : State::Error;
        return;
    }
    ppa_client_config_t config = {};
    config.oper_type = PPA_OPERATION_SRM;
    ppa_client_handle_t ppa = nullptr;
    err = ppa_register_client(&config, &ppa);
    if (err != ESP_OK) {
        ESP_LOGE(tag, "Scaler start: %s", esp_err_to_name(err));
        state = State::Error;
        return;
    }

    int64_t lastFrame = esp_timer_get_time();
    uint32_t previous = 0;
    while (!stopping) {
        const uint16_t *pixels = nullptr;
        err = sensor.acquire(&pixels, 100);
        if (err != ESP_OK) {
            if (err == ESP_ERR_TIMEOUT && esp_timer_get_time() - lastFrame < 1800000) continue;
            ESP_LOGE(tag, "Camera capture: %s", esp_err_to_name(err));
            state = State::Error;
            break;
        }
        lastFrame = esp_timer_get_time();
        const unsigned n = ++captured;
        // Sample pixels without saving or logging image data. A frame counter
        // alone does not distinguish a changing preview from repeated data.
        uint32_t signature = 0;
        for (int y = 26; y < Sensor::height; y += 48) {
            for (int x = 32; x < Sensor::width; x += 64) {
                signature = 33 * signature + pixels[y * Sensor::width + x];
            }
        }
        if (n > 1 && signature != previous) ++changed;
        previous = signature;
        if (n % 5 == 0) sensor.meter(pixels);
        const int turn = angle.load();
        if (!ready && !stopping) {
            const int scale = scaleFor(viewWidth, viewHeight, turn);
            err = transform(ppa, pixels, backBuffer, previewBytes, scale, turn);
            if (err != ESP_OK) {
                sensor.release(pixels);
                ESP_LOGE(tag, "Preview transform: %s", esp_err_to_name(err));
                state = State::Error;
                break;
            }
            frameWidth = (turn & 1 ? 45 : 80) * scale;
            frameHeight = (turn & 1 ? 80 : 45) * scale;
            frameAngle = turn;
            if (n == 1) ESP_LOGI(tag, "First preview %dx%d", frameWidth, frameHeight);
            ready = true;
            state = State::Live;
        }
        const Shot shot = pending.load();
        if (shot == Shot::None || stopping) {
            sensor.release(pixels);
            continue;
        }

        // Return the DMA buffer before JPEG or SD work. The shutter takes
        // the current full-size frame even if the display skipped a refresh.
        std::unique_ptr<uint16_t, decltype(&heap_caps_free)> photo(allocate(photoBytes), heap_caps_free);
        err = photo ? transform(ppa, pixels, photo.get(), photoBytes, 16, turn) : ESP_ERR_NO_MEM;
        sensor.release(pixels);
        if (err == ESP_OK) {
            err = jc_camera::savePhoto(photo.get(), turn & 1 ? imageHeight : imageWidth,
                                       turn & 1 ? imageWidth : imageHeight,
                                       filename, sizeof(filename), shot == Shot::Check);
        }
        ESP_LOGI(tag, "Capture %s: %s", shot == Shot::Check ? "check" : "save", esp_err_to_name(err));
        result = err == ESP_OK ? (shot == Shot::Check ? Result::Checked : Result::Saved)
                               : (err == ESP_ERR_NOT_FOUND ? Result::NoCard : Result::Failed);
        pending = Shot::None;
    }
    ppa_unregister_client(ppa);
    ESP_LOGI(tag, "Stopped after %u frames, %u changes", captured.load(), changed.load());
}

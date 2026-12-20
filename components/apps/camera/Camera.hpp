#pragma once

#include <atomic>
#include "esp_brookesia.hpp"
#include "lvgl.h"

class Camera final : public ESP_Brookesia_PhoneApp {
public:
    Camera();
    ~Camera() override;
    bool run() override;
    bool pause() override;
    bool resume() override;
    bool back() override;
    bool close() override;
    void diagnostic(const char *command);

private:
    enum class State { Starting, Live, Absent, Error };
    enum class Shot { None, Save, Check };
    enum class Result { None, Saved, NoCard, Failed, Checked };

    void start();
    void stop();
    void capture();
    void tick();
    void rotate();
    bool request(Shot shot);
    void showStatus(const char *text, uint32_t duration = 0);
    static void onButton(lv_event_t *event);

    lv_obj_t *root = nullptr;
    lv_obj_t *canvas = nullptr;
    lv_obj_t *status = nullptr;
    lv_obj_t *shutter = nullptr;
    lv_obj_t *rotateButton = nullptr;
    lv_obj_t *shutterIcon = nullptr;
    lv_timer_t *timer = nullptr;
    int viewWidth = 0;
    int viewHeight = 0;
    int viewLeft = 0;
    int viewTop = 0;
    uint32_t clearAt = 0;
    State displayed = State::Error;
    unsigned presented = 0;
    int visibleAngle = -1;

    // The worker owns the back buffer until ready is set. Only LVGL
    // swaps buffers and releases the previous front for the next frame.
    uint16_t *front = nullptr;
    uint16_t *backBuffer = nullptr;
    size_t previewBytes = 0;
    int frameWidth = 0;
    int frameHeight = 0;
    int frameAngle = 0;
    char filename[20] = {};
    std::atomic<bool> running{false}, stopping{false}, ready{false};
    std::atomic<int> angle{0};
    std::atomic<unsigned> captured{0}, changed{0};
    std::atomic<State> state{State::Starting};
    std::atomic<Shot> pending{Shot::None};
    std::atomic<Result> result{Result::None};
};

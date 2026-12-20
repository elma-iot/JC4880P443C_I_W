#include "CameraSensor.hpp"

#include <algorithm>
#include <cmath>
#include <new>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "bsp/esp-bsp.h"
#include "driver/i2c_master.h"
#include "driver/isp_core.h"
#include "driver/isp_gamma.h"
#include "driver/isp_ccm.h"
#include "esp_attr.h"
#include "esp_cam_ctlr.h"
#include "esp_cam_ctlr_csi.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

// Only use Espressif's sensor register tables. The BSP already owns the bus
// and the display's MIPI supply, both of which must survive closing Camera.
#ifdef BIT
#undef BIT
#endif
#include "ov02c10_settings.h"

namespace jc_camera {
namespace {
constexpr char tag[] = "CameraSensor";
constexpr uint8_t address = 0x36;
constexpr uint16_t expectedId = 0x5602;
constexpr int i2cTimeoutMs = 50;
constexpr int frameCount = 2;
constexpr size_t frameBytes = Sensor::width * Sensor::height * sizeof(uint16_t);
constexpr size_t alignment = CONFIG_CACHE_L2_CACHE_LINE_SIZE;
static_assert(frameBytes % alignment == 0);

// Match ov02c10_format_info[0]. The vendor constant is already a lane
// bit rate, which is also what the IDF CSI controller expects.
constexpr int laneMbps = OV02C10_MIPI_CSI_LINE_RATE_800x640_50FPS / 1000000;

bool IRAM_ATTR frameDone(esp_cam_ctlr_handle_t, esp_cam_ctlr_trans_t *trans, void *ctx)
{
    BaseType_t wake = pdFALSE;
    xQueueSendFromISR(static_cast<QueueHandle_t>(ctx), &trans->buffer, &wake);
    return wake == pdTRUE;
}

uint32_t gammaCurve(uint32_t x)
{
    return static_cast<uint32_t>(255.0f * std::pow(x / 255.0f, 0.518f) + 0.5f);
}
} // namespace

struct Sensor::State {
    i2c_master_dev_handle_t device = nullptr;
    esp_cam_ctlr_handle_t csi = nullptr;
    isp_proc_handle_t isp = nullptr;
    QueueHandle_t ready = nullptr;
    uint16_t *frames[frameCount] = {};
    bool held[frameCount] = {};
    bool identified = false;
    bool csiEnabled = false;
    bool csiStarted = false;
    bool ispEnabled = false;
    bool gammaEnabled = false;
    bool ccmEnabled = false;
    int exposure = 1000; // equivalent lines at unity gain
    int redGain = 384, blueGain = 384; // Q8 with green at unity

    ~State()
    {
        if (identified) {
            write(0x0100, 0);
        }
        if (csiStarted) esp_cam_ctlr_stop(csi);
        if (ccmEnabled) esp_isp_ccm_disable(isp);
        if (gammaEnabled) esp_isp_gamma_disable(isp);
        if (ispEnabled) esp_isp_disable(isp);
        if (isp) esp_isp_del_processor(isp);
        if (csiEnabled) esp_cam_ctlr_disable(csi);
        if (csi) esp_cam_ctlr_del(csi);
        if (ready) vQueueDelete(ready);
        for (auto *frame : frames) heap_caps_free(frame);
        if (device) i2c_master_bus_rm_device(device);
    }

    esp_err_t read(uint16_t reg, uint8_t *value)
    {
        const uint8_t bytes[] = {uint8_t(reg >> 8), uint8_t(reg)};
        return i2c_master_transmit_receive(device, bytes, sizeof(bytes), value, 1, i2cTimeoutMs);
    }

    esp_err_t write(uint16_t reg, uint8_t value)
    {
        const uint8_t bytes[] = {uint8_t(reg >> 8), uint8_t(reg), value};
        return i2c_master_transmit(device, bytes, sizeof(bytes), i2cTimeoutMs);
    }

    template<size_t N>
    esp_err_t configure(const ov02c10_reginfo_t (&table)[N])
    {
        for (const auto &entry : table) {
            if (entry.reg == OV02C10_REG_END) break;
            if (entry.reg == OV02C10_REG_DELAY) {
                vTaskDelay(pdMS_TO_TICKS(entry.val) + 1);
            } else {
                ESP_RETURN_ON_ERROR(write(entry.reg, entry.val), tag, "Register 0x%04x", entry.reg);
            }
        }
        return ESP_OK;
    }

    esp_err_t setExposure(int equivalentLines)
    {
        // Keep exposure below VTS (1164 lines). Prefer a longer shutter
        // over amplifying the sensor's noise in bright light.
        constexpr int maxLines = 1132;
        int gain = 1;
        while (gain < 8 && equivalentLines > maxLines * gain) gain *= 2;
        const int lines = equivalentLines / gain;
        ESP_RETURN_ON_ERROR(write(OV02C10_REG_SHUTTER_TIME_M, lines >> 8), tag, "Exposure high");
        ESP_RETURN_ON_ERROR(write(OV02C10_REG_SHUTTER_TIME_L, lines & 0xff), tag, "Exposure low");
        ESP_RETURN_ON_ERROR(write(OV02C10_REG_ANG_COARSE_GAIN, gain), tag, "Analog gain");
        exposure = equivalentLines;
        return ESP_OK;
    }

    esp_err_t setWhiteBalance()
    {
        // On P4 revisions before 3.0 the separate WBG block is unavailable.
        // As in esp_video, apply channel gains to the input columns of the
        // color matrix supplied in ov02c10_default.json.
        static constexpr float matrix[3][3] = {
            { 1.408f, -0.094f, -0.314f},
            {-0.130f,  1.280f, -0.150f},
            {-0.072f, -0.173f,  1.245f},
        };
        esp_isp_ccm_config_t wb = {};
        for (int i = 0; i < 3; ++i) {
            wb.matrix[i][0] = matrix[i][0] * redGain / 256.0f;
            wb.matrix[i][1] = matrix[i][1];
            wb.matrix[i][2] = matrix[i][2] * blueGain / 256.0f;
        }
        wb.saturation = true;
        return esp_isp_ccm_configure(isp, &wb);
    }

    esp_err_t setupIsp()
    {
        esp_isp_processor_cfg_t cfg = {};
        cfg.clk_hz = 80000000;
        cfg.input_data_source = ISP_INPUT_DATA_SOURCE_CSI;
        cfg.input_data_color_type = ISP_COLOR_RAW10;
        cfg.output_data_color_type = ISP_COLOR_RGB565;
        cfg.has_line_start_packet = true;
        cfg.has_line_end_packet = true;
        cfg.h_res = width;
        cfg.v_res = height;
        cfg.bayer_order = COLOR_RAW_ELEMENT_ORDER_GBRG;
        ESP_RETURN_ON_ERROR(esp_isp_new_processor(&cfg, &isp), tag, "ISP allocation");
        ESP_RETURN_ON_ERROR(esp_isp_enable(isp), tag, "ISP enable");
        ispEnabled = true;

        isp_gamma_curve_points_t curve = {};
        ESP_RETURN_ON_ERROR(esp_isp_gamma_fill_curve_points(gammaCurve, &curve), tag, "Gamma curve");
        for (auto channel : {COLOR_COMPONENT_R, COLOR_COMPONENT_G, COLOR_COMPONENT_B}) {
            ESP_RETURN_ON_ERROR(esp_isp_gamma_configure(isp, channel, &curve), tag, "Gamma setup");
        }
        ESP_RETURN_ON_ERROR(esp_isp_gamma_enable(isp), tag, "Gamma enable");
        gammaEnabled = true;

        ESP_RETURN_ON_ERROR(setWhiteBalance(), tag, "White balance setup");
        ESP_RETURN_ON_ERROR(esp_isp_ccm_enable(isp), tag, "White balance enable");
        ccmEnabled = true;
        return ESP_OK;
    }

    esp_err_t submit(uint16_t *frame)
    {
        esp_cam_ctlr_trans_t t = {};
        t.buffer = frame;
        t.buflen = t.received_size = frameBytes;
        return esp_cam_ctlr_receive(csi, &t, 0);
    }

    esp_err_t open()
    {
        const auto bus = bsp_i2c_get_handle();
        ESP_RETURN_ON_FALSE(bus, ESP_ERR_INVALID_STATE, tag, "Board I2C unavailable");
        ESP_RETURN_ON_ERROR(i2c_master_probe(bus, address, i2cTimeoutMs), tag, "No camera at 0x36");
        i2c_device_config_t dev = {};
        dev.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        dev.device_address = address;
        dev.scl_speed_hz = 100000;
        ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dev, &device), tag, "I2C device");
        uint8_t hi = 0, lo = 0;
        ESP_RETURN_ON_ERROR(read(OV02C10_REG_SENSOR_ID_H, &hi), tag, "Read ID high");
        ESP_RETURN_ON_ERROR(read(OV02C10_REG_SENSOR_ID_L, &lo), tag, "Read ID low");
        const uint16_t id = (hi << 8) | lo;
        ESP_LOGI(tag, "Sensor at 0x36, PID 0x%04x", id);
        ESP_RETURN_ON_FALSE(id == expectedId, ESP_ERR_NOT_SUPPORTED, tag, "Unrecognized sensor");
        identified = true;
        ESP_RETURN_ON_ERROR(configure(ov02c10_mipi_reset_regs), tag, "Sensor reset");
        ESP_RETURN_ON_ERROR(configure(ov02c10_input_24M_MIPI_1lane_raw10_1288x728_30fps), tag, "Sensor mode");
        ESP_RETURN_ON_ERROR(setExposure(exposure), tag, "Initial exposure");

        ready = xQueueCreate(frameCount, sizeof(uint16_t *));
        if (!ready) return ESP_ERR_NO_MEM;
        for (auto &frame : frames) {
            frame = static_cast<uint16_t *>(heap_caps_aligned_alloc(
                alignment, frameBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (!frame) return ESP_ERR_NO_MEM;
        }

        esp_cam_ctlr_csi_config_t cfg = {};
        cfg.h_res = width;
        cfg.v_res = height;
        cfg.data_lane_num = 1;
        cfg.lane_bit_rate_mbps = laneMbps;
        cfg.input_data_color_type = CAM_CTLR_COLOR_RAW10;
        cfg.output_data_color_type = CAM_CTLR_COLOR_RGB565;
        cfg.queue_items = frameCount;
        // When the worker holds both frames, IDF receives into its private
        // backup buffer. Only a released buffer may re-enter the DMA queue.
        cfg.bk_buffer_dis = false;
        ESP_RETURN_ON_ERROR(esp_cam_new_csi_ctlr(&cfg, &csi), tag, "CSI allocation");
        esp_cam_ctlr_evt_cbs_t callbacks = {};
        callbacks.on_trans_finished = frameDone;
        ESP_RETURN_ON_ERROR(esp_cam_ctlr_register_event_callbacks(csi, &callbacks, ready), tag, "CSI callbacks");
        ESP_RETURN_ON_ERROR(esp_cam_ctlr_enable(csi), tag, "CSI enable");
        csiEnabled = true;
        ESP_RETURN_ON_ERROR(setupIsp(), tag, "ISP setup");
        for (auto *frame : frames) {
            ESP_RETURN_ON_ERROR(submit(frame), tag, "Queue frame");
        }
        // IDF marks the controller started before configuring DMA. Also
        // request a stop during rollback if that last part of startup fails.
        csiStarted = true;
        ESP_RETURN_ON_ERROR(esp_cam_ctlr_start(csi), tag, "CSI start");
        ESP_RETURN_ON_ERROR(write(0x4800, 0x64), tag, "Line sync");
        ESP_RETURN_ON_ERROR(write(0x0100, 1), tag, "Stream on");
        ESP_LOGI(tag, "OV02C10 %dx%d RAW10 GBRG, one lane at %d Mbps", width, height, laneMbps);
        return ESP_OK;
    }
};

Sensor::~Sensor()
{
    delete state_;
}

esp_err_t Sensor::start()
{
    if (state_) return ESP_ERR_INVALID_STATE;
    state_ = new (std::nothrow) State;
    if (!state_) return ESP_ERR_NO_MEM;
    const auto err = state_->open();
    if (err != ESP_OK) {
        delete state_;
        state_ = nullptr;
    }
    return err;
}

esp_err_t Sensor::acquire(const uint16_t **pixels, uint32_t timeoutMs)
{
    if (!pixels) return ESP_ERR_INVALID_ARG;
    *pixels = nullptr;
    if (!state_) return ESP_ERR_INVALID_STATE;
    uint16_t *frame = nullptr;
    if (xQueueReceive(state_->ready, &frame, pdMS_TO_TICKS(timeoutMs)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    for (int i = 0; i < frameCount; ++i) {
        if (state_->frames[i] == frame) {
            state_->held[i] = true;
            *pixels = frame;
            return ESP_OK;
        }
    }
    return ESP_ERR_INVALID_STATE;
}

void Sensor::release(const uint16_t *pixels)
{
    if (!state_ || !pixels) return;
    for (int i = 0; i < frameCount; ++i) {
        if (state_->frames[i] == pixels && state_->held[i]) {
            state_->held[i] = false;
            ESP_ERROR_CHECK_WITHOUT_ABORT(state_->submit(state_->frames[i]));
            return;
        }
    }
}

void Sensor::meter(const uint16_t *pixels)
{
    if (!state_ || !pixels) return;
    // Sample the interior, excluding highlights and saturated colors from
    // the white reference. Use all samples for auto exposure.
    int luminance = 0, samples = 0, red = 0, green = 0, blue = 0, neutral = 0;
    for (int y = height / 10; y < height * 9 / 10; y += 16) {
        for (int x = width / 10; x < width * 9 / 10; x += 16) {
            const uint16_t p = pixels[y * width + x];
            const int r = (p >> 11) * 255 / 31;
            const int g = ((p >> 5) & 63) * 255 / 63;
            const int b = (p & 31) * 255 / 31;
            luminance += (r + 2 * g + b) / 4;
            ++samples;
            if (g > 48 && g < 205 && std::abs(r - g) < g / 3 && std::abs(b - g) < g / 3) {
                red += r;
                green += g;
                blue += b;
                ++neutral;
            }
        }
    }

    const int level = luminance / samples;
    if (std::abs(level - 115) > 8) {
        const int step = std::clamp(115 - level, -48, 64);
        const int next = std::clamp(state_->exposure * (128 + step) / 128, 8, 1132 * 8);
        if (next != state_->exposure) state_->setExposure(next);
    }
    if (neutral > 40) {
        const auto adjust = [green](int gain, int channel) {
            return std::clamp(gain + gain * (green - channel) / (4 * channel), 224, 640);
        };
        state_->redGain = adjust(state_->redGain, red);
        state_->blueGain = adjust(state_->blueGain, blue);
        ESP_ERROR_CHECK_WITHOUT_ABORT(state_->setWhiteBalance());
    }
}

} // namespace jc_camera

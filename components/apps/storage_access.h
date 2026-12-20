#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

bool app_storage_is_sdcard_mounted(void);
bool app_storage_ensure_sdcard_available(void);
bool app_storage_sdcard_needs_format(void);
// Show the confirmation dialog. Call only from an LVGL event handler.
void app_storage_request_sdcard_format(void);

#ifdef __cplusplus
}
#endif
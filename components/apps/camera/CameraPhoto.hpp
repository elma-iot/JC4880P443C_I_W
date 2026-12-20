#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

namespace jc_camera {

// The caller keeps the tightly packed RGB565 frame stable until return.
// A saved basename needs 13 bytes including the terminator. An encode-only
// check never mounts the card and can pass nullptr for savedName.
esp_err_t savePhoto(const uint16_t *rgb565, int width, int height, char *savedName,
                    size_t nameCapacity, bool encodeOnly = false);

} // namespace jc_camera

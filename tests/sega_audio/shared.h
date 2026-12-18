#pragma once

// SMS Plus audio dependencies without the ESP-IDF and graphics headers.
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER) && !defined(__clang__)
#define __extension__
#define __attribute__(attr)
#endif
#include "cpu/z80.h"
typedef INT8 int8;
typedef INT16 int16;
typedef INT32 int32;
typedef UINT8 uint8;
typedef UINT16 uint16;
typedef UINT32 uint32;
#include "sms.h"
#include "system.h"
#include "vdp.h"
#include "sound/sn76489.h"
#include "sound/sound.h"

// The PSG uses LONG_MIN as the sentinel in a 32-bit field on the P4.
#if LONG_MIN != INT32_MIN
#undef LONG_MIN
#define LONG_MIN INT32_MIN
#endif
#define MESSAGE_INFO(...) ((void)0)
#define MESSAGE_ERROR(...) ((void)0)

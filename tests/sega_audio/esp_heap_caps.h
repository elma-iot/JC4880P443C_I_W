#pragma once

// Run the real PSRAM allocation helpers against the host heap.
#include <stdlib.h>
#define heap_caps_malloc(size, caps) malloc(size)
#define heap_caps_calloc(count, size, caps) calloc(count, size)
#define heap_caps_realloc(ptr, size, caps) realloc(ptr, size)

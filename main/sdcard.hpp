#pragma once

#include <mutex>

// Keep the serial bus diagnostic from sampling a partially initialized slot.
extern std::mutex sdcardSlotMutex;

// Called after LVGL and the boot lock are initialized. The busy check runs
// with the display lock held, never from a filesystem callback.
void start_sdcard_monitor(bool (*storage_busy)());

// Read-only diagnostic. Does not wait for an ongoing format or access the card.
void print_sdcard_detail();

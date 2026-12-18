#pragma once

struct ElmaBoot;

// The last frame remains visible while the launcher is being built.
ElmaBoot *play_elma_boot(int brightness_percent);
// Call with the display locked and the launcher's home screen loaded.
void finish_elma_boot(ElmaBoot *boot);

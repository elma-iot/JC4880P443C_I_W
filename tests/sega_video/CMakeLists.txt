# cmake -S tests/sega_video -B build/sega_video
# cmake --build build/sega_video --config Release
# ctest --test-dir build/sega_video -C Release --output-on-failure
cmake_minimum_required(VERSION 3.20)
project(sega_video LANGUAGES C)
enable_testing()

set(src "${CMAKE_CURRENT_SOURCE_DIR}/../../components/apps/sega_emulator/gwenesis/src")
# The RGB565 renderer uses neither the CPU nor the ESP-IDF runtime.
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/m68k.h" CONTENT "")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/esp_attr.h" CONTENT
    "#if defined(_MSC_VER) && !defined(__clang__)\n#define __attribute__(x)\n#endif\n")
add_executable(video_test video_test.c "${src}/vdp/gwenesis_vdp_gfx.c")
target_compile_features(video_test PRIVATE c_std_11)
target_include_directories(video_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}"
    "${src}/vdp" "${src}/bus" "${src}/io" "${src}/savestate")
foreach(mode progressive interlace2)
    add_test(NAME genesis_${mode} COMMAND video_test ${mode})
endforeach()

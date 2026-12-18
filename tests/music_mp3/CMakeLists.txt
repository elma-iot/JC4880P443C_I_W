# cmake -S tests/music_mp3 -B build/music_mp3
# cmake --build build/music_mp3 --config Release
# ctest --test-dir build/music_mp3 -C Release --output-on-failure
cmake_minimum_required(VERSION 3.20)
project(music_mp3 LANGUAGES C CXX)
enable_testing()

set(components "${CMAKE_CURRENT_SOURCE_DIR}/../../managed_components")
set(player "${components}/chmorgan__esp-audio-player")
set(helix "${components}/chmorgan__esp-libhelix-mp3/libhelix-mp3")
file(GLOB dsp CONFIGURE_DEPENDS "${helix}/real/*.c")
add_executable(mp3_test mp3_test.cpp "${player}/audio_mp3.cpp"
    "${helix}/mp3dec.c" "${helix}/mp3tabs.c" ${dsp})
target_compile_features(mp3_test PRIVATE c_std_11 cxx_std_14)
target_include_directories(mp3_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
    "${player}" "${helix}/pub" "${helix}/real")
if(MSVC)
    target_compile_options(mp3_test PRIVATE /FIesp_heap_caps.h)
    target_compile_definitions(mp3_test PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(mp3_test PRIVATE -include esp_heap_caps.h)
endif()
foreach(test tags boundaries errors)
    add_test(NAME mp3_${test} COMMAND mp3_test ${test})
    set_tests_properties(mp3_${test} PROPERTIES TIMEOUT 10)
endforeach()

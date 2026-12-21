# cmake -S tests/audio_mix -B build/audio_mix
# cmake --build build/audio_mix --config Release
# ctest --test-dir build/audio_mix -C Release --output-on-failure
cmake_minimum_required(VERSION 3.20)
project(audio_mix LANGUAGES C)
enable_testing()

add_executable(audio_mix_test audio_mix_test.c)
target_compile_features(audio_mix_test PRIVATE c_std_11)
target_include_directories(audio_mix_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../common_components/bsp_extra/src")
if(NOT MSVC)
    target_link_libraries(audio_mix_test PRIVATE m)
endif()
foreach(test volume rounding independence headroom packed)
    add_test(NAME audio_mix_${test} COMMAND audio_mix_test ${test})
    set_tests_properties(audio_mix_${test} PROPERTIES TIMEOUT 10)
endforeach()

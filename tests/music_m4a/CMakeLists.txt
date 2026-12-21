# cmake -S tests/music_m4a -B build/music_m4a
# cmake --build build/music_m4a --config Release
# ctest --test-dir build/music_m4a -C Release --output-on-failure
cmake_minimum_required(VERSION 3.20)
project(music_m4a LANGUAGES CXX)
enable_testing()

set(player "${CMAKE_CURRENT_SOURCE_DIR}/../../managed_components/chmorgan__esp-audio-player")
add_executable(m4a_test m4a_test.cpp "${player}/m4a_reader.cpp")
target_compile_features(m4a_test PRIVATE cxx_std_11)
target_include_directories(m4a_test PRIVATE "${player}")
if(MSVC)
    target_compile_definitions(m4a_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
foreach(test reorder passthrough malformed)
    add_test(NAME m4a_${test} COMMAND m4a_test ${test})
    set_tests_properties(m4a_${test} PROPERTIES TIMEOUT 10)
endforeach()

set(M4A_SAMPLE "" CACHE FILEPATH "Optional local M4A with mdat before moov (read-only)")
if(M4A_SAMPLE)
    add_test(NAME m4a_sample COMMAND m4a_test sample "${M4A_SAMPLE}")
    set_tests_properties(m4a_sample PROPERTIES TIMEOUT 30)
endif()

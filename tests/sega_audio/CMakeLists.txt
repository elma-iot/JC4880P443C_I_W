# cmake -S tests/sega_audio -B build/sega_audio
# cmake --build build/sega_audio --config Release
# ctest --test-dir build/sega_audio -C Release --output-on-failure
cmake_minimum_required(VERSION 3.20)
project(sega_audio LANGUAGES C)
enable_testing()

set(sega "${CMAKE_CURRENT_SOURCE_DIR}/../../components/apps/sega_emulator")
add_executable(audio_test audio_test.c
    "${sega}/smsplus/sound/sound.c" "${sega}/smsplus/sound/sn76489.c")
target_compile_features(audio_test PRIVATE c_std_11)
target_include_directories(audio_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
    "${sega}/smsplus" "${sega}/gwenesis/src/bus" "${sega}/gwenesis/src/sound")
foreach(region ntsc pal)
    add_test(NAME sms_${region} COMMAND audio_test sms ${region})
    add_test(NAME genesis_${region} COMMAND audio_test genesis ${region})
endforeach()

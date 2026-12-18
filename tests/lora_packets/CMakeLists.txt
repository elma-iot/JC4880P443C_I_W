# From the repo root with IDF_PATH set to ESP-IDF 5.5.4 and a native compiler:
# cmake -S tests/lora_packets -B build/lora_packets
# cmake --build build/lora_packets --config Release
# ctest --test-dir build/lora_packets -C Release -V
cmake_minimum_required(VERSION 3.20)
project(lora_packets LANGUAGES C CXX)
enable_testing()

set(root "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(mesh "${root}/components/apps/lora_mesh")
file(TO_CMAKE_PATH "$ENV{IDF_PATH}" idf)
set(json "${idf}/components/json/cJSON")
set(tls "${idf}/components/mbedtls/mbedtls")

add_library(mesh_codec STATIC "${mesh}/LoRaMeshPackets.cpp" "${mesh}/LoRaMeshCrypto.cpp"
            "${json}/cJSON.c")
foreach(unit base64 constant_time bignum bignum_core bignum_mod bignum_mod_raw
             ecdh ecp ecp_curves md platform_util sha256)
    target_sources(mesh_codec PRIVATE "${tls}/library/${unit}.c")
endforeach()
target_compile_features(mesh_codec PUBLIC cxx_std_17)
target_compile_definitions(mesh_codec PRIVATE MBEDTLS_CONFIG_FILE="test_mbedtls.h")
target_include_directories(mesh_codec PUBLIC "${mesh}" "${CMAKE_CURRENT_SOURCE_DIR}"
                           PRIVATE "${json}" "${tls}/include")
add_executable(packet_test packet_test.cpp)
target_link_libraries(packet_test PRIVATE mesh_codec)
add_test(NAME lora_packet_codec COMMAND packet_test)
add_executable(ratchet_test ratchet_test.cpp)
target_link_libraries(ratchet_test PRIVATE mesh_codec)
add_test(NAME lora_pairing_and_ratchet COMMAND ratchet_test)

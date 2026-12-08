cmake_minimum_required(VERSION 3.10...3.27)
project(libbladeRF_test_unused_sync C)

set(INCLUDES ${libbladeRF_SOURCE_DIR}/include)
if(MSVC)
    set(INCLUDES ${INCLUDES} ${MSVC_C99_INCLUDES})
endif()

include_directories(${INCLUDES})

add_executable(libbladeRF_test_unused_sync main.c)
target_link_libraries(libbladeRF_test_unused_sync libbladerf_shared)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND BUILD_AD936X)
    add_executable(libbladeRF_test_stream_config EXCLUDE_FROM_ALL test_stream_config.c)
    target_include_directories(libbladeRF_test_stream_config PRIVATE
        ${libbladeRF_SOURCE_DIR}/src ${libbladeRF_BINARY_DIR}/src
        ${BLADERF_HOST_COMMON_INCLUDE_DIRS} ${BLADERF_FW_COMMON_INCLUDE_DIR}
        ${BLADERF_FPGA_COMMON_INCLUDE_DIR} $<TARGET_PROPERTY:ad936x,INCLUDE_DIRECTORIES>)
    target_link_libraries(libbladeRF_test_stream_config libbladerf_shared)
endif()

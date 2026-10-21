cmake_minimum_required(VERSION 3.10...3.27)
project(libbladeRF_test_sync C)

set(TEST_SYNC_INCLUDES
    ${libbladeRF_SOURCE_DIR}/include
    ${BLADERF_HOST_COMMON_INCLUDE_DIRS}
)

if(MSVC)
    set(TEST_SYNC_INCLUDES ${TEST_SYNC_INCLUDES} ${MSVC_C99_INCLUDES})
endif()

set(TEST_SYNC_LIBS libbladerf_shared)

if(NOT MSVC)
    find_package(Threads REQUIRED)
    set(TEST_SYNC_LIBS ${TEST_SYNC_LIBS} ${CMAKE_THREAD_LIBS_INIT})
endif(NOT MSVC)

add_definitions(-DLOGGING_ENABLED=1)

set(SRC
        src/main.c
        src/test.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/conversions.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/log.c
)

if(MSVC)
    set(SRC ${SRC}
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/windows/getopt_long.c
    )
endif()

include_directories(${TEST_SYNC_INCLUDES})
add_executable(libbladeRF_test_sync ${SRC})
target_link_libraries(libbladeRF_test_sync ${TEST_SYNC_LIBS})

if(UNIX AND NOT APPLE)
    add_executable(libbladeRF_test_sync_init src/test_init.c
        ${libbladeRF_SOURCE_DIR}/src/helpers/timeout.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/log.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/conversions.c)
    target_include_directories(libbladeRF_test_sync_init PRIVATE
        ${libbladeRF_SOURCE_DIR}/src
        ${libbladeRF_BINARY_DIR}/src
        ${BLADERF_FW_COMMON_INCLUDE_DIR}
        ${BLADERF_FPGA_COMMON_INCLUDE_DIR})
    target_compile_options(libbladeRF_test_sync_init PRIVATE
        -ffunction-sections -fdata-sections)
    target_link_libraries(libbladeRF_test_sync_init ${CMAKE_THREAD_LIBS_INIT})
    set_target_properties(libbladeRF_test_sync_init PROPERTIES
        LINK_FLAGS "-Wl,--gc-sections")
    add_executable(libbladeRF_test_sync_ts_remaining src/test_ts_remaining.c
        ${libbladeRF_SOURCE_DIR}/src/helpers/timeout.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/log.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/conversions.c)
    target_link_libraries(libbladeRF_test_sync_ts_remaining
        ${CMAKE_THREAD_LIBS_INIT})
    target_include_directories(libbladeRF_test_sync_ts_remaining PRIVATE
        ${libbladeRF_SOURCE_DIR}/src
        ${libbladeRF_BINARY_DIR}/src
        ${BLADERF_FW_COMMON_INCLUDE_DIR}
        ${BLADERF_FPGA_COMMON_INCLUDE_DIR}
        ${LIBUSB_INCLUDE_DIRS})
    target_compile_options(libbladeRF_test_sync_ts_remaining PRIVATE
        -ffunction-sections -fdata-sections)
    set_target_properties(libbladeRF_test_sync_ts_remaining PROPERTIES
        LINK_FLAGS "-Wl,--gc-sections")
    if(ENABLE_BACKEND_LIBUSB)
        add_executable(libbladeRF_test_stream_events src/test_stream_events.c
            ${libbladeRF_SOURCE_DIR}/src/helpers/timeout.c
            ${BLADERF_HOST_COMMON_SOURCE_DIR}/log.c
            ${BLADERF_HOST_COMMON_SOURCE_DIR}/conversions.c)
        target_include_directories(libbladeRF_test_stream_events PRIVATE
            ${libbladeRF_SOURCE_DIR}/src
            ${libbladeRF_BINARY_DIR}/src
            ${BLADERF_FW_COMMON_INCLUDE_DIR}
            ${BLADERF_FPGA_COMMON_INCLUDE_DIR}
            ${LIBUSB_INCLUDE_DIRS})
        target_compile_options(libbladeRF_test_stream_events PRIVATE
            -ffunction-sections -fdata-sections)
        target_link_libraries(libbladeRF_test_stream_events
            ${CMAKE_THREAD_LIBS_INIT} ${LIBUSB_LIBRARIES})
        set_target_properties(libbladeRF_test_stream_events PROPERTIES
            LINK_FLAGS "-Wl,--gc-sections")
    endif()
endif()

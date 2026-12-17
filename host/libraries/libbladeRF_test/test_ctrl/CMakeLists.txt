cmake_minimum_required(VERSION 3.10...3.27)
project(libbladeRF_test_ctrl C)

set(INCLUDES
    ${libbladeRF_SOURCE_DIR}/include
    ${BLADERF_HOST_COMMON_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}/../common/include
)

if(MSVC)
    set(INCLUDES ${INCLUDES} ${MSVC_C99_INCLUDES})
endif()

set(LIBS libbladerf_shared)

if(NOT MSVC)
    find_package(Threads REQUIRED)
    set(LIBS ${LIBS} ${CMAKE_THREAD_LIBS_INIT})
endif(NOT MSVC)

if(BUILD_AD936X AND UNIX AND NOT APPLE)
    add_executable(libbladeRF_test_rx_switchover src/test_rx_switchover.c
        ${libbladeRF_SOURCE_DIR}/src/helpers/version.c
        ${libbladeRF_SOURCE_DIR}/src/board/bladerf2/common.c
        ${BLADERF_FPGA_COMMON_SOURCE_DIR}/bladerf2_common.c
        ${BLADERF_FPGA_COMMON_SOURCE_DIR}/ad936x_helpers.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/conversions.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/range.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/log.c)
    target_include_directories(libbladeRF_test_rx_switchover PRIVATE
        $<TARGET_PROPERTY:ad936x,INCLUDE_DIRECTORIES>
        ${libbladeRF_SOURCE_DIR}/src ${libbladeRF_BINARY_DIR}/src
        ${BLADERF_FW_COMMON_INCLUDE_DIR} ${BLADERF_FPGA_COMMON_INCLUDE_DIR})
    target_compile_definitions(libbladeRF_test_rx_switchover PRIVATE LOGGING_ENABLED=1)
    target_link_libraries(libbladeRF_test_rx_switchover test_rx_crossover)
    add_dependencies(libbladeRF_test_rx_switchover ad936x)
    target_compile_options(libbladeRF_test_rx_switchover PRIVATE
        -ffunction-sections -fdata-sections)
    set_target_properties(libbladeRF_test_rx_switchover PROPERTIES
        LINK_FLAGS "-Wl,--gc-sections")
endif()

set(SRC
        src/main.c
        src/test_bandwidth.c
        src/test_correction.c
        src/test_enable_module.c
        src/test_frequency.c
        src/test_gain.c
        src/test_loopback.c
        src/test_rx_mux.c
        src/test_sampling.c
        src/test_lpf_mode.c
        src/test_samplerate.c
        src/test_threads.c
        src/test_xb200.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/conversions.c
)

if(MSVC)
    set(SRC ${SRC}
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/windows/getopt_long.c
    )
endif()

include_directories(${INCLUDES})
add_executable(libbladeRF_test_ctrl ${SRC})
target_include_directories(libbladeRF_test_ctrl PRIVATE ${libbladeRF_SOURCE_DIR}/src)
target_compile_definitions(libbladeRF_test_ctrl PRIVATE
    BLADERF_TEST_STREAM_COUNTERS)
target_link_libraries(libbladeRF_test_ctrl test_rx_crossover ${LIBS})

if(UNIX)
    add_executable(libbladeRF_test_thread_launch src/test_thread_launch.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/conversions.c)
    target_link_libraries(libbladeRF_test_thread_launch ${LIBS})

    add_executable(libbladeRF_test_config_lock src/test_config_lock.c
        ${libbladeRF_SOURCE_DIR}/src/driver/fpga_trigger.c)
    target_include_directories(libbladeRF_test_config_lock PRIVATE
        ${libbladeRF_SOURCE_DIR}/src)
    target_link_libraries(libbladeRF_test_config_lock ${LIBS})
endif()

if(UNIX AND NOT APPLE)
    add_executable(libbladeRF_test_frequency_range src/test_frequency_range.c
        ${libbladeRF_SOURCE_DIR}/src/bladerf.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/log.c)
    target_include_directories(libbladeRF_test_frequency_range PRIVATE
        ${libbladeRF_SOURCE_DIR}/src ${libbladeRF_BINARY_DIR}/src
        ${BLADERF_FW_COMMON_INCLUDE_DIR} ${BLADERF_FPGA_COMMON_INCLUDE_DIR})
    target_compile_options(libbladeRF_test_frequency_range PRIVATE
        -ffunction-sections -fdata-sections)
    target_compile_definitions(libbladeRF_test_frequency_range PRIVATE
        LOGGING_ENABLED=1)
    target_link_libraries(libbladeRF_test_frequency_range
        ${CMAKE_THREAD_LIBS_INIT})
    set_target_properties(libbladeRF_test_frequency_range PROPERTIES
        LINK_FLAGS "-Wl,--gc-sections")
    add_executable(libbladeRF_test_lms_dc
        src/test_lms_dc.c ${BLADERF_FPGA_COMMON_SOURCE_DIR}/lms.c
        ${libbladeRF_SOURCE_DIR}/src/board/bladerf1/calibration.c)
    target_include_directories(libbladeRF_test_lms_dc PRIVATE
        ${libbladeRF_SOURCE_DIR}/src
        ${libbladeRF_BINARY_DIR}/src
        ${BLADERF_FW_COMMON_INCLUDE_DIR}
        ${BLADERF_FPGA_COMMON_INCLUDE_DIR})
    target_compile_options(libbladeRF_test_lms_dc PRIVATE
        -ffunction-sections -fdata-sections)
    set_target_properties(libbladeRF_test_lms_dc PROPERTIES
        LINK_FLAGS "-Wl,--gc-sections")
endif()

if(BUILD_AD936X)
    if(UNIX AND NOT APPLE)
        add_executable(libbladeRF_test_gain_mode_failures
            src/test_gain_mode_failures.c
            ${BLADERF_HOST_COMMON_SOURCE_DIR}/range.c
            ${BLADERF_FPGA_COMMON_SOURCE_DIR}/ad936x_helpers.c
            ${BLADERF_FPGA_COMMON_SOURCE_DIR}/bladerf2_common.c)
        target_include_directories(libbladeRF_test_gain_mode_failures PRIVATE
            $<TARGET_PROPERTY:ad936x,INCLUDE_DIRECTORIES>
            ${libbladeRF_SOURCE_DIR}/src ${libbladeRF_BINARY_DIR}/src
            ${BLADERF_FW_COMMON_INCLUDE_DIR} ${BLADERF_FPGA_COMMON_INCLUDE_DIR})
        target_compile_definitions(libbladeRF_test_gain_mode_failures PRIVATE
            LOGGING_ENABLED=1)
        target_compile_options(libbladeRF_test_gain_mode_failures PRIVATE
            -ffunction-sections -fdata-sections)
        target_link_libraries(libbladeRF_test_gain_mode_failures ad936x)
        set_target_properties(libbladeRF_test_gain_mode_failures PROPERTIES
            LINK_FLAGS "-Wl,--gc-sections,--wrap=spi_read,--wrap=spi_write,--wrap=clk_get_rate")
        if(ENABLE_BACKEND_LIBUSB)
            add_executable(libbladeRF_test_close src/test_close.c
                ${libbladeRF_SOURCE_DIR}/src/bladerf.c
                ${libbladeRF_SOURCE_DIR}/src/board/bladerf2/common.c
                ${BLADERF_HOST_COMMON_SOURCE_DIR}/conversions.c
                ${BLADERF_FPGA_COMMON_SOURCE_DIR}/ad936x_helpers.c
                ${BLADERF_FPGA_COMMON_SOURCE_DIR}/bladerf2_common.c)
            target_include_directories(libbladeRF_test_close PRIVATE
                $<TARGET_PROPERTY:ad936x,INCLUDE_DIRECTORIES>
                ${libbladeRF_SOURCE_DIR}/src ${libbladeRF_BINARY_DIR}/src
                ${BLADERF_FW_COMMON_INCLUDE_DIR}
                ${BLADERF_FPGA_COMMON_INCLUDE_DIR} ${LIBUSB_INCLUDE_DIRS})
            target_compile_definitions(libbladeRF_test_close PRIVATE
                LOGGING_ENABLED=1 log_write=close_log_write)
            target_compile_options(libbladeRF_test_close PRIVATE
                -ffunction-sections -fdata-sections)
            target_link_libraries(libbladeRF_test_close
                bladerf_test_cleanup ad936x ${LIBUSB_LIBRARIES}
                ${CMAKE_THREAD_LIBS_INIT}
                "-Wl,--wrap=gpio_set_value,--wrap=sync_deinit,--wrap=pthread_cond_wait")
            set_target_properties(libbladeRF_test_close PROPERTIES
                LINK_FLAGS "-Wl,--gc-sections")
        endif()
        foreach(fixture rfic_queue tuning_mode)
            add_executable(libbladeRF_test_${fixture}
                src/test_${fixture}.c ${BLADERF_HOST_COMMON_SOURCE_DIR}/log.c
                ${BLADERF_HOST_COMMON_SOURCE_DIR}/conversions.c
                ${libbladeRF_SOURCE_DIR}/src/bladerf.c
                ${libbladeRF_SOURCE_DIR}/src/board/bladerf2/common.c)
            target_include_directories(libbladeRF_test_${fixture} PRIVATE
                $<TARGET_PROPERTY:ad936x,INCLUDE_DIRECTORIES>
                ${libbladeRF_SOURCE_DIR}/src
                ${libbladeRF_BINARY_DIR}/src
                ${BLADERF_FW_COMMON_INCLUDE_DIR}
                ${BLADERF_FPGA_COMMON_INCLUDE_DIR}
                ${LIBUSB_INCLUDE_DIRS})
            target_compile_options(libbladeRF_test_${fixture} PRIVATE
                -ffunction-sections -fdata-sections)
            target_compile_definitions(libbladeRF_test_${fixture} PRIVATE
                LOGGING_ENABLED=1)
            target_link_libraries(libbladeRF_test_${fixture}
                ${CMAKE_THREAD_LIBS_INIT})
            set_target_properties(libbladeRF_test_${fixture} PROPERTIES
                LINK_FLAGS "-Wl,--gc-sections")
        endforeach()
        target_sources(libbladeRF_test_rfic_queue PRIVATE
            ${BLADERF_FPGA_COMMON_SOURCE_DIR}/bladerf2_common.c
            ${BLADERF_HOST_COMMON_SOURCE_DIR}/range.c)
        target_compile_definitions(libbladeRF_test_tuning_mode PRIVATE
            BLADERF_TEST_STREAM_ADMISSION)
        target_link_libraries(libbladeRF_test_tuning_mode m)
        target_sources(libbladeRF_test_tuning_mode PRIVATE
            ${libbladeRF_SOURCE_DIR}/src/device_calibration.c
            ${libbladeRF_SOURCE_DIR}/src/streaming/sync.c
            ${libbladeRF_SOURCE_DIR}/src/streaming/sync_worker.c
            ${libbladeRF_SOURCE_DIR}/src/streaming/async.c
            ${libbladeRF_SOURCE_DIR}/src/helpers/version.c
            ${libbladeRF_SOURCE_DIR}/src/helpers/timeout.c
            ${BLADERF_FPGA_COMMON_SOURCE_DIR}/ad936x_params.c
            ${BLADERF_FPGA_COMMON_SOURCE_DIR}/bladerf2_common.c
            ${BLADERF_HOST_COMMON_SOURCE_DIR}/range.c)
    endif()
    add_executable(libbladeRF_test_rfic_port
        src/test_rfic_port.c
        ${BLADERF_FPGA_COMMON_SOURCE_DIR}/ad936x_helpers.c
        ${BLADERF_FPGA_COMMON_SOURCE_DIR}/bladerf2_common.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/range.c)
    target_include_directories(libbladeRF_test_rfic_port PRIVATE
        $<TARGET_PROPERTY:ad936x,INCLUDE_DIRECTORIES>
        ${BLADERF_FPGA_COMMON_INCLUDE_DIR})
endif()

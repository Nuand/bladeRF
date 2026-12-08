cmake_minimum_required(VERSION 3.10...3.27)
project(libbladeRF_test_open C)

set(INCLUDES
    ${libbladeRF_SOURCE_DIR}/include
    ${BLADERF_HOST_COMMON_INCLUDE_DIRS}
)

if(MSVC)
    set(INCLUDES ${INCLUDES} ${MSVC_C99_INCLUDES})
endif()

set(SRC src/main.c ${BLADERF_HOST_COMMON_SOURCE_DIR}/conversions.c)

if(MSVC)
    set(SRC ${SRC}
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/windows/getopt_long.c
    )
endif()

include_directories(${INCLUDES})
add_executable(libbladeRF_test_open ${SRC})
target_link_libraries(libbladeRF_test_open libbladerf_shared)


if(BUILD_AD936X AND UNIX AND NOT APPLE)
    get_target_property(cleanup_sources libbladerf_shared SOURCES)
    list(FILTER cleanup_sources INCLUDE REGEX "[.](c|cc|cpp|cxx)$")
    foreach(source IN LISTS cleanup_sources)
        if(NOT IS_ABSOLUTE "${source}" AND NOT source MATCHES "^[$]<")
            list(APPEND cleanup_paths "${libbladeRF_SOURCE_DIR}/${source}")
        else()
            list(APPEND cleanup_paths "${source}")
        endif()
    endforeach()
    add_library(bladerf_test_cleanup STATIC ${cleanup_paths})
    target_include_directories(bladerf_test_cleanup PRIVATE
        $<TARGET_PROPERTY:libbladerf_shared,INCLUDE_DIRECTORIES>)
    target_compile_definitions(bladerf_test_cleanup PRIVATE Z7_ST
        $<TARGET_PROPERTY:libbladerf_shared,COMPILE_DEFINITIONS>)
    target_link_libraries(bladerf_test_cleanup PUBLIC
        $<TARGET_PROPERTY:libbladerf_shared,LINK_LIBRARIES>)
    add_executable(libbladeRF_test_device_cleanup src/test_cleanup.c)
    target_include_directories(libbladeRF_test_device_cleanup PRIVATE
        ${libbladeRF_SOURCE_DIR}/src ${libbladeRF_BINARY_DIR}/src
        ${BLADERF_FPGA_COMMON_INCLUDE_DIR})
    target_link_libraries(libbladeRF_test_device_cleanup bladerf_test_cleanup)
    foreach(symbol calloc malloc free file_read_buffer backend_open
            bladerf_alloc_image bladerf_free_image dc_cal_tbl_image_load
            config_load_options_file file_find
            spi_flash_read_flash_id spi_flash_decode_flash_architecture
            spi_flash_read_fpga_size spi_flash_read_vctcxo_trim
            ina219_init default_tuning_mode rfic_host_control rfic_fpga_control
            set_ad9361_port_by_freq ad9361_set_rx_fir_config ad9361_set_rx_fir_en_dis
            ad9361_set_rx_rf_bandwidth ad9361_set_rx_sampling_freq)
        target_link_libraries(libbladeRF_test_device_cleanup
            "-Wl,--wrap=${symbol}")
    endforeach()
endif()

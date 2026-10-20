# This program currently uses clock_gettime(CLOCK_MONOTONIC_RAW), which
# does not appear to be supported on Windows or OSX.
#
# Given that this is really only intended for use as a benchmark for changes to
# the NIOS II code, it probably won't get much general use, so we'll just
# leave this as-is for now.
if(${CMAKE_SYSTEM_NAME} MATCHES "Linux")
    cmake_minimum_required(VERSION 3.10...3.27)
    project(libbladeRF_test_peripheral_timing C)

    set(INCLUDES
            ${libbladeRF_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/../common/include
            ${BLADERF_HOST_COMMON_INCLUDE_DIRS}
    )

    set(SRC
        main.c
        ../common/src/test_common.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/conversions.c
    )

    if(LIBC_VERSION)
        # clock_gettime() was moved from librt -> libc in 2.17
        if(${LIBC_VERSION} VERSION_LESS "2.17")
            set(CLI_LINK_LIBRARIES ${CLI_LINK_LIBRARIES} rt)
        endif()
    endif()

    include_directories(${INCLUDES})
    add_executable(libbladeRF_test_peripheral_timing ${SRC})
    target_link_libraries(libbladeRF_test_peripheral_timing libbladerf_shared)

    get_filename_component(NIOS_PROJECT_ROOT
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
    set(NIOS_SOURCE_DIR
        "${NIOS_PROJECT_ROOT}/hdl/fpga/platforms/common/bladerf/software/bladeRF_nios/src")
    foreach(header alt_types.h system.h altera_avalon_pio_regs.h
            altera_avalon_spi.h altera_avalon_jtag_uart_regs.h sys/alt_irq.h)
        configure_file(fake_nios.h "${CMAKE_CURRENT_BINARY_DIR}/hal/${header}"
                       COPYONLY)
    endforeach()
    add_executable(libbladeRF_test_nios_vctcxo test_nios_vctcxo.c
        ${NIOS_SOURCE_DIR}/devices.c)
    target_compile_definitions(libbladeRF_test_nios_vctcxo PRIVATE
        BLADERF_NIOS_BUILD)
    target_compile_options(libbladeRF_test_nios_vctcxo PRIVATE
        -ffunction-sections -Wno-unused)
    set_property(TARGET libbladeRF_test_nios_vctcxo APPEND_STRING
                 PROPERTY LINK_FLAGS " -Wl,--gc-sections")
    target_include_directories(libbladeRF_test_nios_vctcxo BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/hal ${NIOS_SOURCE_DIR}
        ${NIOS_PROJECT_ROOT}/hdl/fpga/platforms/bladerf/software/bladeRF_nios/src
        ${BLADERF_FPGA_COMMON_INCLUDE_DIR} ${libbladeRF_SOURCE_DIR}/include)
endif()

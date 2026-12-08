cmake_minimum_required(VERSION 3.10...3.27)
project(libbladeRF_test_quick_retune C)

set(INCLUDES
    ${libbladeRF_SOURCE_DIR}/include
    ${BLADERF_HOST_COMMON_INCLUDE_DIRS}
)

if(MSVC)
    set(INCLUDES ${INCLUDES} ${MSVC_C99_INCLUDES})
endif()

set(LIBS libbladerf_shared)

set(SRC
        main.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/conversions.c
)
if(MSVC)
    set(SRC ${SRC}
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/windows/getopt_long.c
    )
endif()

include_directories(${INCLUDES})
add_executable(libbladeRF_test_quick_retune ${SRC})
target_link_libraries(libbladeRF_test_quick_retune ${LIBS})

if(BUILD_AD936X AND UNIX AND NOT APPLE)
    set(QUICK_READBACK_NIOS
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../../hdl/fpga/platforms/common/bladerf/software/bladeRF_nios/src")
    add_executable(libbladeRF_test_quick_readback test_readback.c)
    target_compile_definitions(libbladeRF_test_quick_readback PRIVATE
        BOARD_BLADERF_MICRO BLADERF_NIOS_LIBAD936X BLADERF_NIOS_PC_SIMULATION)
    target_include_directories(libbladeRF_test_quick_readback BEFORE PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../../hdl/fpga/ip/analogdevicesinc/no_OS/include
        ${QUICK_READBACK_NIOS}
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../../hdl/fpga/platforms/bladerf-micro/software/bladeRF_nios/src
        ${BLADERF_FW_COMMON_INCLUDE_DIR} ${BLADERF_FPGA_COMMON_INCLUDE_DIR})
    target_link_libraries(libbladeRF_test_quick_readback ad936x)
    target_compile_options(libbladeRF_test_quick_readback PRIVATE
        -ffunction-sections -fdata-sections)
    set_target_properties(libbladeRF_test_quick_readback PROPERTIES
        LINK_FLAGS "-Wl,--gc-sections,--wrap=spi_read,--wrap=spi_write")
endif()

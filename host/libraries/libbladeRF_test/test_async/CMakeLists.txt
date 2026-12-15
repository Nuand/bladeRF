cmake_minimum_required(VERSION 3.10...3.27)
project(libbladeRF_test_async C)

set(INCLUDES
    ${libbladeRF_SOURCE_DIR}/include
    ${BLADERF_HOST_COMMON_INCLUDE_DIRS}
)

if(MSVC)
    set(INCLUDES ${INCLUDES} ${MSVC_C99_INCLUDES})
endif()

include_directories(${INCLUDES})
add_executable(libbladeRF_test_async main.c)
target_link_libraries(libbladeRF_test_async libbladerf_shared)

if(WIN32)
    enable_language(CXX)
    add_executable(libbladeRF_test_cyapi_shutdown EXCLUDE_FROM_ALL cypress/shutdown.cc
        ${libbladeRF_SOURCE_DIR}/src/helpers/timeout.c
        ${libbladeRF_SOURCE_DIR}/src/streaming/async.c
        ${libbladeRF_SOURCE_DIR}/src/streaming/sync.c
        ${libbladeRF_SOURCE_DIR}/src/streaming/sync_worker.c)
    if(MSVC AND NOT HAVE_CLOCK_GETTIME)
        target_sources(libbladeRF_test_cyapi_shutdown PRIVATE
            ${BLADERF_HOST_COMMON_SOURCE_DIR}/windows/clock_gettime.c)
    endif()
    target_compile_features(libbladeRF_test_cyapi_shutdown PRIVATE cxx_std_11)
    target_compile_definitions(libbladeRF_test_cyapi_shutdown PRIVATE BLADERF_STATIC)
    target_include_directories(libbladeRF_test_cyapi_shutdown BEFORE PRIVATE
        cypress ${libbladeRF_SOURCE_DIR}/src ${BLADERF_FW_COMMON_INCLUDE_DIR}
        ${BLADERF_FPGA_COMMON_INCLUDE_DIR})
    target_link_libraries(libbladeRF_test_cyapi_shutdown libbladerf_shared)
endif()

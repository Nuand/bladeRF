cmake_minimum_required(VERSION 3.11...3.27)  # Increased for FetchContent
project(bladeRF-update C)

include(FetchContent)

set(INCLUDES
    ${BLADERF_HOST_LIB_INCLUDE_DIRS}
    ${BLADERF_HOST_COMMON_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libraries/libbladeRF/src
    ${CMAKE_CURRENT_SOURCE_DIR}
)

# Platform-specific configurations
if(WIN32)
    list(APPEND LIBS wininet)
    add_definitions(-D_CRT_SECURE_NO_WARNINGS)
elseif(UNIX)
    find_package(CURL REQUIRED)
    list(APPEND INCLUDES ${CURL_INCLUDE_DIRS})
    list(APPEND LIBS ${CURL_LIBRARIES})
endif()

if(LIBUSB_FOUND)
    include(CheckSymbolExists)
    include(CMakePushCheckState)
    cmake_push_check_state(RESET)
    set(CMAKE_REQUIRED_INCLUDES ${LIBUSB_INCLUDE_DIRS})
    set(CMAKE_REQUIRED_LIBRARIES ${LIBUSB_LIBRARIES})
    check_symbol_exists(libusb_get_port_numbers "libusb.h" HAVE_LIBUSB_PORT_NUMBERS)
    cmake_pop_check_state()
    if(HAVE_LIBUSB_PORT_NUMBERS)
        list(APPEND INCLUDES ${LIBUSB_INCLUDE_DIRS})
        list(APPEND LIBS ${LIBUSB_LIBRARIES})
        add_definitions(-DHAVE_LIBUSB_PORT_NUMBERS)
    endif()
endif()

set(VERSION_SOURCES
    ${BLADERF_HOST_COMMON_SOURCE_DIR}/conversions.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libraries/libbladeRF/src/helpers/version.c
)

add_executable(bladeRF-update
    bladeRF-update.c
    bladeRF_json.c
    ${BLADERF_HOST_COMMON_SOURCE_DIR}/sha256.c
    ${VERSION_SOURCES}
)

target_link_libraries(bladeRF-update ${BLADERF_HOST_LIB} ${LIBS})
target_include_directories(bladeRF-update PUBLIC ${INCLUDES})

if(TARGET libbladeRF_test_regression AND LIBUSB_FOUND AND HAVE_LIBUSB_PORT_NUMBERS AND UNIX AND NOT APPLE)
    add_executable(bladeRF_test_bootloader_handoff test_bootloader_handoff.c
        bladeRF_json.c ${BLADERF_HOST_COMMON_SOURCE_DIR}/sha256.c ${VERSION_SOURCES})
    target_include_directories(bladeRF_test_bootloader_handoff PRIVATE
        ${INCLUDES})
    target_compile_options(bladeRF_test_bootloader_handoff PRIVATE
        -ffunction-sections -fdata-sections)
    set_target_properties(bladeRF_test_bootloader_handoff PROPERTIES
        LINK_FLAGS "-Wl,--gc-sections,--wrap=sleep,--wrap=mkdir,--wrap=curl_easy_setopt,--wrap=curl_easy_perform")
    target_link_libraries(bladeRF_test_bootloader_handoff ${BLADERF_HOST_LIB} ${LIBS})
    add_dependencies(libbladeRF_test_regression bladeRF_test_bootloader_handoff)
    target_compile_definitions(libbladeRF_test_regression PRIVATE
        BLADERF_TEST_BOOTLOADER_HANDOFF="$<TARGET_FILE:bladeRF_test_bootloader_handoff>")
endif()

install(TARGETS bladeRF-update DESTINATION ${CMAKE_INSTALL_BINDIR})

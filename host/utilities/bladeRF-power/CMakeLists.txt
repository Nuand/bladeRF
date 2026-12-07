cmake_minimum_required(VERSION 3.10...3.27)
project(bladeRF-power LANGUAGES C)

set (CURSES_NEED_NCURSES TRUE)
set (CURSES_NEED_WIDE TRUE)

if(APPLE)
    if(EXISTS "/opt/homebrew/opt/ncurses")
        list(APPEND CMAKE_PREFIX_PATH "/opt/homebrew/opt/ncurses")
    elseif(EXISTS "/usr/local/opt/ncurses")
        list(APPEND CMAKE_PREFIX_PATH "/usr/local/opt/ncurses")
    else()
        message(WARNING "Homebrew ncurses not found. Install it if the build is failing: brew install ncurses")
    endif()
endif()

find_package(Curses REQUIRED)

include_directories(
    ${BLADERF_HOST_COMMON_INCLUDE_DIRS}
    ${BLADERF_HOST_LIB_INCLUDE_DIRS}
    ${CURSES_INCLUDE_DIRS}
    ./include)

add_executable(${PROJECT_NAME}
    ${BLADERF_HOST_COMMON_SOURCE_DIR}/conversions.c
    src/init.c
    src/helpers.c
    src/window.c
    src/filter.c
    src/text.c
    src/main.c)

target_compile_options(${PROJECT_NAME} PRIVATE -Wall -Wextra -Werror)
target_link_libraries(${PROJECT_NAME}
    ${BLADERF_HOST_LIB}
    m
    ${BLADERF_HOST_COMMON_LIBRARIES}
    ${CURSES_LIBRARIES})

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TARGET libbladeRF_test_regression)
    get_target_property(power_sources bladeRF-power SOURCES)
    add_executable(bladeRF-power_test_stream EXCLUDE_FROM_ALL
        ${power_sources} test/test_stream.c)
    target_link_libraries(bladeRF-power_test_stream
        ${BLADERF_HOST_LIB} m ${BLADERF_HOST_COMMON_LIBRARIES} ${CURSES_LIBRARIES})
    add_dependencies(libbladeRF_test_regression bladeRF-power_test_stream)
    target_compile_definitions(libbladeRF_test_regression PRIVATE
        BLADERF_TEST_POWER_STREAM="$<TARGET_FILE:bladeRF-power_test_stream>")
endif()

if(UNIX AND TARGET libbladeRF_test_regression)
    add_dependencies(libbladeRF_test_regression bladeRF-power)
    target_compile_definitions(libbladeRF_test_regression PRIVATE
        BLADERF_TEST_POWER="$<TARGET_FILE:bladeRF-power>")
endif()

install(TARGETS ${PROJECT_NAME} DESTINATION ${BIN_INSTALL_DIR})

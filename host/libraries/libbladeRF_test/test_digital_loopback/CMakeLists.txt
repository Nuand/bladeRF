cmake_minimum_required(VERSION 3.10...3.27)
project(libbladeRF_test_digital_loopback C)

set(INCLUDES
    ${libbladeRF_SOURCE_DIR}/include
    ${libbladeRF_SOURCE_DIR}/src
    ${BLADERF_HOST_COMMON_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}/../common/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libbladeRF/src/streaming
)

if(MSVC)
    set(INCLUDES ${INCLUDES} ${MSVC_C99_INCLUDES})
endif()

set(LIBS libbladerf_shared)

if(NOT MSVC)
    find_package(Threads REQUIRED)
    set(LIBS ${LIBS} ${CMAKE_THREAD_LIBS_INIT})
endif(NOT MSVC)

add_definitions(-DLOGGING_ENABLED=1)

set(SRC
        src/main.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/conversions.c
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/log.c
        ${libbladeRF_SOURCE_DIR}/src/helpers/timeout.c
)

if(MSVC)
    set(SRC ${SRC}
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/windows/getopt_long.c
    )
    if(NOT HAVE_CLOCK_GETTIME)
        list(APPEND SRC ${BLADERF_HOST_COMMON_SOURCE_DIR}/windows/clock_gettime.c)
    endif()
endif()

if(BLADERF_OS_OSX AND NOT HAVE_CLOCK_GETTIME)
    list(APPEND SRC ${BLADERF_HOST_COMMON_SOURCE_DIR}/osx/clock_gettime.c)
endif()

set(LOOPBACK_MAIN ${CMAKE_CURRENT_SOURCE_DIR}/src/main.c)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${LOOPBACK_MAIN})
file(READ ${LOOPBACK_MAIN} LOOPBACK_SOURCE)
string(FIND "${LOOPBACK_SOURCE}" "    status = bladerf_enable_module(dev, BLADERF_CHANNEL_TX(0), true);" LOOPBACK_START)
string(FIND "${LOOPBACK_SOURCE}" "    log_info(\"Loopback test running." LOOPBACK_RUNNING)
string(FIND "${LOOPBACK_SOURCE}" "\nerror:\n" LOOPBACK_ERROR REVERSE)
string(FIND "${LOOPBACK_SOURCE}" "    return status != 0;" LOOPBACK_RETURN REVERSE)
if(LOOPBACK_START LESS 0 OR LOOPBACK_RUNNING LESS LOOPBACK_START OR
   LOOPBACK_ERROR LESS LOOPBACK_RUNNING OR LOOPBACK_RETURN LESS LOOPBACK_ERROR)
    message(FATAL_ERROR "Loopback startup fixture source range is invalid")
endif()
math(EXPR LOOPBACK_LENGTH "${LOOPBACK_RUNNING} - ${LOOPBACK_START}")
string(SUBSTRING "${LOOPBACK_SOURCE}" ${LOOPBACK_START} ${LOOPBACK_LENGTH} LOOPBACK_STARTUP)
math(EXPR LOOPBACK_LENGTH "${LOOPBACK_RETURN} - ${LOOPBACK_ERROR}")
string(SUBSTRING "${LOOPBACK_SOURCE}" ${LOOPBACK_ERROR} ${LOOPBACK_LENGTH} LOOPBACK_CLEANUP)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/loopback_startup.inc
     "${LOOPBACK_STARTUP}\n    goto done;\n${LOOPBACK_CLEANUP}\ndone:\n    ;\n")

include_directories(${INCLUDES})
add_executable(libbladeRF_test_digital_loopback ${SRC})
target_link_libraries(libbladeRF_test_digital_loopback ${LIBS})

set(PATTERN_SRC ${SRC})
list(REMOVE_ITEM PATTERN_SRC src/main.c)
add_executable(libbladeRF_test_digital_patterns src/test_patterns.c ${PATTERN_SRC})
target_include_directories(libbladeRF_test_digital_patterns PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(libbladeRF_test_digital_patterns ${LIBS})

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(WORKER_ERROR_SRC ${SRC})
    list(REMOVE_ITEM WORKER_ERROR_SRC src/main.c)
    add_executable(libbladeRF_test_loopback_errors EXCLUDE_FROM_ALL
        src/test_worker_errors.c ${WORKER_ERROR_SRC})
    target_link_libraries(libbladeRF_test_loopback_errors ${LIBS})
endif()

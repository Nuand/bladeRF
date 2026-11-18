cmake_minimum_required(VERSION 3.10...3.27)
project(libbladeRF_test_digital_loopback C)

set(INCLUDES
    ${libbladeRF_SOURCE_DIR}/include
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
)

if(MSVC)
    set(SRC ${SRC}
        ${BLADERF_HOST_COMMON_SOURCE_DIR}/windows/getopt_long.c
    )
endif()

include_directories(${INCLUDES})
add_executable(libbladeRF_test_digital_loopback ${SRC})
target_link_libraries(libbladeRF_test_digital_loopback ${LIBS})

set(PATTERN_SRC ${SRC})
list(REMOVE_ITEM PATTERN_SRC src/main.c)
add_executable(libbladeRF_test_digital_patterns src/test_patterns.c ${PATTERN_SRC})
target_link_libraries(libbladeRF_test_digital_patterns ${LIBS})

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(WORKER_ERROR_SRC ${SRC})
    list(REMOVE_ITEM WORKER_ERROR_SRC src/main.c)
    add_executable(libbladeRF_test_loopback_errors EXCLUDE_FROM_ALL
        src/test_worker_errors.c ${WORKER_ERROR_SRC})
    target_link_libraries(libbladeRF_test_loopback_errors ${LIBS})
endif()

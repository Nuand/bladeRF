cmake_minimum_required(VERSION 3.5)
project(libbladeRF_test_dual_channel_gain C)

set(INCLUDES
    ${libbladeRF_SOURCE_DIR}/include
    ${BLADERF_HOST_COMMON_INCLUDE_DIRS}
)

set(LIBS libbladerf_shared)

if(MSVC)
    set(INCLUDES ${INCLUDES} ${MSVC_C99_INCLUDES})
else(MSVC)
    find_package(Threads REQUIRED)
    set(LIBS ${LIBS} ${CMAKE_THREAD_LIBS_INIT} m)
endif(MSVC)

include_directories(${INCLUDES})
add_executable(libbladeRF_test_dual_channel_gain src/main.c)
target_link_libraries(libbladeRF_test_dual_channel_gain ${LIBS})

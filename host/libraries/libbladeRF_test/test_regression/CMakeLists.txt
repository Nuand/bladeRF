cmake_minimum_required(VERSION 3.11...3.27) # FetchContent is available in 3.11
project(libbladeRF_test_regression
        VERSION 3.11
        LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)

include(GoogleTest)
include(FetchContent)
enable_testing()

FetchContent_Declare(
  googletest
  URL https://codeload.github.com/google/googletest/tar.gz/refs/tags/v1.16.0
  URL_HASH SHA256=78c676fc63881529bf97bf9d45948d905a66833fbfa5318ea2cd7478cb98f399
)

# For Windows: Prevent overriding the parent project's compiler/linker settings
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

set(INCLUDES
    ${CMAKE_CURRENT_SOURCE_DIR}/../common/include
    ./include
    ${libbladeRF_SOURCE_DIR}/include
    ${libbladeRF_SOURCE_DIR}/src
    ${BLADERF_HOST_COMMON_INCLUDE_DIRS}
)
include_directories(${INCLUDES})

set(SRC
    src/main.cxx
    ${BLADERF_HOST_COMMON_SOURCE_DIR}/log.c
    ${BLADERF_HOST_COMMON_SOURCE_DIR}/conversions.c
)
add_executable(${PROJECT_NAME} ${SRC})

if(TARGET libbladeRF_test_cyapi_shutdown)
    add_dependencies(${PROJECT_NAME} libbladeRF_test_cyapi_shutdown)
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        BLADERF_TEST_CYAPI_SHUTDOWN="$<TARGET_FILE:libbladeRF_test_cyapi_shutdown>")
endif()

if(TARGET libbladeRF_test_loopback_errors)
    add_dependencies(${PROJECT_NAME} libbladeRF_test_loopback_errors)
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        BLADERF_TEST_LOOPBACK_ERRORS="$<TARGET_FILE:libbladeRF_test_loopback_errors>")
endif()
target_compile_definitions(${PROJECT_NAME} PRIVATE
    BLADERF_TEST_STREAM_COUNTERS
    $<$<BOOL:${ENABLE_LIBBLADERF_LOGGING}>:BLADERF_TEST_LOGGING>
    BLADERF_HIL_CAPTURE_DIR="${CMAKE_BINARY_DIR}/hil-captures"
    BLADERF_TEST_GTEST_SOURCE="${googletest_SOURCE_DIR}"
    BLADERF_TEST_CMAKE="${CMAKE_COMMAND}"
    BLADERF_TEST_ALL_TARGET="${CMAKE_CURRENT_SOURCE_DIR}/test_all_target.py"
    BLADERF_TEST_RUNNER="$<TARGET_FILE:${PROJECT_NAME}>"
)

if(TARGET libbladeRF_test_retune_startup)
    add_dependencies(${PROJECT_NAME} libbladeRF_test_retune_startup)
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        BLADERF_TEST_RETUNE_STARTUP="$<TARGET_FILE:libbladeRF_test_retune_startup>")
endif()

if(TARGET libbladeRF_test_rx_switchover)
    add_dependencies(${PROJECT_NAME} libbladeRF_test_rx_switchover)
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        BLADERF_TEST_RX_SWITCHOVER="$<TARGET_FILE:libbladeRF_test_rx_switchover>")
endif()

if(TARGET libbladeRF_test_foxhunt)
    add_dependencies(${PROJECT_NAME} libbladeRF_test_foxhunt)
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        BLADERF_TEST_FOXHUNT="$<TARGET_FILE:libbladeRF_test_foxhunt>")
endif()

add_custom_target(test
                  COMMAND ${CMAKE_COMMAND} -E echo ""
                  COMMAND ${CMAKE_COMMAND} -E echo "Available test targets:"
                  COMMAND ${CMAKE_COMMAND} -E echo "  make test_all        - Run all tests"
                  COMMAND ${CMAKE_COMMAND} -E echo "  make test_cli        - Run tests with filter 'cli*'"
                  COMMAND ${CMAKE_COMMAND} -E echo "  make test_hil        - Run selected two-device hardware tests"
                  COMMAND ${CMAKE_COMMAND} -E echo "  make test_wiphy_hil  - Verify WLAN frames on a Linux xA9 pair"
                  COMMAND ${CMAKE_COMMAND} -E echo "  make test_python     - Run Python bindings unit tests"
                  COMMAND ${CMAKE_COMMAND} -E echo "  make test_hdl        - Run tests with filter 'hdl*'"
                  COMMAND ${CMAKE_COMMAND} -E echo "  make test_libbladeRF - Run tests with filter 'libbladeRF*'"
                  COMMAND ${CMAKE_COMMAND} -E echo "  make test_synthesis  - Run tests with filter 'synthesize*'"
                  COMMAND ${CMAKE_COMMAND} -E echo ""
                  WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

add_custom_target(test_hdl
                  COMMAND ${PROJECT_NAME} --gtest_filter="environment.hdl"
                  COMMAND ${PROJECT_NAME} --gtest_filter="hdl*" --gtest_output="json"
                  DEPENDS ${PROJECT_NAME}
                  WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

set(LIBBLADERF_REGRESSION_TARGETS
    ${PROJECT_NAME}
    libbladeRF_test_version libbladeRF_test_c libbladeRF_test_cpp
    libbladeRF_test_parse libbladeRF_test_interleaver libbladeRF_test_open
    libbladeRF_test_freq_hop libbladeRF_test_peripheral_timing
    libbladeRF_test_repeated_stream libbladeRF_test_quick_retune
    libbladeRF_test_tune_timing libbladeRF_test_rx_discont
    libbladeRF_test_unused_sync libbladeRF_test_ctrl
    libbladeRF_test_timestamps
    libbladeRF_test_async libbladeRF_test_sync
    libbladeRF_test_scheduled_retune libbladeRF_test_gain_calibration
    libbladeRF_test_flash_id)

foreach(fixture ctrl sync_init sync_ts_remaining device_cleanup rfic_port lms_dc config_lock
                rfic_queue tuning_mode stream_events stream_config nios_vctcxo quick_readback close
                gain_mode_failures thread_launch flash_fpga_compression fpga_load
                digital_loopback digital_patterns frequency_range oversample rx_meta)
    if(TARGET libbladeRF_test_${fixture})
        list(APPEND BLADERF_HIL_HOST_TARGETS libbladeRF_test_${fixture})
        string(TOUPPER "${fixture}" fixture_name)
        target_compile_definitions(${PROJECT_NAME} PRIVATE
            BLADERF_TEST_${fixture_name}="$<TARGET_FILE:libbladeRF_test_${fixture}>")
    endif()
endforeach()
list(APPEND LIBBLADERF_REGRESSION_TARGETS ${BLADERF_HIL_HOST_TARGETS})

if(TARGET test_tuning_modes)
    list(APPEND BLADERF_HIL_HOST_TARGETS test_tuning_modes)
    foreach(fixture tuning_modes nios_tuning_host nios_tuning_both)
        list(APPEND LIBBLADERF_REGRESSION_TARGETS test_${fixture})
        string(TOUPPER "${fixture}" fixture_name)
        target_compile_definitions(${PROJECT_NAME} PRIVATE
            BLADERF_TEST_${fixture_name}="$<TARGET_FILE:test_${fixture}>")
    endforeach()
endif()

if(TARGET libbladeRF_test_device_cleanup AND ENABLE_BACKEND_USB)
    target_compile_definitions(${PROJECT_NAME} PRIVATE BLADERF_TEST_USB_CLEANUP)
endif()

find_program(BLADERF_TEST_VALGRIND NAMES valgrind)
if(BLADERF_TEST_VALGRIND)
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        BLADERF_TEST_VALGRIND="${BLADERF_TEST_VALGRIND}")
endif()

if(UNIX)
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        BLADERF_TEST_COMPONENTS="${CMAKE_CURRENT_SOURCE_DIR}/../../../test_component_build.sh")
    find_program(BLADERF_TEST_OCTAVE NAMES octave-cli)
    if(BLADERF_TEST_OCTAVE)
        target_compile_definitions(${PROJECT_NAME} PRIVATE
            BLADERF_TEST_OCTAVE="${BLADERF_TEST_OCTAVE}")
    endif()
    find_program(BLADERF_TEST_MINGW_CC NAMES x86_64-w64-mingw32-gcc)
    find_program(BLADERF_TEST_MINGW_NM NAMES x86_64-w64-mingw32-nm)
    if(BLADERF_TEST_MINGW_CC AND BLADERF_TEST_MINGW_NM AND TARGET ad936x)
        target_compile_definitions(${PROJECT_NAME} PRIVATE
            BLADERF_TEST_MINGW_CC="${BLADERF_TEST_MINGW_CC}"
            BLADERF_TEST_MINGW_NM="${BLADERF_TEST_MINGW_NM}"
            BLADERF_TEST_AD936X_DIR="$<TARGET_PROPERTY:ad936x,BINARY_DIR>")
    endif()
endif()

find_program(BLADERF_TEST_PYTHON NAMES python3)
if(BLADERF_TEST_PYTHON AND UNIX)
    execute_process(COMMAND ${BLADERF_TEST_PYTHON} -c "import cffi"
        RESULT_VARIABLE cffi_status OUTPUT_QUIET ERROR_QUIET)
    if(cffi_status EQUAL 0)
        add_custom_target(test_python
            COMMAND ${CMAKE_COMMAND} -E env
                "PYTHONPATH=${CMAKE_CURRENT_SOURCE_DIR}/../../libbladeRF_bindings/python"
                "BLADERF_LIBRARY=$<TARGET_FILE:libbladerf_shared>"
                "LD_LIBRARY_PATH=$<TARGET_FILE_DIR:libbladerf_shared>"
                "DYLD_LIBRARY_PATH=$<TARGET_FILE_DIR:libbladerf_shared>"
                ${BLADERF_TEST_PYTHON} -B -m unittest discover
                -s "${CMAKE_CURRENT_SOURCE_DIR}/../../libbladeRF_bindings/python/tests"
                -p "test_[!h]*.py" -v
            COMMAND ${BLADERF_TEST_PYTHON} -B -m unittest discover
                -s "${CMAKE_CURRENT_SOURCE_DIR}/../test_packet/tests" -v
            DEPENDS libbladerf_shared
            WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
            VERBATIM)
        target_compile_definitions(${PROJECT_NAME} PRIVATE
            BLADERF_TEST_PYTHON="${BLADERF_TEST_PYTHON}"
            BLADERF_TEST_BINDINGS="${CMAKE_CURRENT_SOURCE_DIR}/../../libbladeRF_bindings/python"
            BLADERF_TEST_LIBRARY_DIR="$<TARGET_FILE_DIR:libbladerf_shared>"
            BLADERF_TEST_LIBRARY="$<TARGET_FILE:libbladerf_shared>")
    endif()
endif()

add_custom_target(test_libbladeRF
                  COMMAND ${PROJECT_NAME} --gtest_filter="libbladeRF*" --gtest_output="json"
                  DEPENDS ${LIBBLADERF_REGRESSION_TARGETS}
                  WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

if(NOT CMAKE_CROSSCOMPILING)
    string(CONCAT gain_tests "libbladeRF.shared_lo_gain_calibration:"
        "libbladeRF.rx_switchover:libbladeRF.fpga_calibrated_rx_route:"
        "libbladeRF.calibrated_rx_route_rollback:libbladeRF.calibration_reload_preserves_table")
    add_custom_target(test_shared_lo_gain_calibration
        COMMAND ${PROJECT_NAME} --gtest_filter=${gain_tests}
                --gtest_output=json:shared-lo-gain.json
        DEPENDS ${PROJECT_NAME} $<TARGET_NAME_IF_EXISTS:libbladeRF_test_rfic_queue>
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        VERBATIM)
endif()

add_custom_target(test_cli
                  COMMAND ${PROJECT_NAME} --gtest_filter="cli*" --gtest_output="json"
                  DEPENDS ${PROJECT_NAME}
                  WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

set(BLADERF_HIL_DEVICES "" CACHE STRING
    "Optional two full serials; defaults to first two discovered devices")
set(BLADERF_HIL_FPGA_IMAGE "" CACHE FILEPATH
    "RAM FPGA image for both radios; required by hil.fpga_reload")
set(BLADERF_HIL_RESTORE_FPGA_IMAGE "" CACHE FILEPATH
    "FPGA image to restore after each HIL case; required by hil.fpga_reload")
set(BLADERF_HIL_ENV)
if(BLADERF_HIL_DEVICES)
    list(APPEND BLADERF_HIL_ENV "BLADERF_HIL_DEVICES=${BLADERF_HIL_DEVICES}")
endif()
if(BLADERF_HIL_FPGA_IMAGE OR BLADERF_HIL_RESTORE_FPGA_IMAGE)
    list(APPEND BLADERF_HIL_ENV
         "BLADERF_HIL_FPGA_IMAGE=${BLADERF_HIL_FPGA_IMAGE}"
         "BLADERF_HIL_RESTORE_FPGA_IMAGE=${BLADERF_HIL_RESTORE_FPGA_IMAGE}")
endif()

if(TARGET test_python AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_custom_target(test_wiphy_hil
        COMMAND ${CMAKE_COMMAND} -E env ${BLADERF_HIL_ENV}
            "PYTHONPATH=${CMAKE_CURRENT_SOURCE_DIR}/../../libbladeRF_bindings/python"
            "BLADERF_LIBRARY=$<TARGET_FILE:libbladerf_shared>"
            ${BLADERF_TEST_PYTHON} -B
            "${CMAKE_CURRENT_SOURCE_DIR}/../test_packet/tests/wiphy_frames.py"
        DEPENDS libbladerf_shared
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        USES_TERMINAL VERBATIM)
endif()

add_custom_target(test_all
                  COMMAND ${PROJECT_NAME} --gtest_filter=environment.hdl
                  COMMAND ${PROJECT_NAME} --gtest_filter=environment.synthesis
                  COMMAND ${CMAKE_COMMAND} -E env ${BLADERF_HIL_ENV}
                          $<TARGET_FILE:${PROJECT_NAME}>
                          --gtest_filter=-environment.*:synthesize_defaults/*:bitfile_ci/*
                          --gtest_output=json
                  COMMAND ${CMAKE_COMMAND} -E chdir
                          "${CMAKE_CURRENT_SOURCE_DIR}/../../../../hdl/quartus"
                          ./build_bladerf.sh --all -D
                  DEPENDS ${LIBBLADERF_REGRESSION_TARGETS}
                  WORKING_DIRECTORY ${CMAKE_BINARY_DIR} VERBATIM)

string(CONCAT BLADERF_HIL_FILTER
    "iq_mode/hil_corrections.*:hil.*:hil_capture.*:hil_power.*:libbladeRF.digital_patterns:"
    "libbladeRF.timing_reports:libbladeRF.sync_timestamp_steps:"
    "libbladeRF.sync_init:libbladeRF.sync_packed:libbladeRF.device_cleanup:"
    "libbladeRF.close_disconnect:libbladeRF.gain_mode_failures:"
    "libbladeRF.sync_disconnect:"
    "libbladeRF.rfic_port:libbladeRF.lms_dc:libbladeRF.python_formats:"
    "libbladeRF.nios_vctcxo:"
    "libbladeRF.oversample_options:libbladeRF.oversample_timing:libbladeRF.oversample_rx_bandwidth:"
    "libbladeRF.configuration_ranges:libbladeRF.feature_assignments:"
    "libbladeRF.usb_flash_pages:libbladeRF.flash_fpga_compression:"
    "libbladeRF.stream_throughput:"
    "libbladeRF.active_rate_read_progress:"
    "libbladeRF.sample_format_conflicts:"
    "libbladeRF.dc_calibration:libbladeRF.patch_pipelines:libbladeRF.rfic_queue:libbladeRF.tuning_mode:"
    "libbladeRF.reconfiguration_deadline:libbladeRF.waiting_reconfiguration:libbladeRF.stream_admission:libbladeRF.rate_admission_deadline:libbladeRF.close_rate_admission:libbladeRF.armed_rate_idempotence:libbladeRF.rate_idempotence:"
    "libbladeRF.rational_ranges:libbladeRF.sample_rate_limits:libbladeRF.rx_dc_fields:"
    "libbladeRF.loopback_modes:libbladeRF.rx_loss_status:libbladeRF.rx_hardware_status:"
    "libbladeRF.rfic_responses:libbladeRF.late_nios_reply:libbladeRF.rx_enable_idempotent:"
    "libbladeRF.rx_enable_latency:libbladeRF.rx_enable_retry:"
    "libbladeRF.stream_events:libbladeRF.stream_disconnect:"
    "libbladeRF.async_submission:libbladeRF.quick_readback:"
    "libbladeRF.rx_reorder_backpressure:"
    "libbladeRF.tx_reconfigure_drain:libbladeRF.scheduled_tx_retirement:libbladeRF.rx_startup_order:"
    "libbladeRF.rx_startup_error:"
    "libbladeRF.windows_*:libbladeRF.trigger_errors")
add_custom_target(test_hil
                  COMMAND ${CMAKE_COMMAND} -E env ${BLADERF_HIL_ENV}
                          $<TARGET_FILE:${PROJECT_NAME}>
                          --gtest_filter="${BLADERF_HIL_FILTER}" --gtest_output="json:hil.json"
                  DEPENDS ${PROJECT_NAME} ${BLADERF_HIL_HOST_TARGETS}
                  WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
                  USES_TERMINAL)

add_custom_target(test_synthesis
                  COMMAND ${PROJECT_NAME} --gtest_filter="environment.synthesis"
                  COMMAND ${PROJECT_NAME} --gtest_filter="synthesize*" --gtest_output="json"
                  DEPENDS ${PROJECT_NAME}
                  WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

add_custom_target(prep_ci
                  COMMAND ${PROJECT_NAME} --gtest_filter="dump_tests.disk" --gtest_output="json"
                  DEPENDS ${PROJECT_NAME}
                  WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

add_custom_target(bitfile_ci
                  COMMAND ${PROJECT_NAME} --gtest_filter="environment.synthesis"
                  COMMAND ${PROJECT_NAME} --gtest_filter="bitfile_ci/synth_ci*" --gtest_output="json":bitfile_ci.json
                  DEPENDS ${PROJECT_NAME}
                  WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

target_link_libraries(
    ${PROJECT_NAME}
    test_rx_crossover
    gtest_main
)


if(NOT DEFINED BUILD_BLADERF_CLI OR BUILD_BLADERF_CLI)
    add_custom_target(test_cli_hil
        COMMAND ${CMAKE_COMMAND} -E env ${BLADERF_HIL_ENV}
                $<TARGET_FILE:${PROJECT_NAME}>
                --gtest_filter="hil.cli_*" --gtest_output="json:cli-hil.json"
        DEPENDS ${PROJECT_NAME}
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        USES_TERMINAL)
    if(NOT TARGET test_hil)
        add_custom_target(test_hil DEPENDS test_cli_hil)
    endif()
endif()


add_custom_target(test_iq_restore_hil
    COMMAND ${CMAKE_COMMAND} -E env ${BLADERF_HIL_ENV}
            $<TARGET_FILE:${PROJECT_NAME}>
            --gtest_filter="iq_mode/hil_corrections.*"
            --gtest_output="json:iq-restore-hil.json"
    DEPENDS ${PROJECT_NAME}
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    USES_TERMINAL)
if(TARGET test_cli_hil)
    add_dependencies(test_cli_hil test_iq_restore_hil)
endif()
if(NOT TARGET test_hil)
    add_custom_target(test_hil DEPENDS test_iq_restore_hil)
endif()

cmake_minimum_required(VERSION 3.24)
project(cluster_emu VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(CLUSTER_SANITIZE "Enable address and undefined behaviour sanitizers" OFF)

if(CLUSTER_SANITIZE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

add_library(cluster_core
    src/profile.cpp
    src/memory.cpp
    src/internal_flash.cpp
    src/watchdog.cpp
    src/cpu.cpp
    src/bitmap.cpp
    src/assets.cpp
    src/spi_memory.cpp
    src/reload_timer.cpp
    src/can.cpp
    src/can_input.cpp
    src/lcd.cpp
    src/lcd_gen2.cpp
    src/adc.cpp
    src/timing.cpp
    src/ppg.cpp
    src/serial_output.cpp
    src/buttons.cpp
    vendor/mame/f2mc16.cpp
    vendor/mame/f2mc16d.cpp
)
target_include_directories(cluster_core PUBLIC src PRIVATE vendor/mame)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(cluster_core PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

add_executable(cluster-cli src/cli.cpp)
target_link_libraries(cluster-cli PRIVATE cluster_core)

include(CTest)
if(BUILD_TESTING)
    add_executable(cluster-internal-flash-tests tests/internal_flash_tests.cpp)
    target_link_libraries(cluster-internal-flash-tests PRIVATE cluster_core)
    add_test(NAME internal-flash COMMAND cluster-internal-flash-tests)
    add_executable(cluster-watchdog-tests tests/watchdog_tests.cpp)
    target_link_libraries(cluster-watchdog-tests PRIVATE cluster_core)
    add_test(NAME watchdog COMMAND cluster-watchdog-tests)
    add_executable(cluster-tests tests/core_tests.cpp)
    target_link_libraries(cluster-tests PRIVATE cluster_core)
    add_test(NAME core COMMAND cluster-tests)
    add_executable(cluster-register-list-order-tests tests/register_list_order_tests.cpp)
    target_link_libraries(cluster-register-list-order-tests PRIVATE cluster_core)
    add_test(NAME register-list-order COMMAND cluster-register-list-order-tests)
    add_executable(cluster-decimal-add-tests tests/decimal_add_tests.cpp)
    target_link_libraries(cluster-decimal-add-tests PRIVATE cluster_core)
    add_test(NAME decimal-add COMMAND cluster-decimal-add-tests)
    add_executable(cluster-direct-add-tests tests/direct_add_tests.cpp)
    target_link_libraries(cluster-direct-add-tests PRIVATE cluster_core)
    add_test(NAME direct-add COMMAND cluster-direct-add-tests)
    add_executable(cluster-gen2-tests tests/gen2_tests.cpp)
    target_link_libraries(cluster-gen2-tests PRIVATE cluster_core)
    add_test(NAME gen2 COMMAND cluster-gen2-tests)
    add_executable(cluster-spi-memory-tests tests/spi_memory_tests.cpp)
    target_link_libraries(cluster-spi-memory-tests PRIVATE cluster_core)
    add_test(NAME spi-memory COMMAND cluster-spi-memory-tests)
    add_executable(cluster-lcd-tests tests/lcd_tests.cpp)
    target_link_libraries(cluster-lcd-tests PRIVATE cluster_core)
    add_test(NAME lcd COMMAND cluster-lcd-tests)
    add_executable(cluster-adc-tests tests/adc_tests.cpp)
    target_link_libraries(cluster-adc-tests PRIVATE cluster_core)
    add_test(NAME adc COMMAND cluster-adc-tests)
    add_executable(cluster-timing-tests tests/timing_tests.cpp)
    target_link_libraries(cluster-timing-tests PRIVATE cluster_core)
    add_test(NAME timing COMMAND cluster-timing-tests)
    add_executable(cluster-ppg-tests tests/ppg_tests.cpp)
    target_link_libraries(cluster-ppg-tests PRIVATE cluster_core)
    add_test(NAME ppg COMMAND cluster-ppg-tests)
    add_executable(cluster-serial-output-tests tests/serial_output_tests.cpp)
    target_link_libraries(cluster-serial-output-tests PRIVATE cluster_core)
    add_test(NAME serial-output COMMAND cluster-serial-output-tests)
    add_executable(cluster-buttons-tests tests/buttons_tests.cpp)
    target_link_libraries(cluster-buttons-tests PRIVATE cluster_core)
    add_test(NAME buttons COMMAND cluster-buttons-tests)
    add_executable(cluster-can-input-tests tests/can_input_tests.cpp)
    target_link_libraries(cluster-can-input-tests PRIVATE cluster_core)
    add_test(NAME can-input COMMAND cluster-can-input-tests)
    add_executable(cluster-firmware-lcd-tests tests/firmware_lcd_tests.cpp)
    target_include_directories(cluster-firmware-lcd-tests PRIVATE vendor/mame)
    target_link_libraries(cluster-firmware-lcd-tests PRIVATE cluster_core)
    set(CLUSTER_FIRMWARE_TEST_IMAGE "" CACHE FILEPATH "Optional supplied M90F394H firmware for LCD integration checks")
    set(CLUSTER_EEPROM_TEST_IMAGE "" CACHE FILEPATH "Optional selected EEPROM for speed and unit integration checks")
    set(CLUSTER_GEN2_TEST_IMAGE "" CACHE FILEPATH "Optional supplied M90F395H firmware for Gen2 integration checks")
    add_executable(cluster-firmware-gen2-lcd-tests tests/firmware_gen2_lcd_tests.cpp)
    target_link_libraries(cluster-firmware-gen2-lcd-tests PRIVATE cluster_core)
    if(CLUSTER_GEN2_TEST_IMAGE AND CLUSTER_EEPROM_TEST_IMAGE)
        add_test(NAME firmware-gen2-lcd COMMAND cluster-firmware-gen2-lcd-tests
            "${CLUSTER_GEN2_TEST_IMAGE}" "${CLUSTER_EEPROM_TEST_IMAGE}")
        set_tests_properties(firmware-gen2-lcd PROPERTIES TIMEOUT 90)
    endif()
    if(CLUSTER_FIRMWARE_TEST_IMAGE)
        add_test(NAME firmware-lcd COMMAND cluster-firmware-lcd-tests "${CLUSTER_FIRMWARE_TEST_IMAGE}")
        set_tests_properties(firmware-lcd PROPERTIES TIMEOUT 60)
    endif()
    add_executable(cluster-firmware-can-lcd-tests tests/firmware_can_lcd_tests.cpp)
    target_link_libraries(cluster-firmware-can-lcd-tests PRIVATE cluster_core)
    if(CLUSTER_FIRMWARE_TEST_IMAGE)
        add_test(NAME firmware-can-lcd COMMAND cluster-firmware-can-lcd-tests "${CLUSTER_FIRMWARE_TEST_IMAGE}")
        set_tests_properties(firmware-can-lcd PROPERTIES TIMEOUT 60)
    endif()
    add_executable(cluster-firmware-warning-lcd-tests tests/firmware_warning_lcd_tests.cpp)
    target_link_libraries(cluster-firmware-warning-lcd-tests PRIVATE cluster_core)
    if(CLUSTER_FIRMWARE_TEST_IMAGE)
        add_test(NAME firmware-warning-lcd COMMAND cluster-firmware-warning-lcd-tests "${CLUSTER_FIRMWARE_TEST_IMAGE}")
        set_tests_properties(firmware-warning-lcd PROPERTIES TIMEOUT 180)
    endif()
    add_executable(cluster-firmware-coding-tests tests/firmware_coding_tests.cpp)
    target_link_libraries(cluster-firmware-coding-tests PRIVATE cluster_core)
    if(CLUSTER_FIRMWARE_TEST_IMAGE)
        add_test(NAME firmware-coding COMMAND cluster-firmware-coding-tests "${CLUSTER_FIRMWARE_TEST_IMAGE}")
        set_tests_properties(firmware-coding PROPERTIES TIMEOUT 60)
    endif()
endif()

set_target_properties(cluster_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
add_library(cluster_native SHARED src/api.cpp)
target_link_libraries(cluster_native PRIVATE cluster_core)
install(TARGETS cluster_native LIBRARY DESTINATION lib RUNTIME DESTINATION lib)
if(BUILD_TESTING)
    add_executable(cluster-api-tests tests/api_tests.cpp)
    target_include_directories(cluster-api-tests PRIVATE src)
    target_link_libraries(cluster-api-tests PRIVATE cluster_native)
    add_test(NAME api COMMAND cluster-api-tests)
endif()

find_package(Python3 3.10 COMPONENTS Interpreter QUIET)
set(CLUSTER_MODDED_FIRMWARE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../kombi60-modded-firmware"
    CACHE PATH "Optional custom firmware sources for integration tests")
if(BUILD_TESTING AND Python3_Interpreter_FOUND AND
   EXISTS "${CLUSTER_MODDED_FIRMWARE_DIR}/tools/gen2_pages/build.py")
    add_test(NAME firmware-builder COMMAND ${Python3_EXECUTABLE} -m unittest discover -s tests -p test_*.py)
    set_tests_properties(firmware-builder PROPERTIES
        WORKING_DIRECTORY "${CLUSTER_MODDED_FIRMWARE_DIR}" TIMEOUT 30)
    add_executable(cluster-diagnostic-context-tests "${CLUSTER_MODDED_FIRMWARE_DIR}/tests/diagnostic_context_tests.cpp")
    target_link_libraries(cluster-diagnostic-context-tests PRIVATE cluster_core)
    add_test(NAME diagnostic-context-fixture COMMAND ${CMAKE_COMMAND} -E env
        "PYTHONPATH=${CLUSTER_MODDED_FIRMWARE_DIR}"
        ${Python3_EXECUTABLE} -m tests.diagnostic_context_fixture
        ${CMAKE_CURRENT_BINARY_DIR}/diagnostic-context)
    set_tests_properties(diagnostic-context-fixture PROPERTIES FIXTURES_SETUP diagnostic_context)
    add_test(NAME diagnostic-context COMMAND cluster-diagnostic-context-tests
        ${CMAKE_CURRENT_BINARY_DIR}/diagnostic-context)
    set_tests_properties(diagnostic-context PROPERTIES FIXTURES_REQUIRED diagnostic_context TIMEOUT 30)
    add_executable(cluster-diagnostic-client-tests "${CLUSTER_MODDED_FIRMWARE_DIR}/tests/diagnostic_client_tests.cpp")
    target_link_libraries(cluster-diagnostic-client-tests PRIVATE cluster_core)
    add_test(NAME diagnostic-client-fixture COMMAND ${CMAKE_COMMAND} -E env
        "PYTHONPATH=${CLUSTER_MODDED_FIRMWARE_DIR}"
        ${Python3_EXECUTABLE} -m tests.diagnostic_client_fixture
        ${CMAKE_CURRENT_BINARY_DIR}/diagnostic-client-test.bin)
    set_tests_properties(diagnostic-client-fixture PROPERTIES FIXTURES_SETUP diagnostic_client)
    add_test(NAME diagnostic-client COMMAND cluster-diagnostic-client-tests
        ${CMAKE_CURRENT_BINARY_DIR}/diagnostic-client-test.bin)
    set_tests_properties(diagnostic-client PROPERTIES FIXTURES_REQUIRED diagnostic_client TIMEOUT 30)
endif()
if(BUILD_TESTING AND Python3_Interpreter_FOUND AND CLUSTER_FIRMWARE_TEST_IMAGE AND NOT CLUSTER_SANITIZE)
    add_test(NAME firmware-nettodat COMMAND ${CMAKE_COMMAND} -E env
        CLUSTER_NATIVE_LIBRARY=$<TARGET_FILE:cluster_native> PYTHONPATH=${CMAKE_CURRENT_SOURCE_DIR}
        ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/firmware_coding_roundtrip.py "${CLUSTER_FIRMWARE_TEST_IMAGE}")
    set_tests_properties(firmware-nettodat PROPERTIES TIMEOUT 120)
endif()
if(BUILD_TESTING AND Python3_Interpreter_FOUND AND NOT CLUSTER_SANITIZE)
    execute_process(COMMAND ${Python3_EXECUTABLE} -c "import PySide6.QtWidgets"
        RESULT_VARIABLE qt_available OUTPUT_QUIET ERROR_QUIET)
    if(qt_available EQUAL 0)
        add_test(NAME pyside-ui COMMAND ${CMAKE_COMMAND} -E env
            QT_QPA_PLATFORM=offscreen CLUSTER_NATIVE_LIBRARY=$<TARGET_FILE:cluster_native>
            ${Python3_EXECUTABLE} -m unittest discover -s tests -p test_*.py)
        set_tests_properties(pyside-ui PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} TIMEOUT 30)
        if(CLUSTER_FIRMWARE_TEST_IMAGE AND CLUSTER_EEPROM_TEST_IMAGE)
            add_test(NAME firmware-obd-gen1 COMMAND ${CMAKE_COMMAND} -E env
                QT_QPA_PLATFORM=offscreen CLUSTER_NATIVE_LIBRARY=$<TARGET_FILE:cluster_native>
                PYTHONPATH=${CMAKE_CURRENT_SOURCE_DIR}
                ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/firmware_obd_ui.py
                "${CLUSTER_FIRMWARE_TEST_IMAGE}" "${CLUSTER_EEPROM_TEST_IMAGE}")
            set_tests_properties(firmware-obd-gen1 PROPERTIES TIMEOUT 90)
        endif()
        if(CLUSTER_GEN2_TEST_IMAGE AND CLUSTER_EEPROM_TEST_IMAGE)
            add_test(NAME firmware-obd-gen2 COMMAND ${CMAKE_COMMAND} -E env
                QT_QPA_PLATFORM=offscreen CLUSTER_NATIVE_LIBRARY=$<TARGET_FILE:cluster_native>
                PYTHONPATH=${CMAKE_CURRENT_SOURCE_DIR}
                ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/firmware_obd_ui.py
                "${CLUSTER_GEN2_TEST_IMAGE}" "${CLUSTER_EEPROM_TEST_IMAGE}")
            set_tests_properties(firmware-obd-gen2 PROPERTIES TIMEOUT 90)
            add_test(NAME firmware-gen2 COMMAND ${CMAKE_COMMAND} -E env
                QT_QPA_PLATFORM=offscreen CLUSTER_NATIVE_LIBRARY=$<TARGET_FILE:cluster_native>
                PYTHONPATH=${CMAKE_CURRENT_SOURCE_DIR}
                ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/firmware_gen2_tests.py
                "${CLUSTER_GEN2_TEST_IMAGE}" "${CLUSTER_EEPROM_TEST_IMAGE}")
            set_tests_properties(firmware-gen2 PROPERTIES TIMEOUT 180)
        endif()
        if(CLUSTER_FIRMWARE_TEST_IMAGE)
            add_test(NAME firmware-nettodat-ui COMMAND ${CMAKE_COMMAND} -E env
                QT_QPA_PLATFORM=offscreen CLUSTER_NATIVE_LIBRARY=$<TARGET_FILE:cluster_native>
                PYTHONPATH=${CMAKE_CURRENT_SOURCE_DIR}
                ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/firmware_coding_ui.py "${CLUSTER_FIRMWARE_TEST_IMAGE}")
            set_tests_properties(firmware-nettodat-ui PROPERTIES TIMEOUT 120)
            if(CLUSTER_EEPROM_TEST_IMAGE)
                foreach(feature units speed transmission)
                    add_test(NAME firmware-${feature} COMMAND ${CMAKE_COMMAND} -E env
                        QT_QPA_PLATFORM=offscreen CLUSTER_NATIVE_LIBRARY=$<TARGET_FILE:cluster_native>
                        PYTHONPATH=${CMAKE_CURRENT_SOURCE_DIR}
                        ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/firmware_${feature}_tests.py
                        "${CLUSTER_FIRMWARE_TEST_IMAGE}" "${CLUSTER_EEPROM_TEST_IMAGE}")
                    set_tests_properties(firmware-${feature} PROPERTIES TIMEOUT 120)
                endforeach()
            endif()
        endif()
    endif()
endif()

install(TARGETS cluster-cli RUNTIME DESTINATION bin)
install(FILES vendor/mame/LICENSE DESTINATION licenses RENAME MAME-LICENSE)

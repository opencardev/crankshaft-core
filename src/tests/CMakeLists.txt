# CMakeLists.txt for crankshaft-core tests

add_executable(crankshaft-core-tests
    test_main.cpp
    test_audio_router.cpp
    test_audio_math.cpp
    test_audio_outputs.cpp
    test_bluetooth_pairing_prompts.cpp
    test_aasdk_error_classification.cpp
    test_android_auto_transport_mode.cpp
    test_websocket_client_contract.cpp
    test_websocket_audio_pairing.cpp
    test_websocket_bluetooth.cpp
    test_bluetooth_pairing_agent.cpp
    test_bluetooth_request_tracker.cpp
    test_elm327_link.cpp
    test_tcp_transport.cpp
    test_uart_transport.cpp
    test_obd_mode01.cpp
    test_obd_service.cpp
    test_obd_profile.cpp
    test_obd_dtc.cpp
    test_ble_transport.cpp
)

target_include_directories(crankshaft-core-tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/..
)

target_link_libraries(crankshaft-core-tests PRIVATE crankshaft-core-lib gtest gmock)
target_link_libraries(crankshaft-core-tests PRIVATE Qt6::Core Qt6::WebSockets Qt6::DBus Qt6::Bluetooth)

enable_testing()
add_test(NAME crankshaft-core-tests COMMAND crankshaft-core-tests)

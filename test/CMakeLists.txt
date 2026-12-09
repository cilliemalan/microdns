include(FetchContent)

set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.17.0
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(googletest)

add_executable(microdns_tests
    answer_test.cpp
    api_test.cpp
    cache_json_test.cpp
    cache_test.cpp
    config_test.cpp
    dependencies_test.cpp
    dns_header_test.cpp
    dns_message_test.cpp
    dns_opt_test.cpp
    dns_question_test.cpp
    dns_record_test.cpp
    domain_name_test.cpp
    fault_set_test.cpp
    forwarder_test.cpp
    log_queue_test.cpp
    query_handler_test.cpp
    query_log_test.cpp
    query_log_buffer_test.cpp
    record_index_test.cpp
    record_json_test.cpp
    record_repository_test.cpp
    record_store_test.cpp
    record_test.cpp
    record_type_test.cpp
    startup_log_test.cpp
    static_files_test.cpp
    version_test.cpp
    wire_bytes_test.cpp
    wire_name_test.cpp
    zone_set_test.cpp
)
target_link_libraries(microdns_tests PRIVATE microdns microdns_warnings GTest::gtest_main)

# End-to-end tests that start a server in-process and talk to it over sockets.
add_executable(microdns_integration_tests
    integration/dns_client.cpp
    integration/dns_server_test.cpp
    integration/end_to_end_test.cpp
    integration/fault_test.cpp
    integration/forwarding_test.cpp
    integration/http_client.cpp
    integration/http_server_test.cpp
    integration/server_test.cpp
    integration/smoke_test.cpp
)
target_link_libraries(microdns_integration_tests PRIVATE microdns microdns_warnings GTest::gtest_main)

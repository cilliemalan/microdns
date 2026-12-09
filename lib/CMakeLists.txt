add_library(microdns STATIC
    src/answer.cpp
    src/cache.cpp
    src/cache_json.cpp
    src/config.cpp
    src/api.cpp
    src/dns_header.cpp
    src/dns_message.cpp
    src/dns_opt.cpp
    src/dns_question.cpp
    src/dns_record.cpp
    src/dns_server.cpp
    src/dns_socket.cpp
    src/forwarder.cpp
    src/domain_name.cpp
    src/fault_json.cpp
    src/fault_set.cpp
    src/http_server.cpp
    src/log_queue.cpp
    src/query_handler.cpp
    src/query_log.cpp
    src/query_log_buffer.cpp
    src/record.cpp
    src/record_index.cpp
    src/record_json.cpp
    src/record_repository.cpp
    src/record_store.cpp
    src/record_type.cpp
    src/server.cpp
    src/startup_log.cpp
    src/static_files.cpp
    src/version.cpp
    src/wire_bytes.cpp
    src/wire_name.cpp
    src/zone_set.cpp
)

target_include_directories(microdns PUBLIC include)
target_compile_definitions(microdns PRIVATE MICRODNS_VERSION="${PROJECT_VERSION}")
target_link_libraries(microdns
    PUBLIC nlohmann_json::nlohmann_json sqlite3 uwebsockets
    PRIVATE microdns_warnings
)

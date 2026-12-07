add_library(microdns STATIC
    src/domain_name.cpp
    src/record.cpp
    src/record_json.cpp
    src/record_type.cpp
    src/version.cpp
)

target_include_directories(microdns PUBLIC include)
target_compile_definitions(microdns PRIVATE MICRODNS_VERSION="${PROJECT_VERSION}")
target_link_libraries(microdns
    PUBLIC nlohmann_json::nlohmann_json sqlite3 uwebsockets
    PRIVATE microdns_warnings
)

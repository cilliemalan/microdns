add_library(microdns STATIC
    src/greeting.cpp
)

target_include_directories(microdns PUBLIC include)
target_link_libraries(microdns PRIVATE microdns_warnings)

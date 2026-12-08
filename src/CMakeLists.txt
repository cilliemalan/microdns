include(${PROJECT_SOURCE_DIR}/cmake/ClientAssets.cmake)

add_executable(microdns_exe main.cpp)
set_target_properties(microdns_exe PROPERTIES OUTPUT_NAME microdns)
target_link_libraries(microdns_exe PRIVATE microdns microdns_client_assets microdns_warnings)

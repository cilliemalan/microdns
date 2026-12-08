# The web client (client/), embedded in the executable as the
# microdns_client_assets library. libmicrodns does not link it, so the tests
# never depend on the client build.
#
# With MICRODNS_CLIENT_DIST empty, the build runs pnpm in client/ and writes
# the bundle to <build>/client-dist. Set it to embed a client built elsewhere,
# like the Docker build's node stage, without running pnpm.
set(MICRODNS_CLIENT_DIST "" CACHE PATH
    "Prebuilt web client to embed; empty builds client/ with pnpm")

set(client_source_dir ${PROJECT_SOURCE_DIR}/client)
set(client_cpp ${CMAKE_CURRENT_BINARY_DIR}/client_assets.cpp)

if(MICRODNS_CLIENT_DIST)
    set(client_dist ${MICRODNS_CLIENT_DIST})
    file(GLOB_RECURSE client_dist_depends CONFIGURE_DEPENDS ${client_dist}/*)
else()
    find_program(PNPM pnpm REQUIRED)
    set(client_dist ${CMAKE_BINARY_DIR}/client-dist)
    set(client_stamp ${CMAKE_BINARY_DIR}/client-dist.stamp)
    file(GLOB_RECURSE client_inputs CONFIGURE_DEPENDS
        ${client_source_dir}/src/*
        ${client_source_dir}/public/*)
    list(APPEND client_inputs
        ${client_source_dir}/index.html
        ${client_source_dir}/package.json
        ${client_source_dir}/pnpm-lock.yaml
        ${client_source_dir}/pnpm-workspace.yaml
        ${client_source_dir}/tsconfig.json
        ${client_source_dir}/vite.config.ts)
    add_custom_command(
        OUTPUT ${client_stamp}
        COMMAND ${PNPM} install --frozen-lockfile
        COMMAND ${CMAKE_COMMAND} -E env MICRODNS_CLIENT_OUT_DIR=${client_dist} ${PNPM} run build
        COMMAND ${CMAKE_COMMAND} -E touch ${client_stamp}
        WORKING_DIRECTORY ${client_source_dir}
        DEPENDS ${client_inputs}
        COMMENT "Building the web client with pnpm"
        VERBATIM)
    set(client_dist_depends ${client_stamp})
endif()

add_custom_command(
    OUTPUT ${client_cpp}
    COMMAND ${CMAKE_COMMAND} -DDIR=${client_dist} -DOUTPUT=${client_cpp}
            -P ${PROJECT_SOURCE_DIR}/cmake/EmbedFiles.cmake
    DEPENDS ${client_dist_depends} ${PROJECT_SOURCE_DIR}/cmake/EmbedFiles.cmake
    COMMENT "Embedding the web client"
    VERBATIM)

add_library(microdns_client_assets STATIC ${client_cpp})
target_include_directories(microdns_client_assets PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(microdns_client_assets PUBLIC microdns)

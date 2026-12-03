add_library(bluebird_utils
    src/json.c
    src/time.c
    src/uuid.c
    src/random.c
    src/hash.c
    src/asset.c
    src/platform.c
    src/encoding.c
    src/bb_config.c
    src/dir.c
)

target_include_directories(bluebird_utils
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

if(WIN32)
    target_link_libraries(bluebird_utils PUBLIC ws2_32)
endif()

target_link_libraries(bluebird_utils
    PUBLIC
        bluebird_error
)

add_library(BlueBird::utils ALIAS bluebird_utils)

if(BUILD_TESTS)
    add_subdirectory(tests)
endif()

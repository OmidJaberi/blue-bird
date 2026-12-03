add_library(bluebird_error
    src/error.c
)

target_include_directories(bluebird_error
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

add_library(BlueBird::error ALIAS bluebird_error)
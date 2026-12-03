add_library(bluebird_log
    src/log.c
    src/console_logger.c
    src/persist_logger.c
)

target_include_directories(bluebird_log
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_link_libraries(bluebird_log
    PUBLIC
        bluebird_error
        bluebird_persist
)

add_library(BlueBird::log ALIAS bluebird_log)

if(BUILD_TESTS)
    add_subdirectory(tests)
endif()

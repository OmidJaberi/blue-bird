add_library(bluebird_template
    src/ast.c
    src/parser.c
    src/renderer.c
    src/string_builder.c
    src/template.c
)

target_include_directories(bluebird_template
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal>
)

target_link_libraries(bluebird_template
    PUBLIC
        bluebird_error
        bluebird_utils
)

add_library(BlueBird::template ALIAS bluebird_template)

if(BUILD_TESTS)
    add_subdirectory(tests)
endif()

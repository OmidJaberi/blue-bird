cmake_minimum_required(VERSION 3.20)

project(
    BlueBird
    VERSION 0.3.0
    LANGUAGES C
)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(BUILD_TESTS "Build tests" ON)
option(BUILD_EXAMPLES "Build examples" ON)
option(BUILD_TOOLS "Build developer tools (codegen, migrate, etc.)" ON)
option(BLUEBIRD_INSTALL "Install Blue-Bird libraries, headers, and CMake package" OFF)

option(BB_ENABLE_SANITIZERS "Enable sanitizers" OFF)
option(BB_BUILD_BENCHMARKS "Build the micro-benchmarks (POSIX only; use a Release build)" OFF)
option(BB_WITH_TLS "Build with TLS/HTTPS/WSS support (requires OpenSSL)" OFF)
option(BB_WITH_SQLITE "Build the SQLite persistence backends (requires SQLite3)" ON)
option(BB_WITH_POSTGRES "Build the PostgreSQL model backend (requires libpq)" OFF)

if(BB_ENABLE_SANITIZERS)
    add_compile_options(
        -fsanitize=address
        -fsanitize=undefined
        -fno-omit-frame-pointer
        -g
    )

    add_link_options(
        -fsanitize=address
        -fsanitize=undefined
    )
endif()

# Thread library
if(WIN32)
    find_package(PThreads4W REQUIRED)
    set(BLUEBIRD_THREADS_TARGET PThreads4W::PThreads4W)
else()
    find_package(Threads REQUIRED)
    set(BLUEBIRD_THREADS_TARGET Threads::Threads)
endif()

# Global warnings
if(MSVC)
    add_compile_options(/W4)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
elseif(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    add_compile_options(
        -Wall
        -Wextra

        # -Wpedantic
        # DSL intentionally uses GNU statement expressions

        # -Werror
    )
elseif(CMAKE_C_COMPILER_ID MATCHES "Clang")
    add_compile_options(
        -Wall
        -Wextra
        -Wpedantic

        # Intentional GNU extensions
        -Wno-gnu-statement-expression-from-macro-expansion
        -Wno-gnu-zero-variadic-macro-arguments

        # -Werror
    )
endif()

# Tests
if(BUILD_TESTS)
    include(tests/cmake/BlueBirdTests.cmake)
    enable_testing()
    add_subdirectory(tests)
endif()

# Modules
# The benchmarks' scaling check is registered as a CTest test, so testing has to
# be enabled even when BUILD_TESTS is off (a lean benchmark-only configuration).
if(BB_BUILD_BENCHMARKS)
    enable_testing()
endif()

add_subdirectory(modules/error)
add_subdirectory(modules/utils)
add_subdirectory(modules/runtime)
add_subdirectory(modules/security)
add_subdirectory(modules/template)
add_subdirectory(modules/persist)
add_subdirectory(modules/log)
add_subdirectory(modules/web)


# Umbrella target
add_library(bluebird INTERFACE)

target_link_libraries(bluebird INTERFACE
    bluebird_web
    bluebird_persist
    bluebird_utils
    bluebird_log
    bluebird_error
    bluebird_runtime
    bluebird_template
    bluebird_security
)

add_library(BlueBird::bluebird ALIAS bluebird)

# Developer tools (bb-codegen, bb-migrate, etc.)
if(BUILD_TOOLS)
    add_subdirectory(tools/codegen)
    add_subdirectory(tools/migrate)
endif()

# Examples

if(BLUEBIRD_INSTALL)
    set(BLUEBIRD_INSTALL_TARGETS
        bluebird
        bluebird_error
        bluebird_utils
        bluebird_runtime
        bluebird_security
        bluebird_template
        bluebird_persist
        bluebird_log
        bluebird_web
    )

    # Give exported targets the stable, documented BlueBird::<module> names.
    set_target_properties(bluebird PROPERTIES EXPORT_NAME bluebird)
    foreach(_module error utils runtime security template persist log web)
        set_target_properties(bluebird_${_module} PROPERTIES EXPORT_NAME ${_module})
    endforeach()

    foreach(_target IN LISTS BLUEBIRD_INSTALL_TARGETS)
        get_target_property(_target_type ${_target} TYPE)
        if(NOT _target_type STREQUAL "INTERFACE_LIBRARY")
            install(TARGETS ${_target}
                EXPORT BlueBirdTargets
                ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
                LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
                RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
                INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
            )
        else()
            install(TARGETS ${_target} EXPORT BlueBirdTargets)
        endif()
    endforeach()

    foreach(_module error utils runtime security template persist log web)
        install(DIRECTORY "${PROJECT_SOURCE_DIR}/modules/${_module}/include/"
            DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
            FILES_MATCHING PATTERN "*.h"
        )
    endforeach()

    install(EXPORT BlueBirdTargets
        FILE BlueBirdTargets.cmake
        NAMESPACE BlueBird::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/BlueBird"
    )

    configure_package_config_file(
        "${PROJECT_SOURCE_DIR}/cmake/BlueBirdConfig.cmake.in"
        "${PROJECT_BINARY_DIR}/BlueBirdConfig.cmake"
        INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/BlueBird"
    )
    write_basic_package_version_file(
        "${PROJECT_BINARY_DIR}/BlueBirdConfigVersion.cmake"
        VERSION "${PROJECT_VERSION}"
        COMPATIBILITY SameMajorVersion
    )
    install(FILES
        "${PROJECT_BINARY_DIR}/BlueBirdConfig.cmake"
        "${PROJECT_BINARY_DIR}/BlueBirdConfigVersion.cmake"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/BlueBird"
    )

    # Ship the public project documentation with binary/source archive packages.
    install(FILES README.md LICENSE DESTINATION "${CMAKE_INSTALL_DOCDIR}")
    install(DIRECTORY docs/ DESTINATION "${CMAKE_INSTALL_DOCDIR}/docs"
        FILES_MATCHING PATTERN "*.md" PATTERN "*.svg"
    )
endif()

include(InstallRequiredSystemLibraries)
set(CPACK_PACKAGE_NAME "Blue-Bird")
set(CPACK_PACKAGE_VENDOR "Omid Jaberi")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "A modular backend and web framework in C")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "Blue-Bird-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
set(CPACK_RESOURCE_FILE_LICENSE "${PROJECT_SOURCE_DIR}/LICENSE")
set(CPACK_GENERATOR "TGZ;ZIP")
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY ON)
include(CPack)

if(BUILD_EXAMPLES)
    include("cmake/BlueBirdHelpers.cmake")
    add_subdirectory(examples)
endif()

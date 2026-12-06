cmake_minimum_required(VERSION 3.20)

project(
    BlueBird
    VERSION 0.3.0
    LANGUAGES C
)

if(MSVC)
    add_compile_options(/experimental:c11atomics)
endif()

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

# Umbrella target for in-tree consumers. Keep this target available in every
# configuration so examples and downstream add_subdirectory() users always
# inherit the public include directories and module dependencies.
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

# The single-archive distribution is needed only for installation/package
# builds. Keep ordinary development builds from compiling the module sources a
# second time.
if(BLUEBIRD_INSTALL)

# Optional dependency targets are discovered inside their module directories.
# Re-discover them here so they are visible to the top-level aggregate target
# and its aggregate object libraries (directory-scoped imported targets created
# by find_package() in a subdirectory are not visible to parent directories).
if(BB_WITH_SQLITE)
    find_package(SQLite3 REQUIRED)
endif()
if(BB_WITH_POSTGRES)
    find_package(PostgreSQL REQUIRED)
endif()
if(BB_WITH_TLS)
    find_package(OpenSSL REQUIRED COMPONENTS SSL Crypto)
endif()

# Aggregate static library
#
# The module libraries remain independently linkable. In addition, build a
# single archive containing every module object so non-CMake consumers can
# simply use -lbluebird. We compile a second set of module objects with the
# same target-level compile requirements as the modular libraries; nesting
# .a files inside another .a would not work with ordinary linkers.
function(bluebird_add_aggregate_objects module)
    get_target_property(_module_sources ${module} SOURCES)
    get_target_property(_module_source_dir ${module} SOURCE_DIR)
    if(NOT _module_sources)
        message(FATAL_ERROR "Blue-Bird module ${module} has no sources")
    endif()

    # SOURCES retains the relative paths originally passed to add_library().
    # The aggregate object target is created from the top-level directory, so
    # make those paths absolute (including paths inside source generator
    # expressions such as the optional TLS/stub selection).
    set(_aggregate_sources)
    foreach(_source IN LISTS _module_sources)
        if(NOT IS_ABSOLUTE "${_source}")
            string(REPLACE "src/" "${_module_source_dir}/src/" _source "${_source}")
        endif()
        list(APPEND _aggregate_sources "${_source}")
    endforeach()

    set(_objects_target "${module}_aggregate_objects")
    add_library(${_objects_target} OBJECT ${_aggregate_sources})
    set_target_properties(${_objects_target} PROPERTIES
        POSITION_INDEPENDENT_CODE ON)

    foreach(_property IN ITEMS
            INCLUDE_DIRECTORIES
            SYSTEM_INCLUDE_DIRECTORIES
            COMPILE_DEFINITIONS
            COMPILE_OPTIONS
            COMPILE_FEATURES
            POSITION_INDEPENDENT_CODE
            C_STANDARD
            C_STANDARD_REQUIRED
            C_EXTENSIONS
            MSVC_RUNTIME_LIBRARY)
        get_target_property(_value ${module} ${_property})
        if(_value)
            set_target_properties(${_objects_target} PROPERTIES
                ${_property} "${_value}")
        endif()
    endforeach()

    # Reapply the module's direct dependencies so their usage requirements
    # (notably optional backend headers and platform settings) are available
    # while compiling the aggregate objects.
    get_target_property(_module_links ${module} LINK_LIBRARIES)
    if(_module_links)
        target_link_libraries(${_objects_target} PRIVATE ${_module_links})
    endif()
endfunction()

set(BLUEBIRD_MODULES
    bluebird_error
    bluebird_utils
    bluebird_runtime
    bluebird_security
    bluebird_template
    bluebird_persist
    bluebird_log
    bluebird_web
)

set(BLUEBIRD_AGGREGATE_OBJECTS)
foreach(_module IN LISTS BLUEBIRD_MODULES)
    bluebird_add_aggregate_objects(${_module})
    list(APPEND BLUEBIRD_AGGREGATE_OBJECTS
        $<TARGET_OBJECTS:${_module}_aggregate_objects>)
endforeach()

add_library(bluebird_aggregate STATIC ${BLUEBIRD_AGGREGATE_OBJECTS})
set_target_properties(bluebird_aggregate PROPERTIES OUTPUT_NAME bluebird)

# Expose all public module headers and compile requirements through the
# aggregate target, without making consumers link the individual archives too.
set_target_properties(bluebird_aggregate PROPERTIES POSITION_INDEPENDENT_CODE ON)
foreach(_module IN LISTS BLUEBIRD_MODULES)
    get_target_property(_module_includes ${_module} INTERFACE_INCLUDE_DIRECTORIES)
    if(_module_includes)
        target_include_directories(bluebird_aggregate PUBLIC ${_module_includes})
    endif()

    get_target_property(_module_definitions ${_module} INTERFACE_COMPILE_DEFINITIONS)
    if(_module_definitions)
        target_compile_definitions(bluebird_aggregate PUBLIC ${_module_definitions})
    endif()

    get_target_property(_module_compile_options ${_module} INTERFACE_COMPILE_OPTIONS)
    if(_module_compile_options)
        target_compile_options(bluebird_aggregate PUBLIC ${_module_compile_options})
    endif()

    get_target_property(_module_compile_features ${_module} INTERFACE_COMPILE_FEATURES)
    if(_module_compile_features)
        target_compile_features(bluebird_aggregate PUBLIC ${_module_compile_features})
    endif()
endforeach()

# The aggregate archive contains Blue-Bird objects, but system libraries are
# still separate link dependencies for consumers.
target_link_libraries(bluebird_aggregate PUBLIC ${BLUEBIRD_THREADS_TARGET})
if(WIN32)
    target_link_libraries(bluebird_aggregate PUBLIC ws2_32)
endif()
if(BB_WITH_SQLITE)
    target_link_libraries(bluebird_aggregate PUBLIC SQLite::SQLite3)
endif()
if(BB_WITH_POSTGRES)
    target_link_libraries(bluebird_aggregate PUBLIC PostgreSQL::PostgreSQL)
endif()
if(BB_WITH_TLS)
    target_link_libraries(bluebird_aggregate PUBLIC OpenSSL::SSL OpenSSL::Crypto)
endif()

endif() # BLUEBIRD_INSTALL

# Developer tools (bb-codegen, bb-migrate, etc.)
if(BUILD_TOOLS)
    add_subdirectory(tools/codegen)
    add_subdirectory(tools/migrate)
endif()

# Examples

if(BLUEBIRD_INSTALL)
    set(BLUEBIRD_INSTALL_TARGETS
        bluebird_aggregate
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
    set_target_properties(bluebird_aggregate PROPERTIES EXPORT_NAME bluebird)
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

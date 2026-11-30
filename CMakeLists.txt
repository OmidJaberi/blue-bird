cmake_minimum_required(VERSION 3.20)

project(
    BlueBird
    VERSION 0.3.0
    LANGUAGES C
)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(BUILD_TESTS "Build tests" ON)
option(BUILD_EXAMPLES "Build examples" ON)
option(BUILD_TOOLS "Build developer tools (codegen, migrate, etc.)" ON)
option(BLUEBIRD_INSTALL "Install Blue-Bird" OFF)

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

# if(BLUEBIRD_INSTALL)
#     install(
#         FILES
#             cmake/BlueBirdHelpers.cmake
#         DESTINATION
#             lib/cmake/BlueBird
#     )
# endif()

if(BUILD_EXAMPLES)
    include("cmake/BlueBirdHelpers.cmake")
    add_subdirectory(examples)
endif()

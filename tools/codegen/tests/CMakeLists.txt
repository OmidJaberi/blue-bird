bb_add_module_tests(
    codegen
    bb_codegen_core
)

add_test(NAME codegen.test_migration_cli
    COMMAND ${CMAKE_COMMAND}
        -DCODEGEN=$<TARGET_FILE:bb-codegen>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/migration_cli
        -P ${CMAKE_CURRENT_SOURCE_DIR}/e2e/test_migration_cli.cmake)

# Security integration is independent of the optional persistence backend.
set(SECURITY_FIXTURES "${CMAKE_CURRENT_SOURCE_DIR}/e2e/security")
set(SECURITY_SCHEMA "${CMAKE_CURRENT_SOURCE_DIR}/e2e/fixtures/task.schema.json")
set(SECURITY_OUT "${CMAKE_CURRENT_BINARY_DIR}/security_generated")
set(SECURITY_OUTPUTS
    ${SECURITY_OUT}/Task_schema.generated.h
    ${SECURITY_OUT}/Task_schema.generated.c
    ${SECURITY_OUT}/TaskAccess_policy.generated.h
    ${SECURITY_OUT}/TaskAccess_policy.generated.c
    ${SECURITY_OUT}/SecuredTaskResource_resource.generated.h
    ${SECURITY_OUT}/SecuredTaskResource_resource.generated.c
    ${SECURITY_OUT}/SecuredTaskResource.openapi.generated.json
    ${SECURITY_OUT}/ArchiveResource_resource.generated.h
    ${SECURITY_OUT}/ArchiveResource_resource.generated.c
    ${SECURITY_OUT}/ArchiveResource.openapi.generated.json)
set(SECURITY_INPUTS
    ${SECURITY_SCHEMA}
    ${SECURITY_FIXTURES}/task.resource.json
    ${SECURITY_FIXTURES}/archive.resource.json
    ${SECURITY_FIXTURES}/task.policy.json)
add_custom_command(OUTPUT ${SECURITY_OUTPUTS}
    COMMAND $<TARGET_FILE:bb-codegen> generate --out ${SECURITY_OUT} ${SECURITY_INPUTS}
    DEPENDS bb-codegen ${SECURITY_INPUTS}
    VERBATIM)
add_executable(codegen_test_generated_security_works
    e2e/test_generated_security_works.c ${SECURITY_OUTPUTS})
target_include_directories(codegen_test_generated_security_works PRIVATE
    ${SECURITY_OUT}
    ${PROJECT_SOURCE_DIR}/modules/web/internal
    ${PROJECT_SOURCE_DIR}/modules/web/tests/support)
target_link_libraries(codegen_test_generated_security_works PRIVATE
    bluebird_web bluebird_security bluebird_persist)
set_target_properties(codegen_test_generated_security_works PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/e2e")
add_test(NAME codegen.test_generated_security_works COMMAND $<TARGET_FILE:codegen_test_generated_security_works>)
set_tests_properties(codegen.test_generated_security_works PROPERTIES TIMEOUT 30)

add_test(NAME codegen.test_security_cli
    COMMAND ${CMAKE_COMMAND}
        -DCODEGEN=$<TARGET_FILE:bb-codegen>
        -DFIXTURES=${SECURITY_FIXTURES}
        -DSCHEMA=${SECURITY_SCHEMA}
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/security_cli
        -P ${CMAKE_CURRENT_SOURCE_DIR}/e2e/test_security_cli.cmake)

# The end-to-end proof below links the real SQLite backend, so it is only
# built with SQLite (-DBB_WITH_SQLITE=OFF skips it).
if(NOT BB_WITH_SQLITE)
    message(STATUS "Skipping the codegen end-to-end test (needs BB_WITH_SQLITE)")
    return()
endif()

# ---------------------------
# End-to-end proof
#
# Runs the built bb-codegen binary against a fixture manifest at build
# time, then compiles the *generated* .h/.c together with a test harness
# and links it against the real persist/sqlite backend -- this is what
# actually proves the generated code compiles, links, and behaves
# correctly, not just that its text looks plausible.
# ---------------------------

set(BB_CODEGEN_E2E_FIXTURE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/e2e/fixtures)
set(BB_CODEGEN_E2E_OUT_DIR ${CMAKE_CURRENT_BINARY_DIR}/e2e_generated)

add_custom_command(
    OUTPUT
        ${BB_CODEGEN_E2E_OUT_DIR}/Task_schema.generated.h
        ${BB_CODEGEN_E2E_OUT_DIR}/Task_schema.generated.c
        ${BB_CODEGEN_E2E_OUT_DIR}/TaskResource_resource.generated.h
        ${BB_CODEGEN_E2E_OUT_DIR}/TaskResource_resource.generated.c
        ${BB_CODEGEN_E2E_OUT_DIR}/TaskResource.openapi.generated.json
    COMMAND
        $<TARGET_FILE:bb-codegen> generate
            --out ${BB_CODEGEN_E2E_OUT_DIR}
            ${BB_CODEGEN_E2E_FIXTURE_DIR}/task.schema.json
            ${BB_CODEGEN_E2E_FIXTURE_DIR}/task.resource.json
    DEPENDS
        bb-codegen
        ${BB_CODEGEN_E2E_FIXTURE_DIR}/task.schema.json
        ${BB_CODEGEN_E2E_FIXTURE_DIR}/task.resource.json
    COMMENT
        "bb-codegen: regenerating fixture schema for codegen e2e test"
)

add_executable(codegen_test_generated_schema_works
    e2e/test_generated_schema_works.c
    ${BB_CODEGEN_E2E_OUT_DIR}/Task_schema.generated.c
    ${BB_CODEGEN_E2E_OUT_DIR}/TaskResource_resource.generated.h
)

target_include_directories(codegen_test_generated_schema_works
    PRIVATE
        ${BB_CODEGEN_E2E_OUT_DIR}
)

target_link_libraries(codegen_test_generated_schema_works
    PRIVATE
        bluebird_persist
        bluebird_web
        bluebird_error
)

set_target_properties(codegen_test_generated_schema_works PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/e2e"
)

add_test(
    NAME "codegen.test_generated_schema_works"
    COMMAND $<TARGET_FILE:codegen_test_generated_schema_works>
)

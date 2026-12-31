# The SQLite integration tests inspect the database directly, so they link
# SQLite too; they skip themselves in a build with -DBB_WITH_SQLITE=OFF.
# The PostgreSQL test also talks to the server itself (libpq) and runs two
# `up` runs at once (threads); it skips itself unless the build has
# -DBB_WITH_POSTGRES=ON and BB_TEST_POSTGRES_URI points at a database.
set(BB_MIGRATE_TEST_LIBS
    ${BLUEBIRD_THREADS_TARGET}
)

if(BB_WITH_SQLITE)
    list(APPEND BB_MIGRATE_TEST_LIBS SQLite::SQLite3)
endif()

if(BB_WITH_POSTGRES)
    list(APPEND BB_MIGRATE_TEST_LIBS PostgreSQL::PostgreSQL)
endif()

bb_add_module_tests(
    migrate
    bb_migrate_core
    ${BB_MIGRATE_TEST_LIBS}
)

# Each test owns its SQL/database fixtures. Several integration tests use
# the same 0001_create_tasks.sql filename, so sharing a working directory
# races when CTest runs them in parallel.
get_property(migrate_tests DIRECTORY PROPERTY TESTS)
foreach(test_name IN LISTS migrate_tests)
    set(test_work "${CMAKE_CURRENT_BINARY_DIR}/work/${test_name}")
    file(MAKE_DIRECTORY "${test_work}")
    set_tests_properties("${test_name}" PROPERTIES WORKING_DIRECTORY "${test_work}")
endforeach()

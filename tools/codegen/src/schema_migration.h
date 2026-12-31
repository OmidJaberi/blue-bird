#ifndef BB_CODEGEN_SCHEMA_MIGRATION_H
#define BB_CODEGEN_SCHEMA_MIGRATION_H

#include "ir.h"

/* Project-level generator: a migration spans all persistence schemas, not
 * a single registry entry. The directory contains bb-migrate-compatible up
 * migrations and optional down/ scripts. No database is opened. */
int bb_codegen_migrations_run(const bb_codegen_project_t *project,
                              const char *out_dir, int check_only,
                              int allow_destructive);

#endif

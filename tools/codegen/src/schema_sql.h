#ifndef BB_CODEGEN_SCHEMA_SQL_H
#define BB_CODEGEN_SCHEMA_SQL_H

#include "schema_diff.h"

/* Generate SQL from a validated structured diff. On success caller owns
 * up/down (down is NULL when irreversible). No I/O. */
int bb_schema_sql(bb_json_t *before, bb_json_t *after, const bb_schema_diff_t *diff,
                  int allow_destructive, char **up, char **down);

#endif

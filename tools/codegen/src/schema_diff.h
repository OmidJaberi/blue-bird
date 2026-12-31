#ifndef BB_CODEGEN_SCHEMA_DIFF_H
#define BB_CODEGEN_SCHEMA_DIFF_H

#include "ir.h"

/* Snapshots are owned JSON arrays of validated, canonical persist.schema
 * manifests. Change records borrow pointers from these arrays. */
typedef enum {
    BB_SCHEMA_TABLE_ADD, BB_SCHEMA_TABLE_REMOVE, BB_SCHEMA_TABLE_MODIFY,
    BB_SCHEMA_FIELD_ADD, BB_SCHEMA_FIELD_REMOVE, BB_SCHEMA_FIELD_MODIFY,
    BB_SCHEMA_INDEX_ADD, BB_SCHEMA_INDEX_REMOVE, BB_SCHEMA_INDEX_MODIFY
} bb_schema_change_kind_t;

typedef struct {
    bb_schema_change_kind_t kind;
    const char *table;
    const char *member; /* NULL for entity changes */
    bb_json_t *before;
    bb_json_t *after;
} bb_schema_change_t;

typedef struct {
    bb_schema_change_t *items;
    size_t count;
} bb_schema_diff_t;

int bb_schema_snapshot(const bb_codegen_project_t *project, bb_json_t **out);
int bb_schema_snapshot_validate(bb_json_t *input, bb_json_t **out);
int bb_schema_diff(bb_json_t *before, bb_json_t *after, bb_schema_diff_t *out);
void bb_schema_diff_free(bb_schema_diff_t *diff);
void bb_schema_diff_print(const bb_schema_diff_t *diff);

/* Shared accessors for the SQL emitter. */
const char *bb_schema_text(bb_json_t *obj, const char *key);
int bb_schema_flag(bb_json_t *obj, const char *key);
bb_json_t *bb_schema_find(bb_json_t *array, const char *key, const char *value);
int bb_schema_option_equal(bb_json_t *a, bb_json_t *b, const char *key);

#endif

#ifndef BB_CODEGEN_IR_H
#define BB_CODEGEN_IR_H

#include "manifest.h"

/* Shared, generator-independent project representation. The parsed JSON
 * remains owned by the IR so existing generators can consume it without
 * lossy translation while later generators use normalized metadata. */
typedef struct {
    char *path;
    char *name;
    char *kind;
    int version;
    bb_json_t *manifest;
    size_t dependency_count;
    size_t *dependencies; /* indices into bb_codegen_project_t.manifests */
} bb_codegen_ir_manifest_t;

typedef struct {
    size_t count;
    bb_codegen_ir_manifest_t *manifests;
} bb_codegen_project_t;

/* Loads all manifests, validates project-wide uniqueness and resolves
 * persist.schema field references. On failure, prints a path-qualified
 * diagnostic and leaves out_project NULL. */
int bb_codegen_project_load(const char *const *paths, size_t count,
                            bb_codegen_project_t **out_project);
void bb_codegen_project_destroy(bb_codegen_project_t *project);

#endif

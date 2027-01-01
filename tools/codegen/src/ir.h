#ifndef BB_CODEGEN_IR_H
#define BB_CODEGEN_IR_H

#include "manifest.h"

typedef enum {
    BB_WEB_LIST, BB_WEB_CREATE, BB_WEB_GET, BB_WEB_UPDATE, BB_WEB_DELETE,
    BB_WEB_OPERATION_COUNT
} bb_codegen_web_operation_t;

extern const char *const bb_codegen_web_operation_names[BB_WEB_OPERATION_COUNT];
/* Returns zero for malformed/empty/duplicate operation lists. */
unsigned int bb_codegen_web_operations(bb_json_t *manifest);
/* Validates the web.resource property names, including security_policy. */
int bb_codegen_web_properties_valid(bb_json_t *manifest);

typedef enum {
    BB_ACCESS_UNSPECIFIED, BB_ACCESS_PUBLIC, BB_ACCESS_AUTHENTICATED,
    BB_ACCESS_PERMISSION, BB_ACCESS_ROLE, BB_ACCESS_DENY
} bb_codegen_access_mode_t;

typedef struct {
    bb_codegen_access_mode_t mode;
    size_t target; /* zero-based permission or role index, otherwise unused */
} bb_codegen_access_t;

/* Strings borrow from the IR-owned JSON; arrays are owned by the policy. */
typedef struct {
    const char *name;
    size_t permission_count;
    size_t *permissions;
} bb_codegen_ir_role_t;

typedef struct {
    const char *name;
    size_t permission_count;
    const char **permissions;
    size_t role_count;
    bb_codegen_ir_role_t *roles;
} bb_codegen_ir_policy_t;

/* Shared, generator-independent project representation. */
typedef struct {
    char *path;
    char *name;
    char *kind;
    int version;
    bb_json_t *manifest;
    size_t dependency_count;
    size_t *dependencies; /* indices into bb_codegen_project_t.manifests */
    unsigned int web_operations;
    bb_codegen_ir_policy_t *policy; /* owned by security.policy entries */
    const bb_codegen_ir_policy_t *resource_policy; /* borrowed by web.resource */
    bb_codegen_access_t access[BB_WEB_OPERATION_COUNT]; /* resolved access per operation */
} bb_codegen_ir_manifest_t;

struct bb_codegen_project {
    size_t count;
    bb_codegen_ir_manifest_t *manifests;
};

/* Load, validate and resolve all manifests before any generator runs. */
int bb_codegen_project_load(const char *const *paths, size_t count,
                            bb_codegen_project_t **out_project);
void bb_codegen_project_destroy(bb_codegen_project_t *project);

#endif

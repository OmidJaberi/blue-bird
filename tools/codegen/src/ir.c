#include "ir.h"
#include "security_ir.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *dupstr(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

void bb_codegen_project_destroy(bb_codegen_project_t *p)
{
    if (!p) return;
    for (size_t i = 0; i < p->count; ++i) {
        bb_codegen_ir_manifest_t *m = &p->manifests[i];
        bb_codegen_security_destroy(m->policy);
        free(m->path); free(m->name); free(m->kind); free(m->dependencies);
        if (m->manifest) bb_json_destroy(m->manifest);
    }
    free(p->manifests);
    free(p);
}

static long find_schema(const bb_codegen_project_t *p, const char *name)
{
    for (size_t i = 0; i < p->count; ++i)
        if (strcmp(p->manifests[i].kind, "persist.schema") == 0 &&
            strcmp(p->manifests[i].name, name) == 0) return (long)i;
    return -1;
}

int bb_codegen_project_load(const char *const *paths, size_t count,
                            bb_codegen_project_t **out_project)
{
    if (!out_project || (!paths && count) || count == 0) return -1;
    *out_project = NULL;
    bb_codegen_project_t *p = calloc(1, sizeof(*p));
    if (!p) return -1;
    p->manifests = calloc(count, sizeof(*p->manifests));
    if (!p->manifests) { free(p); return -1; }
    p->count = count;

    for (size_t i = 0; i < count; ++i) {
        bb_codegen_ir_manifest_t *m = &p->manifests[i];
        m->path = dupstr(paths[i]);
        m->manifest = bb_codegen_load_manifest(paths[i]);
        if (!m->path || !m->manifest) goto fail;
        const char *kind = bb_json_get_value_text(bb_json_object_get_value(m->manifest, "kind"));
        const char *name = bb_json_get_value_text(bb_json_object_get_value(m->manifest, "name"));
        m->kind = dupstr(kind); m->name = dupstr(name);
        m->version = bb_json_get_value_integer(bb_json_object_get_value(m->manifest, "version"));
        if (!m->kind || !m->name) goto fail;
        for (size_t j = 0; j < i; ++j) {
            if (strcmp(p->manifests[j].name, m->name) == 0 &&
                strcmp(p->manifests[j].kind, m->kind) == 0) {
                fprintf(stderr, "bb-codegen: %s: duplicate %s manifest name '%s' (also declared in %s)\n",
                        m->path, m->kind, m->name, p->manifests[j].path);
                goto fail;
            }
        }
    }

    /* Resolve explicit schema references into stable project indices. */
    for (size_t i = 0; i < count; ++i) {
        bb_codegen_ir_manifest_t *m = &p->manifests[i];
        if (strcmp(m->kind, "persist.schema") != 0) continue;
        bb_json_t *fields = bb_json_object_get_value(m->manifest, "fields");
        if (!fields || bb_json_get_type(fields) != BB_JSON_ARRAY) continue;
        size_t n = bb_json_get_size(fields);
        for (size_t j = 0; j < n; ++j) {
            bb_json_t *field = bb_json_array_get_index(fields, (unsigned int)j);
            bb_json_t *ref = field && bb_json_get_type(field) == BB_JSON_OBJECT
                ? bb_json_object_get_value(field, "references") : NULL;
            if (!ref) continue;
            bb_json_t *schema = bb_json_get_type(ref) == BB_JSON_OBJECT
                ? bb_json_object_get_value(ref, "schema") : NULL;
            bb_json_t *field_name = bb_json_get_type(ref) == BB_JSON_OBJECT
                ? bb_json_object_get_value(ref, "field") : NULL;
            if (!schema || bb_json_get_type(schema) != BB_JSON_TEXT ||
                !field_name || bb_json_get_type(field_name) != BB_JSON_TEXT) {
                fprintf(stderr, "bb-codegen: %s: fields[%zu].references requires string schema and field\n", m->path, j);
                goto fail;
            }
            const char *target_name = bb_json_get_value_text(schema);
            long target = find_schema(p, target_name);
            if (target < 0) {
                fprintf(stderr, "bb-codegen: %s: fields[%zu] references unknown schema '%s' (include it in this generation set)\n", m->path, j, target_name);
                goto fail;
            }
            bb_json_t *target_fields = bb_json_object_get_value(p->manifests[target].manifest, "fields");
            int found = 0;
            if (target_fields && bb_json_get_type(target_fields) == BB_JSON_ARRAY) {
                for (size_t k = 0; k < bb_json_get_size(target_fields); ++k) {
                    bb_json_t *tf = bb_json_array_get_index(target_fields, (unsigned int)k);
                    bb_json_t *tn = tf ? bb_json_object_get_value(tf, "name") : NULL;
                    if (tn && bb_json_get_type(tn) == BB_JSON_TEXT &&
                        strcmp(bb_json_get_value_text(tn), bb_json_get_value_text(field_name)) == 0) { found = 1; break; }
                }
            }
            if (!found) {
                fprintf(stderr, "bb-codegen: %s: fields[%zu] references missing field '%s' in schema '%s'\n",
                        m->path, j, bb_json_get_value_text(field_name), target_name);
                goto fail;
            }
            size_t *deps = realloc(m->dependencies, (m->dependency_count + 1) * sizeof(*deps));
            if (!deps) goto fail;
            m->dependencies = deps;
            m->dependencies[m->dependency_count++] = (size_t)target;
        }
    }
    /* Resolve web.resource -> persist.schema model references. */
    for (size_t i = 0; i < count; ++i) {
        bb_codegen_ir_manifest_t *m = &p->manifests[i];
        if (strcmp(m->kind, "web.resource") != 0) continue;
        m->web_operations = bb_codegen_web_operations(m->manifest);
        if (!m->web_operations || !bb_codegen_web_properties_valid(m->manifest)) {
            fprintf(stderr, "bb-codegen: %s: invalid operations or unsupported web.resource property\n", m->path);
            goto fail;
        }
        bb_json_t *schema = bb_json_object_get_value(m->manifest, "schema");
        if (!schema || bb_json_get_type(schema) != BB_JSON_TEXT) {
            fprintf(stderr, "bb-codegen: %s: web.resource requires a string schema reference\n", m->path);
            goto fail;
        }
        const char *target_name = bb_json_get_value_text(schema);
        long target = find_schema(p, target_name);
        if (target < 0) {
            fprintf(stderr, "bb-codegen: %s: references unknown persist.schema '%s' (include it in this generation set)\n", m->path, target_name);
            goto fail;
        }
        size_t *deps = realloc(m->dependencies, (m->dependency_count + 1) * sizeof(*deps));
        if (!deps) goto fail;
        m->dependencies = deps;
        m->dependencies[m->dependency_count++] = (size_t)target;
    }

    if (bb_codegen_security_resolve(p) != 0) goto fail;

    *out_project = p;
    return 0;
fail:
    bb_codegen_project_destroy(p);
    return -1;
}

#include "schema_diff.h"
#include "generators/persist_schema.h"
#include "table_spec.h"

#include <blue-bird/utils/platform.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define GET bb_json_object_get_value
#define AT(a, i) bb_json_array_get_index((a), (unsigned)(i))
#define SIZE bb_json_get_size

const char *bb_schema_text(bb_json_t *obj, const char *key)
{
    return bb_json_get_value_text(GET(obj, key));
}

int bb_schema_flag(bb_json_t *obj, const char *key)
{
    return bb_json_get_value_bool(GET(obj, key));
}

bb_json_t *bb_schema_find(bb_json_t *array, const char *key, const char *value)
{
    for (size_t i = 0; i < SIZE(array); ++i) {
        bb_json_t *obj = AT(array, i);
        const char *s = bb_schema_text(obj, key);
        if (s && strcmp(s, value) == 0) return obj;
    }
    return NULL;
}

int bb_schema_option_equal(bb_json_t *a, bb_json_t *b, const char *key)
{
    bb_json_t *x = GET(a, key), *y = GET(b, key);
    return (!x && !y) || (x && y && bb_json_equal(x, y));
}

static int put(bb_json_t *obj, const char *key, bb_json_t *value)
{
    if (!value) return -1;
    if (BB_FAILED(bb_json_object_set_value(obj, key, value))) {
        bb_json_destroy(value); return -1;
    }
    return 0;
}

static int push(bb_json_t *array, bb_json_t *value)
{
    if (!value) return -1;
    if (BB_FAILED(bb_json_array_push(array, value))) {
        bb_json_destroy(value); return -1;
    }
    return 0;
}

/* A strict migration subset: unknown metadata must not silently become SQL.
 * False boolean flags are normalized to absent. */
static bb_json_t *copy_options(bb_json_t *src, const char *const *keys, size_t count)
{
    bb_json_t *dst = bb_json_new_object();
    size_t present = 0;
    if (!dst) return NULL;
    for (size_t i = 0; i < count; ++i) {
        bb_json_t *v = GET(src, keys[i]);
        if (!v) continue;
        ++present;
        if (bb_json_get_type(v) == BB_JSON_BOOL && !bb_json_get_value_bool(v)) continue;
        if (put(dst, keys[i], bb_json_clone(v)) != 0) goto fail;
    }
    if (present != SIZE(src)) {
        fprintf(stderr, "bb-codegen: migration schema contains unsupported options (including nullable/rename metadata); use documented persist.schema options\n");
        goto fail;
    }
    return dst;
fail:
    bb_json_destroy(dst);
    return NULL;
}

/* SQLite identifiers are case-insensitive. Restrict to ASCII plain names
 * (also safe for Persist's unquoted SQL) and reserve internal names. */
static int identifier(const char *s)
{
    if (!s || !*s || strlen(s) >= 128 ||
        bb_strncasecmp(s, "sqlite_", 7) == 0 ||
        bb_strncasecmp(s, "__bb_codegen_", 13) == 0 ||
        bb_strcasecmp(s, "bb_schema_migrations") == 0) return 0;
    for (size_t i = 0; s[i]; ++i) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
              (i && c >= '0' && c <= '9'))) return 0;
    }
    return 1;
}

static int compare_names(const void *a, const void *b)
{
    bb_json_t *x = *(bb_json_t *const *)a, *y = *(bb_json_t *const *)b;
    return strcmp(bb_schema_text(x, "name"), bb_schema_text(y, "name"));
}

static int compare_tables(const void *a, const void *b)
{
    bb_json_t *x = *(bb_json_t *const *)a, *y = *(bb_json_t *const *)b;
    return strcmp(bb_schema_text(x, "table"), bb_schema_text(y, "table"));
}

static bb_json_t *sorted_clone(bb_json_t *array, int tables)
{
    size_t n = SIZE(array);
    bb_json_t **items = n ? calloc(n, sizeof(*items)) : NULL;
    bb_json_t *out = bb_json_new_array();
    if (!out || (n && !items)) goto fail;
    for (size_t i = 0; i < n; ++i) items[i] = AT(array, i);
    if (n) qsort(items, n, sizeof(*items), tables ? compare_tables : compare_names);
    for (size_t i = 0; i < n; ++i)
        if (push(out, bb_json_clone(items[i])) != 0) goto fail;
    free(items);
    return out;
fail:
    free(items);
    if (out) bb_json_destroy(out);
    return NULL;
}

static int names_valid(bb_json_t *array, const char *key, const char *path)
{
    for (size_t i = 0; i < SIZE(array); ++i) {
        const char *n = bb_schema_text(AT(array, i), key);
        if (!identifier(n)) {
            fprintf(stderr, "bb-codegen: %s: invalid or reserved SQLite identifier '%s'\n", path, n ? n : "");
            return -1;
        }
        for (size_t j = 0; j < i; ++j)
            if (bb_strcasecmp(n, bb_schema_text(AT(array, j), key)) == 0) {
                fprintf(stderr, "bb-codegen: %s: duplicate SQLite identifier '%s'\n", path, n);
                return -1;
            }
    }
    return 0;
}

static bb_json_t *normalize(bb_json_t *src, const char *path)
{
    static const char *const table_keys[] = {"version", "kind", "name", "table", "fields", "indexes"};
    static const char *const field_keys[] = {"name", "type", "size", "primary_key", "required", "unique",
        "auto_generate", "default", "min", "max", "min_length", "max_length", "references"};
    static const char *const index_keys[] = {"name", "fields", "unique"};
    const char *kind = bb_schema_text(src, "kind");
    if (!kind || strcmp(kind, "persist.schema") || !bb_schema_text(src, "name") ||
        bb_json_get_type(GET(src, "version")) != BB_JSON_INT || bb_json_get_value_integer(GET(src, "version")) != 1) {
        fprintf(stderr, "bb-codegen: %s: migrations require version 1 persist.schema manifests\n", path);
        return NULL;
    }
    if (bb_codegen_persist_schema_validate(src, path) != 0) return NULL;
    const char *table = bb_schema_text(src, "table");
    if (!table) table = bb_schema_text(src, "name");
    bb_json_t *fields = GET(src, "fields"), *indexes = GET(src, "indexes");
    if (!identifier(table) || names_valid(fields, "name", path) || names_valid(indexes, "name", path)) {
        fprintf(stderr, "bb-codegen: %s: invalid migration table/field/index names\n", path);
        return NULL;
    }
    if (SIZE(fields) > BB_MIGRATE_COLUMNS_MAX) {
        fprintf(stderr, "bb-codegen: %s: migration tables support at most %d fields\n", path, BB_MIGRATE_COLUMNS_MAX);
        return NULL;
    }
    bb_json_t *checked = copy_options(src, table_keys, sizeof table_keys / sizeof *table_keys);
    if (!checked) return NULL;
    bb_json_destroy(checked);
    bb_json_t *dst = bb_json_new_object();
    bb_json_t *fs = bb_json_new_array(), *ix = bb_json_new_array();
    if (!dst || !fs || !ix) goto fail;
    if (put(dst, "version", INTV(1)) || put(dst, "kind", TEXTV("persist.schema")) ||
        put(dst, "name", TEXTV(bb_schema_text(src, "name"))) || put(dst, "table", TEXTV(table))) goto fail;
    for (size_t i = 0; i < SIZE(fields); ++i) {
        bb_json_t *f = AT(fields, i);
        if (push(fs, copy_options(f, field_keys, sizeof field_keys / sizeof *field_keys))) goto fail;
    }
    for (size_t i = 0; i < SIZE(indexes); ++i)
        if (push(ix, copy_options(AT(indexes, i), index_keys, sizeof index_keys / sizeof *index_keys))) goto fail;
    if (put(dst, "fields", sorted_clone(fs, 0)) || put(dst, "indexes", sorted_clone(ix, 0))) goto fail;
    bb_json_destroy(fs); bb_json_destroy(ix);
    return dst;
fail:
    if (dst) bb_json_destroy(dst);
    if (fs) bb_json_destroy(fs);
    if (ix) bb_json_destroy(ix);
    return NULL;
}

/* Tables and indexes share a SQLite namespace. */
static int global_names_valid(bb_json_t *tables)
{
    if (names_valid(tables, "table", "project")) return -1;
    bb_json_t *all = bb_json_new_array();
    if (!all) return -1;
    for (size_t i = 0; i < SIZE(tables); ++i) {
        bb_json_t *t = AT(tables, i);
        if (push(all, OBJ(KEY("name", TEXTV(bb_schema_text(t, "table")))))) goto fail;
        for (size_t j = 0; j < SIZE(GET(t, "indexes")); ++j)
            if (push(all, bb_json_clone(AT(GET(t, "indexes"), j)))) goto fail;
    }
    int rc = names_valid(all, "name", "project (tables and indexes)");
    bb_json_destroy(all);
    return rc;
fail:
    bb_json_destroy(all);
    return -1;
}

int bb_schema_snapshot_validate(bb_json_t *input, bb_json_t **out)
{
    *out = NULL;
    if (bb_json_get_type(input) != BB_JSON_ARRAY) return -1;
    bb_json_t *tables = bb_json_new_array();
    if (!tables) return -1;
    for (size_t i = 0; i < SIZE(input); ++i)
        if (push(tables, normalize(AT(input, i), "migration snapshot"))) goto fail;
    if (global_names_valid(tables)) goto fail;
    *out = sorted_clone(tables, 1);
    bb_json_destroy(tables);
    return *out ? 0 : -1;
fail:
    bb_json_destroy(tables);
    return -1;
}

int bb_schema_snapshot(const bb_codegen_project_t *project, bb_json_t **out)
{
    *out = NULL;
    bb_json_t *tables = bb_json_new_array();
    if (!tables) return -1;
    for (size_t i = 0; i < project->count; ++i) {
        const bb_codegen_ir_manifest_t *m = &project->manifests[i];
        if (strcmp(m->kind, "persist.schema") != 0) {
            fprintf(stderr, "bb-codegen: %s: --migrations accepts only persist.schema manifests\n", m->path);
            goto fail;
        }
        if (push(tables, normalize(m->manifest, m->path))) goto fail;
    }
    if (global_names_valid(tables)) goto fail;
    *out = sorted_clone(tables, 1);
    bb_json_destroy(tables);
    return *out ? 0 : -1;
fail:
    bb_json_destroy(tables);
    return -1;
}

static int add(bb_schema_diff_t *d, bb_schema_change_kind_t kind, const char *table,
               const char *member, bb_json_t *a, bb_json_t *b)
{
    if (d->count >= SIZE_MAX / sizeof(*d->items)) return -1;
    bb_schema_change_t *p = realloc(d->items, (d->count + 1) * sizeof(*p));
    if (!p) return -1;
    d->items = p;
    p[d->count++] = (bb_schema_change_t){kind, table, member, a, b};
    return 0;
}

static int members(bb_schema_diff_t *d, const char *table, bb_json_t *a, bb_json_t *b,
                   bb_schema_change_kind_t added, bb_schema_change_kind_t removed,
                   bb_schema_change_kind_t modified)
{
    for (size_t i = 0; i < SIZE(a); ++i) {
        bb_json_t *old = AT(a, i);
        const char *name = bb_schema_text(old, "name");
        bb_json_t *new = bb_schema_find(b, "name", name);
        if (!new) { if (add(d, removed, table, name, old, NULL)) return -1; }
        else if (!bb_json_equal(old, new) && add(d, modified, table, name, old, new)) return -1;
    }
    for (size_t i = 0; i < SIZE(b); ++i) {
        bb_json_t *new = AT(b, i);
        const char *name = bb_schema_text(new, "name");
        if (!bb_schema_find(a, "name", name) && add(d, added, table, name, NULL, new)) return -1;
    }
    return 0;
}

int bb_schema_diff(bb_json_t *before, bb_json_t *after, bb_schema_diff_t *out)
{
    memset(out, 0, sizeof(*out));
    for (size_t i = 0; i < SIZE(before); ++i) {
        bb_json_t *a = AT(before, i);
        const char *table = bb_schema_text(a, "table");
        bb_json_t *b = bb_schema_find(after, "table", table);
        if (!b) { if (add(out, BB_SCHEMA_TABLE_REMOVE, table, NULL, a, NULL)) goto fail; }
        else {
            if (!bb_schema_option_equal(a,b,"name") && add(out,BB_SCHEMA_TABLE_MODIFY,table,NULL,a,b)) goto fail;
            if (members(out, table, GET(a,"fields"), GET(b,"fields"), BB_SCHEMA_FIELD_ADD, BB_SCHEMA_FIELD_REMOVE, BB_SCHEMA_FIELD_MODIFY) ||
                members(out, table, GET(a,"indexes"), GET(b,"indexes"), BB_SCHEMA_INDEX_ADD, BB_SCHEMA_INDEX_REMOVE, BB_SCHEMA_INDEX_MODIFY)) goto fail;
        }
    }
    for (size_t i = 0; i < SIZE(after); ++i) {
        bb_json_t *b = AT(after, i);
        const char *table = bb_schema_text(b, "table");
        if (!bb_schema_find(before, "table", table) && add(out, BB_SCHEMA_TABLE_ADD, table, NULL, NULL,b)) goto fail;
    }
    return 0;
fail:
    bb_schema_diff_free(out);
    return -1;
}

void bb_schema_diff_free(bb_schema_diff_t *d)
{
    free(d->items);
    memset(d, 0, sizeof(*d));
}

void bb_schema_diff_print(const bb_schema_diff_t *d)
{
    static const char *const kinds[] = {"add table", "remove table", "modify entity",
        "add field", "remove field", "modify field", "add index", "remove index", "modify index"};
    static const char *const props[] = {"type", "size", "primary_key", "required", "default",
        "unique", "min", "max", "min_length", "max_length", "auto_generate", "references"};
    for (size_t i = 0; i < d->count; ++i) {
        const bb_schema_change_t *c = &d->items[i];
        printf("bb-codegen: %s %s%s%s", kinds[c->kind], c->table, c->member ? "." : "", c->member ? c->member : "");
        if (c->kind == BB_SCHEMA_FIELD_MODIFY)
            for (size_t j = 0; j < sizeof props / sizeof *props; ++j)
                if (!bb_schema_option_equal(c->before,c->after,props[j])) printf(" [%s]",props[j]);
        printf("\n");
    }
}

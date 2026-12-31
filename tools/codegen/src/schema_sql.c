#include "schema_sql.h"
#include "table_spec.h"

#include <blue-bird/utils/platform.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GET bb_json_object_get_value
#define SIZE bb_json_get_size
#define AT(a,i) bb_json_array_get_index((a),(unsigned)(i))
#define TXT bb_schema_text
#define FLAG bb_schema_flag
#define FIND bb_schema_find
#define SAME bb_schema_option_equal

typedef struct {
    char *data;
    size_t len, cap;
    int failed;
} sql_buffer_t;

static void append(sql_buffer_t *s, const char *fmt, ...)
{
    if (s->failed) return;
    va_list a, b;
    va_start(a, fmt);
    va_copy(b, a);
    int n = vsnprintf(NULL, 0, fmt, a);
    va_end(a);
    if (n < 0 || (size_t)n >= SIZE_MAX - s->len) goto fail;
    size_t needed = s->len + (size_t)n + 1;
    if (needed > s->cap) {
        size_t cap = s->cap ? s->cap : 256;
        while (cap < needed) {
            if (cap > SIZE_MAX / 2) { cap = needed; break; }
            cap *= 2;
        }
        char *p = realloc(s->data, cap);
        if (!p) goto fail;
        s->data = p; s->cap = cap;
    }
    if (vsnprintf(s->data + s->len, s->cap - s->len, fmt, b) != n) goto fail;
    s->len += (size_t)n;
    va_end(b);
    return;
fail:
    va_end(b);
    s->failed = 1;
}

/* Identifiers have already been validated as plain ASCII names by
 * schema_diff; quote them anyway (SQL keywords are legal identifiers).
 * String defaults are values, never SQL expressions. */
static int multiline(bb_json_t *value)
{
    return bb_json_get_type(value) == BB_JSON_TEXT &&
           strpbrk(bb_json_get_value_text(value), "\r\n") != NULL;
}

static void literal(sql_buffer_t *s, bb_json_t *v)
{
    if (bb_json_get_type(v) == BB_JSON_INT) {
        append(s, "%d", bb_json_get_value_integer(v));
    } else if (multiline(v)) {
        /* Avoid embedding literal CR/LF in SQL (Git may change endings). */
        append(s, "(CAST(X'");
        for (const unsigned char *p = (const unsigned char *)bb_json_get_value_text(v); *p; ++p)
            append(s, "%02X", (unsigned)*p);
        append(s, "' AS TEXT))");
    } else {
        append(s, "'");
        for (const char *p = bb_json_get_value_text(v); *p; ++p) {
            if (*p == '\'') append(s, "''");
            else append(s, "%c", *p);
        }
        append(s, "'");
    }
}

static int different_sql(bb_json_t *a, bb_json_t *b)
{
    static const char *const keys[] = {"type","primary_key","required","unique","default",
        "min","max","min_length","max_length"};
    for (size_t i = 0; i < sizeof keys / sizeof *keys; ++i)
        if (!SAME(a,b,keys[i])) return 1;
    return 0;
}

static int rebuild_needed(bb_json_t *a, bb_json_t *b)
{
    bb_json_t *af = GET(a,"fields"), *bf = GET(b,"fields");
    for (size_t i = 0; i < SIZE(af); ++i) {
        bb_json_t *f = AT(af,i), *g = FIND(bf,"name",TXT(f,"name"));
        if (!g || different_sql(f,g)) return 1;
    }
    for (size_t i = 0; i < SIZE(bf); ++i) {
        bb_json_t *g = AT(bf,i);
        if (!FIND(af,"name",TXT(g,"name")) &&
            (FLAG(g,"unique") || multiline(GET(g,"default")))) return 1;
    }
    return 0;
}

static void definition(sql_buffer_t *s, bb_json_t *f)
{
    const char *name = TXT(f,"name"), *type = TXT(f,"type");
    append(s, "\"%s\" %s", name, bb_migrate_sql_type_for(BB_MIGRATE_DIALECT_SQLITE,type));
    if (FLAG(f,"primary_key")) append(s, " PRIMARY KEY NOT NULL");
    else if (FLAG(f,"required")) append(s, " NOT NULL");
    if (FLAG(f,"unique") && !FLAG(f,"primary_key")) append(s, " UNIQUE");
    if (GET(f,"default")) { append(s, " DEFAULT "); literal(s,GET(f,"default")); }
    if (FLAG(f,"required") && strcmp(type,"string") == 0)
        append(s, " CHECK (length(CAST(\"%s\" AS BLOB)) > 0)",name);
    if (GET(f,"min")) append(s," CHECK (\"%s\" >= %d)",name,bb_json_get_value_integer(GET(f,"min")));
    if (GET(f,"max")) append(s," CHECK (\"%s\" <= %d)",name,bb_json_get_value_integer(GET(f,"max")));
    if (GET(f,"min_length")) append(s," CHECK (length(CAST(\"%s\" AS BLOB)) >= %d)",name,bb_json_get_value_integer(GET(f,"min_length")));
    if (GET(f,"max_length")) append(s," CHECK (length(CAST(\"%s\" AS BLOB)) <= %d)",name,bb_json_get_value_integer(GET(f,"max_length")));
}

static void create_table(sql_buffer_t *s, bb_json_t *t, const char *name)
{
    append(s,"CREATE TABLE \"%s\" (\n",name);
    bb_json_t *fields = GET(t,"fields");
    for (size_t i = 0; i < SIZE(fields); ++i) {
        append(s,"    "); definition(s,AT(fields,i));
        append(s,i+1 < SIZE(fields) ? ",\n" : "\n");
    }
    append(s,");\n");
}

static void create_index(sql_buffer_t *s, const char *table, bb_json_t *idx)
{
    append(s,"CREATE %sINDEX \"%s\" ON \"%s\" (", FLAG(idx,"unique") ? "UNIQUE " : "",TXT(idx,"name"),table);
    bb_json_t *fields = GET(idx,"fields");
    for (size_t i = 0; i < SIZE(fields); ++i)
        append(s,"%s\"%s\"",i ? ", " : "",bb_json_get_value_text(AT(fields,i)));
    append(s,");\n");
}

/* Rebuilds are transactional under bb-migrate. Refuse unexpected objects
 * rather than dropping triggers, indexes, or columns installed out of band.
 * Views cannot reliably be attributed to a table using SQLite metadata. */
static void guard_start(sql_buffer_t *s)
{
    append(s,"CREATE TEMP TABLE \"__bb_codegen_guard\" (ok INTEGER NOT NULL CHECK (ok = 1));\n");
}

static void guard_end(sql_buffer_t *s)
{
    append(s,"DROP TABLE temp.\"__bb_codegen_guard\";\n");
}

static void guard_shape(sql_buffer_t *s, bb_json_t *old)
{
    const char *table = TXT(old,"table");
    bb_json_t *fields = GET(old,"fields"), *indexes = GET(old,"indexes");
    append(s,"-- Refuse untracked columns, indexes, triggers, views or foreign keys before replacing %s.\n",table);
    guard_start(s);
    append(s,"INSERT INTO temp.\"__bb_codegen_guard\" SELECT "
        "(SELECT count(*) FROM pragma_table_xinfo('%s')) = %zu AND "
        "NOT EXISTS (SELECT 1 FROM pragma_table_xinfo('%s') WHERE name NOT IN (",table,SIZE(fields),table);
    for (size_t i = 0; i < SIZE(fields); ++i) append(s,"%s'%s'",i?",":"",TXT(AT(fields,i),"name"));
    append(s,"))");
    for (size_t i = 0; i < SIZE(fields); ++i) {
        bb_json_t *f = AT(fields,i);
        append(s," AND EXISTS (SELECT 1 FROM pragma_table_xinfo('%s') WHERE "
            "name = '%s' AND upper(type) = '%s' AND pk = %d AND \"notnull\" = %d AND hidden = 0)",
            table,TXT(f,"name"),bb_migrate_sql_type_for(BB_MIGRATE_DIALECT_SQLITE,TXT(f,"type")),
            FLAG(f,"primary_key") ? 1 : 0, FLAG(f,"primary_key") || FLAG(f,"required") ? 1 : 0);
    }
    append(s," AND NOT EXISTS (SELECT 1 FROM sqlite_master WHERE type = 'view' OR "
        "(type = 'trigger' AND tbl_name = '%s' COLLATE NOCASE)) AND "
        "NOT EXISTS (SELECT 1 FROM sqlite_master AS m, pragma_foreign_key_list(m.name) AS f "
        "WHERE m.type = 'table' AND (m.name = '%s' COLLATE NOCASE OR f.\"table\" = '%s' COLLATE NOCASE)) AND "
        "NOT EXISTS (SELECT 1 FROM pragma_index_list('%s') WHERE origin = 'c'",table,table,table,table);
    if (SIZE(indexes)) {
        append(s," AND name NOT IN (");
        for (size_t i = 0; i < SIZE(indexes); ++i) append(s,"%s'%s'",i?",":"",TXT(AT(indexes,i),"name"));
        append(s,")");
    }
    append(s,");\n");
    guard_end(s);
}

static void rebuild(sql_buffer_t *s, bb_json_t *old, bb_json_t *new)
{
    const char *table = TXT(new,"table");
    bb_json_t *af = GET(old,"fields"), *bf = GET(new,"fields");
    /* SQLite's INTEGER PRIMARY KEY auto-assigns NULL, so explicitly reject
     * NULL when changing the key. Type conversions must be lossless. */
    for (size_t i = 0; i < SIZE(bf); ++i) {
        bb_json_t *b = AT(bf,i);
        const char *name = TXT(b,"name");
        bb_json_t *a = FIND(af,"name",name);
        if (!a) continue;
        if (FLAG(b,"primary_key") && !FLAG(a,"primary_key")) {
            guard_start(s);
            append(s,"INSERT INTO temp.\"__bb_codegen_guard\" SELECT NOT EXISTS "
                "(SELECT 1 FROM \"%s\" WHERE \"%s\" IS NULL);\n",table,name);
            guard_end(s);
        }
        if (!SAME(a,b,"type")) {
            guard_start(s);
            if (strcmp(TXT(b,"type"),"int") == 0)
                append(s,"-- Reject non-canonical or out-of-range integer text.\n"
                    "INSERT INTO temp.\"__bb_codegen_guard\" SELECT NOT EXISTS "
                    "(SELECT 1 FROM \"%s\" WHERE \"%s\" IS NOT NULL AND "
                    "(typeof(\"%s\") <> 'text' OR CAST(CAST(\"%s\" AS INTEGER) AS TEXT) <> \"%s\" "
                    "OR CAST(\"%s\" AS INTEGER) NOT BETWEEN -2147483648 AND 2147483647));\n",
                    table,name,name,name,name,name);
            else
                append(s,"INSERT INTO temp.\"__bb_codegen_guard\" SELECT NOT EXISTS "
                    "(SELECT 1 FROM \"%s\" WHERE \"%s\" IS NOT NULL AND "
                    "(typeof(\"%s\") <> 'integer' OR \"%s\" NOT BETWEEN -2147483648 AND 2147483647 "
                    "OR length(CAST(\"%s\" AS TEXT)) >= %d));\n",
                    table,name,name,name,name,bb_json_get_value_integer(GET(b,"size")));
            guard_end(s);
        }
    }
    create_table(s,new,"__bb_codegen_rebuild");
    append(s,"INSERT INTO \"__bb_codegen_rebuild\" (");
    size_t copied = 0;
    for (size_t i = 0; i < SIZE(bf); ++i) {
        const char *n = TXT(AT(bf,i),"name");
        if (FIND(af,"name",n)) append(s,"%s\"%s\"",copied++?", ":"",n);
    }
    append(s,") SELECT ");
    copied = 0;
    for (size_t i = 0; i < SIZE(bf); ++i) {
        bb_json_t *b = AT(bf,i);
        const char *n = TXT(b,"name");
        bb_json_t *a = FIND(af,"name",n);
        if (!a) continue;
        append(s,"%s",copied++?", ":"");
        if (SAME(a,b,"type")) append(s,"\"%s\"",n);
        else append(s,"CAST(\"%s\" AS %s)",n,bb_migrate_sql_type_for(BB_MIGRATE_DIALECT_SQLITE,TXT(b,"type")));
    }
    append(s," FROM \"%s\";\nDROP TABLE \"%s\";\nALTER TABLE \"__bb_codegen_rebuild\" RENAME TO \"%s\";\n",table,table,table);
}

static int preflight(bb_json_t *before, bb_json_t *after, const bb_schema_diff_t *diff,
                     int allow, int *irreversible)
{
    *irreversible = 0;
    /* Existing layer doesn't enforce references (including foreign_keys
     * PRAGMA). Refuse instead of claiming an unenforced SQL relationship. */
    for (size_t i = 0; i < SIZE(after); ++i) {
        bb_json_t *t = AT(after,i);
        for (size_t j = 0; j < SIZE(GET(t,"fields")); ++j) {
            bb_json_t *f = AT(GET(t,"fields"),j);
            if (GET(f,"references")) {
                fprintf(stderr,"bb-codegen: %s.%s: SQL foreign keys are not supported by Persist; write and manage this migration manually\n",TXT(t,"table"),TXT(f,"name"));
                return -1;
            }
        }
    }
    for (size_t i = 0; i < diff->count; ++i) {
        const bb_schema_change_t *c = &diff->items[i];
        int destructive = c->kind == BB_SCHEMA_TABLE_REMOVE || c->kind == BB_SCHEMA_FIELD_REMOVE;
        if (c->kind == BB_SCHEMA_FIELD_MODIFY && !SAME(c->before,c->after,"type")) {
            const char *a = TXT(c->before,"type"), *b = TXT(c->after,"type");
            if (!((!strcmp(a,"int") && !strcmp(b,"string")) || (!strcmp(a,"string") && !strcmp(b,"int")))) {
                fprintf(stderr,"bb-codegen: %s.%s: unsupported type conversion %s -> %s; write an explicit data migration\n",c->table,c->member,a,b);
                return -1;
            }
            destructive = 1;
        }
        if (c->kind == BB_SCHEMA_FIELD_MODIFY && GET(c->before,"size") && GET(c->after,"size") &&
            bb_json_get_value_integer(GET(c->after,"size")) < bb_json_get_value_integer(GET(c->before,"size")))
            destructive = 1;
        if (destructive && !allow) {
            fprintf(stderr,"bb-codegen: %s%s%s: potentially destructive change; no rename is inferred. Review the diff and use --allow-destructive only for intentional changes\n",
                c->table,c->member?".":"",c->member?c->member:"");
            return -1;
        }
        if (destructive || c->kind == BB_SCHEMA_TABLE_ADD || c->kind == BB_SCHEMA_FIELD_ADD) *irreversible = 1;
        if (c->kind == BB_SCHEMA_FIELD_ADD && (FLAG(c->after,"primary_key") ||
            (FLAG(c->after,"required") && !GET(c->after,"default")))) {
            fprintf(stderr,"bb-codegen: %s.%s: adding a primary key or required field without a default needs an explicit backfill\n",c->table,c->member);
            return -1;
        }
        if (c->kind == BB_SCHEMA_TABLE_REMOVE || c->kind == BB_SCHEMA_FIELD_REMOVE) {
            bb_json_t *candidates = c->kind == BB_SCHEMA_TABLE_REMOVE ? after :
                GET(FIND(after,"table",c->table),"fields");
            const char *key = c->kind == BB_SCHEMA_TABLE_REMOVE ? "table" : "name";
            const char *name = c->member ? c->member : c->table;
            for (size_t j = 0; j < SIZE(candidates); ++j)
                if (bb_strcasecmp(name,TXT(AT(candidates,j),key)) == 0) {
                    fprintf(stderr,"bb-codegen: %s: case-only SQLite rename requires a manual migration\n",name);
                    return -1;
                }
        }
    }
    /* At least one column must be carried over; otherwise a rebuild has
     * no reliable row identity or way to preserve data. */
    for (size_t i = 0; i < SIZE(before); ++i) {
        bb_json_t *a = AT(before,i), *b = FIND(after,"table",TXT(a,"table"));
        if (!b) continue;
        int shared = 0;
        for (size_t j = 0; j < SIZE(GET(a,"fields")); ++j)
            if (FIND(GET(b,"fields"),"name",TXT(AT(GET(a,"fields"),j),"name"))) shared = 1;
        if (!shared) {
            fprintf(stderr,"bb-codegen: %s: no columns remain; explicit data migration required\n",TXT(a,"table"));
            return -1;
        }
    }
    return 0;
}

static char *emit(bb_json_t *before, bb_json_t *after)
{
    sql_buffer_t s = {0};
    append(&s,"-- SQLite; apply transactionally with bb-migrate.\n");
    /* Guard shapes before dropping even known indexes. */
    for (size_t i = 0; i < SIZE(before); ++i) {
        bb_json_t *a = AT(before,i), *b = FIND(after,"table",TXT(a,"table"));
        if (!b || rebuild_needed(a,b)) guard_shape(&s,a);
    }
    /* Release index names globally before tables/indexes are created. */
    for (size_t i = 0; i < SIZE(before); ++i) {
        bb_json_t *a = AT(before,i), *b = FIND(after,"table",TXT(a,"table"));
        bb_json_t *ai = GET(a,"indexes"), *bi = GET(b,"indexes");
        for (size_t j = 0; j < SIZE(ai); ++j) {
            bb_json_t *idx = AT(ai,j), *new = FIND(bi,"name",TXT(idx,"name"));
            if (!new || !bb_json_equal(idx,new) || rebuild_needed(a,b))
                append(&s,"DROP INDEX \"%s\";\n",TXT(idx,"name"));
        }
    }
    for (size_t i = 0; i < SIZE(before); ++i) {
        bb_json_t *a = AT(before,i);
        if (!FIND(after,"table",TXT(a,"table"))) append(&s,"DROP TABLE \"%s\";\n",TXT(a,"table"));
    }
    for (size_t i = 0; i < SIZE(after); ++i) {
        bb_json_t *b = AT(after,i), *a = FIND(before,"table",TXT(b,"table"));
        const char *table = TXT(b,"table");
        if (!a) create_table(&s,b,table);
        else if (rebuild_needed(a,b)) rebuild(&s,a,b);
        else {
            bb_json_t *bf = GET(b,"fields");
            for (size_t j = 0; j < SIZE(bf); ++j) {
                bb_json_t *f = AT(bf,j);
                if (!FIND(GET(a,"fields"),"name",TXT(f,"name"))) {
                    append(&s,"ALTER TABLE \"%s\" ADD COLUMN ",table);
                    definition(&s,f); append(&s,";\n");
                }
            }
        }
    }
    for (size_t i = 0; i < SIZE(after); ++i) {
        bb_json_t *b = AT(after,i), *a = FIND(before,"table",TXT(b,"table"));
        bb_json_t *bi = GET(b,"indexes");
        for (size_t j = 0; j < SIZE(bi); ++j) {
            bb_json_t *idx = AT(bi,j), *old = FIND(GET(a,"indexes"),"name",TXT(idx,"name"));
            if (!a || rebuild_needed(a,b) || !old || !bb_json_equal(old,idx))
                create_index(&s,TXT(b,"table"),idx);
        }
    }
    if (s.failed) { free(s.data); return NULL; }
    return s.data;
}

int bb_schema_sql(bb_json_t *before, bb_json_t *after, const bb_schema_diff_t *diff,
                  int allow_destructive, char **up, char **down)
{
    *up = NULL; *down = NULL;
    int irreversible;
    if (preflight(before,after,diff,allow_destructive,&irreversible)) return -1;
    *up = emit(before,after);
    if (!*up) return -1;
    if (!irreversible) {
        *down = emit(after,before);
        if (!*down) { free(*up); *up = NULL; return -1; }
    }
    return 0;
}

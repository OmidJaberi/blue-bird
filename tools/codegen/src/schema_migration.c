#include "schema_migration.h"
#include "schema_diff.h"
#include "schema_sql.h"
#include "migration.h"
#ifdef BB_WITH_SQLITE
#include "drivers/sqlite_driver.h"
#include "runner.h"
#endif

#include <blue-bird/utils/dir.h>
#include <blue-bird/utils/platform.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HEADER "-- bb-codegen schema migration v1\n"
#define SNAPSHOT "-- snapshot: "
#define ROOT_HASH "root"
#define MIGRATION_NAME "schema"

static char *join(const char *a, const char *b)
{
    size_t x = strlen(a), y = strlen(b);
    if (x > SIZE_MAX - y - 2) return NULL;
    char *p = malloc(x + y + 2);
    if (p) {
        memcpy(p,a,x); p[x] = '/'; memcpy(p+x+1,b,y+1);
    }
    return p;
}

static int directory_exists(const char *path)
{
    char **names = NULL;
    size_t n = 0;
    int rc = bb_dir_list(path,&names,&n);
    bb_dir_list_free(names,n);
    return rc == 0;
}

static int load(const char *dir, bb_migration_set_t *out)
{
    char **paths = NULL;
    size_t n = 0;
    bb_migrate_err_t err;
    if (bb_migrate_collect_paths(dir,NULL,0,1,&paths,&n,&err) != 0) {
        fprintf(stderr,"bb-codegen: %s\n",err.msg);
        return -1;
    }
    int rc = bb_migrate_load_files((const char *const *)paths,n,out,&err);
    bb_migrate_paths_free(paths,n);
    if (rc) fprintf(stderr,"bb-codegen: %s\n",err.msg);
    return rc;
}

static int checksum_matches(const char *expected, const bb_migration_t *actual)
{
    char hash[BB_MIGRATE_CHECKSUM_LEN + 1];
    bb_migrate_checksum(expected,strlen(expected),hash);
    return strcmp(hash,actual->checksum) == 0;
}

static char *normalize_newlines(const char *s)
{
    char *p = malloc(strlen(s)+1);
    if (!p) return NULL;
    size_t n = 0;
    for (; *s; ++s) {
        if (*s == '\r' && s[1] == '\n') continue;
        p[n++] = *s;
    }
    p[n] = '\0';
    return p;
}

static bb_json_t *read_snapshot(const bb_migration_t *m)
{
    char *text = normalize_newlines(m->sql);
    if (!text) return NULL;
    bb_json_t *canonical = NULL;
    if (strncmp(text,HEADER,strlen(HEADER)) != 0) goto done;
    char *start = strstr(text,"\n" SNAPSHOT);
    if (!start) goto done;
    start += 1 + strlen(SNAPSHOT);
    char *end = strchr(start,'\n');
    if (!end) goto done;
    *end = '\0';
    bb_json_t *raw = bb_json_parse(start);
    if (raw) {
        bb_schema_snapshot_validate(raw,&canonical);
        bb_json_destroy(raw);
    }
done:
    free(text);
    return canonical;
}

static char *render_up(bb_json_t *snapshot, const char *previous,
                       const char *up, const char *down)
{
    char *json = NULL;
    int json_size;
    if (BB_FAILED(bb_json_serialize(snapshot,&json,&json_size))) return NULL;
    const char *rollback = down ? "see matching file in down/ (manual, transaction required)" :
        "IRREVERSIBLE: rollback may lose data or cannot restore prior values";
    /* A single JSON comment is safe even when strings contain apostrophes
     * or newlines: the JSON serializer escapes control characters. */
    if (strpbrk(json,"\r\n")) { free(json); return NULL; }
    #define UP_FORMAT HEADER "-- previous: %s\n" SNAPSHOT "%s\n-- rollback: %s\n%s"
    int n = snprintf(NULL,0,UP_FORMAT,previous,json,rollback,up);
    char *result = n < 0 ? NULL : malloc((size_t)n+1);
    if (result) snprintf(result,(size_t)n+1,UP_FORMAT,previous,json,rollback,up);
    #undef UP_FORMAT
    free(json);
    return result;
}

/* Verify every transition, not just the latest snapshot. The existing
 * migration checksum is chained through the generated comments, so edits,
 * gaps and reordering are rejected. Down scripts are separate from the
 * executable up directory, with matching versions/names and checksums. */
static int verify_history(const bb_migration_set_t *history, const bb_migration_set_t *downs,
                          bb_json_t **latest)
{
    *latest = bb_json_new_array();
    if (!*latest) return -1;
    size_t di = 0;
    for (size_t i = 0; i < history->count; ++i) {
        const bb_migration_t *m = &history->items[i];
        bb_json_t *next = NULL;
        bb_schema_diff_t diff = {0};
        char *up = NULL, *down = NULL, *expected = NULL;
        int valid = 0;
        if (m->version != (int64_t)i+1 || strcmp(m->name,MIGRATION_NAME)) goto done;
        next = read_snapshot(m);
        if (!next || bb_schema_diff(*latest,next,&diff) || !diff.count ||
            bb_schema_sql(*latest,next,&diff,1,&up,&down)) goto done;
        expected = render_up(next,i ? history->items[i-1].checksum : ROOT_HASH,up,down);
        if (!expected || !checksum_matches(expected,m)) goto done;
        if (down) {
            if (di >= downs->count || downs->items[di].version != m->version ||
                strcmp(downs->items[di].name,m->name) || !checksum_matches(down,&downs->items[di])) goto done;
            ++di;
        }
        valid = 1;
done:
        bb_schema_diff_free(&diff); free(up); free(down); free(expected);
        if (!valid) {
            if (next) bb_json_destroy(next);
            fprintf(stderr,"bb-codegen: history version %lld ('%s') is unmanaged, invalid, changed, or missing a matching down migration; restore committed files or use bb-migrate for hand-written history\n",
                (long long)m->version,m->name);
            return -1;
        }
        bb_json_destroy(*latest); *latest = next;
    }
    if (di != downs->count) {
        fprintf(stderr,"bb-codegen: unexpected/orphan down migration; restore the matching history\n");
        return -1;
    }
    return 0;
}

static int write_exclusive(const char *path, const char *data)
{
    /* C11 exclusive mode: never truncate an existing file, even if it was
     * created between history loading and writing. */
    FILE *f = fopen(path,"wbx");
    if (!f) {
        fprintf(stderr,"bb-codegen: cannot create '%s' (already exists or inaccessible): %s\n",path,strerror(errno));
        return -1;
    }
    size_t len = strlen(data);
    int ok = fwrite(data,1,len,f) == len;
    if (fclose(f) != 0) ok = 0;
    if (!ok) {
        fprintf(stderr,"bb-codegen: failed writing '%s'\n",path);
        remove(path);
        return -1;
    }
    return 0;
}

#ifdef BB_WITH_SQLITE
static int validate_sql(const bb_migration_set_t *history, const char *up, const char *down)
{
    bb_migrate_err_t err;
    bb_migrate_driver_t *db = bb_migrate_sqlite_open(":memory:",&err);
    if (!db) {
        fprintf(stderr,"bb-codegen: scratch SQLite: %s\n",err.msg); return -1;
    }
    int rc = -1;
    if (bb_migrate_up(db,history,NULL,NULL,NULL,NULL,&err)) {
        fprintf(stderr,"bb-codegen: scratch history replay failed: %s\n",err.msg);
        goto done;
    }
    if (db->api->begin(db) || db->api->exec(db,up) || db->api->commit(db)) {
        fprintf(stderr,"bb-codegen: generated up failed on scratch SQLite: %s\n",db->last_error);
        goto done;
    }
    if (down && (db->api->begin(db) || db->api->exec(db,down) || db->api->commit(db))) {
        fprintf(stderr,"bb-codegen: generated down failed on scratch SQLite: %s\n",db->last_error);
        goto done;
    }
    rc = 0;
done:
    bb_migrate_driver_close(db);
    return rc;
}
#endif

int bb_codegen_migrations_run(const bb_codegen_project_t *project, const char *dir,
                              int check_only, int allow_destructive)
{
    bb_migration_set_t history = {0}, downs = {0};
    bb_json_t *current = NULL, *latest = NULL;
    bb_schema_diff_t diff = {0};
    char *down_dir = NULL, *up = NULL, *down = NULL, *content = NULL;
    char *up_path = NULL, *down_path = NULL;
    int rc = 1;
    if (bb_schema_snapshot(project,&current)) goto done;
    /* check is read-only, even for a missing output directory. */
    if (!directory_exists(dir)) {
        if (check_only) {
            fprintf(stderr,"bb-codegen: migration drift: directory '%s' is missing or unreadable\n",dir);
            goto done;
        }
        bb_mkdir(dir);
        if (!directory_exists(dir)) {
            fprintf(stderr,"bb-codegen: cannot create/read migration directory '%s'\n",dir);
            goto done;
        }
    }
    down_dir = join(dir,"down");
    if (!down_dir || load(dir,&history)) goto done;
    /* Distinguish missing down/ from an unreadable/conflicting entry. */
    char **entries = NULL;
    size_t entry_count = 0;
    if (bb_dir_list(dir,&entries,&entry_count)) goto done;
    int has_down = 0;
    for (size_t i = 0; i < entry_count; ++i)
        if (strcmp(entries[i],"down") == 0) has_down = 1;
    bb_dir_list_free(entries,entry_count);
    if (has_down && load(down_dir,&downs)) goto done;
    if (verify_history(&history,&downs,&latest) || bb_schema_diff(latest,current,&diff)) goto done;
    if (!diff.count) {
        printf("bb-codegen: migrations up to date\n");
        rc = 0;
        goto done;
    }
    bb_schema_diff_print(&diff);
    if (bb_schema_sql(latest,current,&diff,check_only ? 1 : allow_destructive,&up,&down)) {
        fprintf(stderr,"bb-codegen: migration generation refused; no files written\n");
        goto done;
    }
    if (check_only) {
        fprintf(stderr,"bb-codegen: migration drift: generate the next migration (%s)\n",
            down ? "reversible if data satisfies the old constraints" : "irreversible");
        goto done;
    }
#ifdef BB_WITH_SQLITE
    if (validate_sql(&history,up,down)) goto done;
#endif
    /* bb-migrate owns the version and filename format. The buffer size is
     * bounded by that API's documented filename grammar, not by path size. */
    bb_migrate_err_t err;
    char filename[BB_MIGRATE_NAME_MAX + 64];
    int64_t version = bb_migrate_next_version(&history);
    if (bb_migrate_format_filename(&history,version,MIGRATION_NAME,filename,sizeof filename,&err)) {
        fprintf(stderr,"bb-codegen: cannot allocate migration version: %s\n",err.msg); goto done;
    }
    up_path = join(dir,filename);
    down_path = join(down_dir,filename);
    content = render_up(current,history.count ? history.items[history.count-1].checksum : ROOT_HASH,up,down);
    if (!up_path || !down_path || !content) goto done;
    if (down) {
        if (!has_down) bb_mkdir(down_dir);
        if (write_exclusive(down_path,down)) goto done;
    }
    /* The up file commits the transition. If it fails, remove only the
     * down file we created; never overwrite or remove another writer's file. */
    if (write_exclusive(up_path,content)) {
        if (down && remove(down_path))
            fprintf(stderr,"bb-codegen: could not remove orphan '%s'; remove it before retrying\n",down_path);
        goto done;
    }
    printf("bb-codegen: wrote %s (%s)\n",up_path,down ? "reversible" : "IRREVERSIBLE");
    if (down) printf("bb-codegen: wrote %s\n",down_path);
    rc = 0;
done:
    free(up); free(down); free(content); free(down_dir); free(up_path); free(down_path);
    bb_schema_diff_free(&diff);
    if (latest) bb_json_destroy(latest);
    if (current) bb_json_destroy(current);
    bb_migration_set_free(&history); bb_migration_set_free(&downs);
    return rc;
}

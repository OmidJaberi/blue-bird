#include "schema_diff.h"
#include "schema_sql.h"
#include <blue-bird/error/assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef BB_WITH_SQLITE
#include "drivers/sqlite_driver.h"
#endif

#define START "{\"version\":1,\"kind\":\"persist.schema\",\"name\":\"Item\",\"table\":\"items\",\"fields\":["
#define ID "{\"name\":\"id\",\"type\":\"int\",\"primary_key\":true}"
#define NAME "{\"name\":\"label\",\"type\":\"string\",\"size\":64}"
#define BASE "[" START ID "," NAME "]}]"
#define ADDED "[" START ID "," NAME ",{\"name\":\"score\",\"type\":\"int\",\"default\":3}]}]"
#define INDEXED "[" START ID "," NAME "],\"indexes\":[{\"name\":\"item_label\",\"fields\":[\"label\"],\"unique\":true}]}]"
#define CHANGED "[" START ID ",{\"name\":\"label\",\"type\":\"string\",\"size\":64,\"required\":true,\"unique\":true,\"default\":\"O'Reilly\",\"min_length\":1,\"max_length\":20}]}]"
#define TYPED "[" START ID ",{\"name\":\"label\",\"type\":\"int\",\"min\":-10,\"max\":100}]}]"
#define PK_CHANGED "[" START "{\"name\":\"id\",\"type\":\"int\"},{\"name\":\"label\",\"type\":\"string\",\"size\":64,\"primary_key\":true}]}]"
#define REMOVED "[" START ID "]}]"

static bb_json_t *snapshot(const char *text)
{
    char *copy = malloc(strlen(text)+1);
    BB_ASSERT(copy != NULL);
    strcpy(copy,text);
    bb_json_t *raw = bb_json_parse(copy), *result = NULL;
    free(copy);
    BB_ASSERT(raw != NULL);
    BB_ASSERT(bb_schema_snapshot_validate(raw,&result) == 0);
    bb_json_destroy(raw);
    return result;
}

static int sql(bb_json_t *a, bb_json_t *b, int allow, char **up, char **down)
{
    bb_schema_diff_t diff = {0};
    BB_ASSERT(bb_schema_diff(a,b,&diff) == 0);
    BB_ASSERT(diff.count > 0);
    int rc = bb_schema_sql(a,b,&diff,allow,up,down);
    bb_schema_diff_free(&diff);
    return rc;
}

#ifdef BB_WITH_SQLITE
static void exec_ok(bb_migrate_driver_t *db, const char *statement)
{
    int rc = db->api->exec(db,statement);
    if (rc) fprintf(stderr,"SQLite: %s\n",db->last_error);
    BB_ASSERT(rc == 0);
}

static void transaction(bb_migrate_driver_t *db, const char *statement, int success)
{
    BB_ASSERT(db->api->begin(db) == 0);
    int rc = db->api->exec(db,statement);
    if (success && rc) fprintf(stderr,"SQLite: %s\n",db->last_error);
    BB_ASSERT((rc == 0) == success);
    if (success) BB_ASSERT(db->api->commit(db) == 0);
    else BB_ASSERT(db->api->rollback(db) == 0);
}

/* CHECK makes the assertions work through the actual migration driver,
 * without relying on a separate backend or testing framework. */
static void assert_query(bb_migrate_driver_t *db, const char *expr)
{
    exec_ok(db,"CREATE TEMP TABLE test_assert(ok INTEGER NOT NULL CHECK(ok=1));");
    exec_ok(db,expr);
    exec_ok(db,"DROP TABLE test_assert;");
}
#endif

int main(void)
{
    bb_json_t *empty = snapshot("[]"), *base = snapshot(BASE), *added = snapshot(ADDED);
    bb_json_t *indexed = snapshot(INDEXED), *changed = snapshot(CHANGED), *typed = snapshot(TYPED);
    bb_json_t *pk = snapshot(PK_CHANGED), *removed = snapshot(REMOVED);
    char *up = NULL, *down = NULL, *initial = NULL;
    bb_schema_diff_t diff = {0};
    BB_ASSERT(bb_schema_diff(base,changed,&diff) == 0 && diff.count == 1);
    BB_ASSERT(diff.items[0].kind == BB_SCHEMA_FIELD_MODIFY);
    BB_ASSERT(!bb_schema_option_equal(diff.items[0].before,diff.items[0].after,"default"));
    BB_ASSERT(!bb_schema_option_equal(diff.items[0].before,diff.items[0].after,"required"));
    bb_schema_diff_free(&diff);

    bb_json_t *relationship = snapshot("[" START ID ","
        "{\"name\":\"label\",\"type\":\"string\",\"size\":64,"
        "\"references\":{\"schema\":\"Item\",\"field\":\"id\"}}]}]");
    BB_ASSERT(bb_schema_diff(base,relationship,&diff) == 0 && diff.count == 1);
    BB_ASSERT(!bb_schema_option_equal(diff.items[0].before,diff.items[0].after,"references"));
    bb_schema_diff_free(&diff);
    BB_ASSERT(sql(base,relationship,0,&up,&down) != 0 && !up && !down);
    bb_json_destroy(relationship);

    bb_json_t *index_changed = snapshot("[" START ID "," NAME
        "],\"indexes\":[{\"name\":\"item_label\",\"fields\":[\"label\",\"id\"]}]}]");
    BB_ASSERT(bb_schema_diff(indexed,index_changed,&diff) == 0 && diff.count == 1);
    BB_ASSERT(diff.items[0].kind == BB_SCHEMA_INDEX_MODIFY);
    bb_schema_diff_free(&diff);
    BB_ASSERT(sql(indexed,index_changed,0,&up,&down) == 0 && down);
    BB_ASSERT(strstr(up,"DROP INDEX") && strstr(up,"CREATE INDEX"));
    free(up); free(down); up = down = NULL;
    bb_json_destroy(index_changed);

    BB_ASSERT(sql(empty,base,0,&initial,&down) == 0 && !down);
    BB_ASSERT(strstr(initial,"CREATE TABLE \"items\"") != NULL);
    BB_ASSERT(sql(base,added,0,&up,&down) == 0 && !down);
    BB_ASSERT(strstr(up,"ADD COLUMN \"score\" INTEGER DEFAULT 3") != NULL);
#ifdef BB_WITH_SQLITE
    bb_migrate_err_t err;
    bb_migrate_driver_t *db = bb_migrate_sqlite_open(":memory:",&err);
    BB_ASSERT(db != NULL);
    transaction(db,initial,1);
    exec_ok(db,"INSERT INTO items VALUES(1,'42');");
    transaction(db,up,1);
    assert_query(db,"INSERT INTO test_assert SELECT count(*)=1 FROM items WHERE id=1 AND label='42' AND score=3;");
    bb_migrate_driver_close(db);
#endif
    free(up); up = NULL;

    BB_ASSERT(sql(base,removed,0,&up,&down) != 0 && !up && !down);
    BB_ASSERT(sql(base,removed,1,&up,&down) == 0 && !down);
    BB_ASSERT(strstr(up,"__bb_codegen_rebuild") != NULL);
#ifdef BB_WITH_SQLITE
    db = bb_migrate_sqlite_open(":memory:",&err);
    BB_ASSERT(db != NULL);
    transaction(db,initial,1);
    exec_ok(db,"INSERT INTO items VALUES(1,'keep'); CREATE INDEX external_idx ON items(label);");
    transaction(db,up,0); /* out-of-band index is protected */
    assert_query(db,"INSERT INTO test_assert SELECT count(*)=1 FROM items WHERE label='keep';");
    exec_ok(db,"DROP INDEX external_idx;");
    transaction(db,up,1);
    assert_query(db,"INSERT INTO test_assert SELECT count(*)=1 FROM items WHERE id=1;");
    bb_migrate_driver_close(db);
#endif
    free(up); up = NULL;

    BB_ASSERT(sql(base,indexed,0,&up,&down) == 0 && down);
    BB_ASSERT(strstr(up,"CREATE UNIQUE INDEX") && strstr(down,"DROP INDEX"));
#ifdef BB_WITH_SQLITE
    db = bb_migrate_sqlite_open(":memory:",&err);
    BB_ASSERT(db != NULL);
    transaction(db,initial,1);
    exec_ok(db,"INSERT INTO items VALUES(1,'keep');");
    transaction(db,up,1);
    BB_ASSERT(db->api->exec(db,"INSERT INTO items VALUES(2,'keep')") != 0);
    transaction(db,down,1);
    exec_ok(db,"INSERT INTO items VALUES(2,'keep');");
    bb_migrate_driver_close(db);
#endif
    free(up); free(down); up = down = NULL;

    BB_ASSERT(sql(base,changed,0,&up,&down) == 0 && down);
    BB_ASSERT(strstr(up,"DEFAULT 'O''Reilly'") && strstr(up,"NOT NULL") && strstr(up,"CHECK"));
    char *up2 = NULL, *down2 = NULL;
    BB_ASSERT(sql(base,changed,0,&up2,&down2) == 0);
    BB_ASSERT(!strcmp(up,up2) && !strcmp(down,down2));
    free(up2); free(down2);
#ifdef BB_WITH_SQLITE
    db = bb_migrate_sqlite_open(":memory:",&err);
    BB_ASSERT(db != NULL);
    transaction(db,initial,1);
    exec_ok(db,"INSERT INTO items VALUES(1,NULL);");
    transaction(db,up,0); /* tightening a constraint must not lose data */
    exec_ok(db,"UPDATE items SET label='valid';");
    transaction(db,up,1);
    exec_ok(db,"INSERT INTO items(id) VALUES(2);");
    assert_query(db,"INSERT INTO test_assert SELECT count(*)=1 FROM items WHERE id=2 AND label='O''Reilly';");
    BB_ASSERT(db->api->exec(db,"INSERT INTO items VALUES(3,'')") != 0);
    BB_ASSERT(db->api->exec(db,"INSERT INTO items VALUES(3,'valid')") != 0);
    transaction(db,down,1);
    exec_ok(db,"INSERT INTO items VALUES(3,NULL);");
    bb_migrate_driver_close(db);
#endif
    free(up); free(down); up = down = NULL;

    BB_ASSERT(sql(base,typed,0,&up,&down) != 0);
    BB_ASSERT(sql(base,typed,1,&up,&down) == 0 && !down);
#ifdef BB_WITH_SQLITE
    db = bb_migrate_sqlite_open(":memory:",&err);
    BB_ASSERT(db != NULL);
    transaction(db,initial,1);
    exec_ok(db,"INSERT INTO items VALUES(1,'oops');");
    transaction(db,up,0);
    assert_query(db,"INSERT INTO test_assert SELECT count(*)=1 FROM items WHERE label='oops';");
    exec_ok(db,"UPDATE items SET label='42';");
    transaction(db,up,1);
    assert_query(db,"INSERT INTO test_assert SELECT count(*)=1 FROM items WHERE typeof(label)='integer' AND label=42;");
    BB_ASSERT(db->api->exec(db,"INSERT INTO items VALUES(2,101)") != 0);
    bb_migrate_driver_close(db);
#endif
    free(up); up = NULL;

    BB_ASSERT(sql(base,pk,0,&up,&down) == 0 && down);
#ifdef BB_WITH_SQLITE
    db = bb_migrate_sqlite_open(":memory:",&err);
    BB_ASSERT(db != NULL);
    transaction(db,initial,1);
    exec_ok(db,"INSERT INTO items VALUES(1,'keep');");
    transaction(db,up,1);
    BB_ASSERT(db->api->exec(db,"INSERT INTO items VALUES(2,'keep')") != 0);
    transaction(db,down,1);
    exec_ok(db,"INSERT INTO items VALUES(2,'keep');");
    bb_migrate_driver_close(db);
#endif
    free(up); free(down); up = down = NULL;

    BB_ASSERT(sql(base,empty,0,&up,&down) != 0);
    BB_ASSERT(sql(base,empty,1,&up,&down) == 0 && !down);
    BB_ASSERT(strstr(up,"DROP TABLE \"items\"") != NULL);
    free(up); free(initial);
    bb_json_destroy(empty); bb_json_destroy(base); bb_json_destroy(added);
    bb_json_destroy(indexed); bb_json_destroy(changed); bb_json_destroy(typed);
    bb_json_destroy(pk); bb_json_destroy(removed);
    puts("All schema migration diff/SQL tests passed!");
    return 0;
}

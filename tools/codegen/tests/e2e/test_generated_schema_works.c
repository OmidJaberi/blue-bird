/* This is the real proof for the codegen tool: not "does the text look
 * plausible" but "does the generated .h/.c actually compile, link, and
 * behave like a correct bb_schema_t when driven through a real backend".
 *
 * The Task_schema.generated.h/.c this file includes are NOT hand-written
 * -- they're produced by a CMake custom command (see tests/CMakeLists.txt)
 * that runs the built bb-codegen binary against fixtures/task.schema.json
 * at build time, before this file is compiled.
 */

#include "Task_schema.generated.h"
#include "TaskResource_resource.generated.h"

#include <blue-bird/error/assert.h>
#include <blue-bird/persist/model/model_sqlite.h>
#include <blue-bird/persist/repo.h>

#include <stddef.h>
#include <stdio.h>
#include <string.h>

static void cleanup(const char *path)
{
    remove(path);
}

static void test_generated_struct_layout(void)
{
    printf("\tTesting generated struct/schema metadata is correct...\n");

    BB_ASSERT(Task_schema.field_count == 4);
    BB_ASSERT(Task_schema.primary_key_index == 0);
    BB_ASSERT(Task_schema.struct_size == sizeof(Task));
    BB_ASSERT(strcmp(Task_schema.name, "tasks") == 0);

    bb_field_t *id_field = bb_schema_find_field(&Task_schema, "id");
    BB_ASSERT(id_field != NULL);
    BB_ASSERT(id_field->type == BB_FIELD_UUID);
    BB_ASSERT(id_field->offset == offsetof(Task, id));
    BB_ASSERT(id_field->flags & BB_FIELD_PRIMARY_KEY);

    bb_field_t *name_field = bb_schema_find_field(&Task_schema, "name");
    BB_ASSERT(name_field != NULL);
    BB_ASSERT(name_field->type == BB_FIELD_STRING);
    BB_ASSERT(name_field->size == 64);
    BB_ASSERT(name_field->offset == offsetof(Task, name));
    BB_ASSERT(name_field->flags & BB_FIELD_REQUIRED);

    bb_field_t *status_field = bb_schema_find_field(&Task_schema, "status");
    BB_ASSERT(status_field != NULL);
    BB_ASSERT(status_field->flags == BB_FIELD_NONE);

    BB_ASSERT(bb_schema_validate(&Task_schema) == 0);

    Task initialized;
    Task_init(&initialized);
    BB_ASSERT(strcmp(initialized.status, "todo") == 0);
    BB_ASSERT(initialized.priority == 3);
    BB_ASSERT(Task_validate(&initialized) != 0); /* required name */
    strncpy(initialized.name, "Ship Stage 2", sizeof(initialized.name) - 1);
    BB_ASSERT(Task_validate(&initialized) == 0);
    initialized.priority = 9;
    BB_ASSERT(Task_validate(&initialized) != 0);

    bb_query_t query;
    bb_query_init(&query, &Task_schema);
    int minimum_priority = 2;
    BB_ASSERT(Task_query_where_priority(&query, BB_OP_GTE, &minimum_priority) == 0);
}

static void test_generated_schema_works_end_to_end(void)
{
    printf("\tTesting generated schema through a real SQLite repo...\n");

    const char *db_path = "codegen_e2e_task.db";
    cleanup(db_path);

    const bb_model_api_t *api = bb_model_sqlite_api();
    bb_model_handle_t *h = api->open(db_path);
    BB_ASSERT(h != NULL);

    Task_repo_t repo;
    Task_repo_init(&repo, api, h);

    Task t;
    Task_init(&t);
    strncpy(t.name, "Write the codegen tool", sizeof(t.name) - 1);
    strncpy(t.status, "in_progress", sizeof(t.status) - 1);
    /* The typed repository wrapper applies the schema's UUID auto-generation. */

    BB_ASSERT(Task_repo_insert(&repo, &t) == 0);

    Task out = {0};
    BB_ASSERT(Task_repo_find_by_pk(&repo, &out, t.id) == 0);
    BB_ASSERT(strcmp(out.name, "Write the codegen tool") == 0);
    BB_ASSERT(strcmp(out.status, "in_progress") == 0);

    strncpy(t.status, "done", sizeof(t.status) - 1);
    BB_ASSERT(TaskResource_repo_update(&repo, &t) == 0);

    memset(&out, 0, sizeof(out));
    BB_ASSERT(TaskResource_repo_get(&repo, &out, t.id) == 0);
    BB_ASSERT(strcmp(out.status, "done") == 0);

    void *raw_items = NULL;
    size_t item_count = 0;
    BB_ASSERT(TaskResource_repo_list(&repo, &raw_items, &item_count) == 0);
    BB_ASSERT(item_count == 1);
    BB_ASSERT(strcmp(((Task *)raw_items)[0].name, "Write the codegen tool") == 0);
    free(raw_items);

    Task created;
    Task_init(&created);
    strncpy(created.name, "Created through resource adapter", sizeof(created.name) - 1);
    BB_ASSERT(TaskResource_repo_create(&repo, &created) == 0);
    BB_ASSERT(TaskResource_repo_delete(&repo, created.id) == 0);
    BB_ASSERT(TaskResource_repo_get(&repo, &out, created.id) != 0);

    api->close(h);
    cleanup(db_path);
}

int main(void)
{
    printf("Running codegen end-to-end test (generated schema vs. real SQLite)...\n");

    test_generated_struct_layout();
    test_generated_schema_works_end_to_end();

    printf("All codegen end-to-end tests passed!\n");
    return 0;
}

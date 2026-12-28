#include "ir.h"
#include <blue-bird/error/assert.h>
#include <stdio.h>
#include <string.h>

static void write_file(const char *path, const char *body)
{
    FILE *f = fopen(path, "wb");
    BB_ASSERT(f != NULL);
    fwrite(body, 1, strlen(body), f);
    fclose(f);
}

static void test_resolves_schema_references(void)
{
    write_file("ir_org.json",
        "{\"version\":1,\"kind\":\"persist.schema\",\"name\":\"Organization\",\"fields\":[{\"name\":\"id\",\"type\":\"uuid\"}]}");
    write_file("ir_user.json",
        "{\"version\":1,\"kind\":\"persist.schema\",\"name\":\"User\",\"fields\":[{\"name\":\"organization_id\",\"type\":\"uuid\",\"references\":{\"schema\":\"Organization\",\"field\":\"id\"}}]}");
    const char *paths[] = { "ir_user.json", "ir_org.json" };
    bb_codegen_project_t *p = NULL;
    BB_ASSERT(bb_codegen_project_load(paths, 2, &p) == 0);
    BB_ASSERT(p != NULL && p->count == 2);
    BB_ASSERT(p->manifests[0].dependency_count == 1);
    BB_ASSERT(p->manifests[0].dependencies[0] == 1);
    bb_codegen_project_destroy(p);
}

static void test_resolves_web_resource_schema_reference(void)
{
    write_file("ir_resource_schema.json",
        "{\"version\":1,\"kind\":\"persist.schema\",\"name\":\"Task\"}");
    write_file("ir_resource.json",
        "{\"version\":1,\"kind\":\"web.resource\",\"name\":\"TaskResource\",\"schema\":\"Task\",\"path\":\"/api/tasks\"}");
    const char *paths[] = { "ir_resource.json", "ir_resource_schema.json" };
    bb_codegen_project_t *p = NULL;
    BB_ASSERT(bb_codegen_project_load(paths, 2, &p) == 0);
    BB_ASSERT(p != NULL && p->manifests[0].dependency_count == 1);
    BB_ASSERT(p->manifests[0].dependencies[0] == 1);
    bb_codegen_project_destroy(p);
}

static void test_rejects_unresolved_reference(void)
{
    write_file("ir_bad.json",
        "{\"version\":1,\"kind\":\"persist.schema\",\"name\":\"UserBad\",\"fields\":[{\"name\":\"org_id\",\"type\":\"uuid\",\"references\":{\"schema\":\"Missing\",\"field\":\"id\"}}]}");
    const char *paths[] = { "ir_bad.json" };
    bb_codegen_project_t *p = NULL;
    BB_ASSERT(bb_codegen_project_load(paths, 1, &p) != 0);
    BB_ASSERT(p == NULL);
}

static void test_rejects_duplicate_manifest_names(void)
{
    write_file("ir_dup_a.json", "{\"version\":1,\"kind\":\"persist.schema\",\"name\":\"Duplicate\"}");
    write_file("ir_dup_b.json", "{\"version\":1,\"kind\":\"persist.schema\",\"name\":\"Duplicate\"}");
    const char *paths[] = { "ir_dup_a.json", "ir_dup_b.json" };
    bb_codegen_project_t *p = NULL;
    BB_ASSERT(bb_codegen_project_load(paths, 2, &p) != 0);
    BB_ASSERT(p == NULL);
}

int main(void)
{
    test_resolves_schema_references();
    test_resolves_web_resource_schema_reference();
    test_rejects_unresolved_reference();
    test_rejects_duplicate_manifest_names();
    puts("All codegen IR tests passed!");
    return 0;
}

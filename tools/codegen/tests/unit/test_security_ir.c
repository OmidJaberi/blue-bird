#include "ir.h"
#include "generators/web_resource.h"
#include "generators/security_policy.h"

#include <blue-bird/error/assert.h>
#include <stdio.h>
#include <string.h>

static void write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    BB_ASSERT(f && fwrite(text, 1, strlen(text), f) == strlen(text));
    BB_ASSERT(fclose(f) == 0);
}

int main(void)
{
    write_text("security_ir_schema.json", "{\"version\":1,\"kind\":\"persist.schema\",\"name\":\"Task\"}");
    write_text("security_ir_resource.json",
        "{\"version\":1,\"kind\":\"web.resource\",\"name\":\"Tasks\",\"schema\":\"Task\","
        "\"path\":\"/tasks\",\"security_policy\":\"Policy\"}");
    write_text("security_ir_policy.json",
        "{\"version\":1,\"kind\":\"security.policy\",\"name\":\"Policy\","
        "\"roles\":[{\"name\":\"admin\",\"permissions\":[\"change\"]}],"
        "\"permissions\":[\"change\"],\"rules\":["
        "{\"resource\":\"Tasks\",\"access\":\"authenticated\"},"
        "{\"resource\":\"Tasks\",\"operation\":\"get\",\"access\":\"public\"},"
        "{\"resource\":\"Tasks\",\"operation\":\"update\",\"access\":\"permission\",\"permission\":\"change\"},"
        "{\"resource\":\"Tasks\",\"operation\":\"delete\",\"access\":\"deny\"}]}");
    const char *paths[] = {"security_ir_resource.json", "security_ir_policy.json", "security_ir_schema.json"};
    bb_codegen_project_t *p = NULL;
    BB_ASSERT(bb_codegen_project_load(paths, 3, &p) == 0);
    bb_codegen_ir_manifest_t *r = &p->manifests[0];
    BB_ASSERT(r->dependency_count == 2 && r->dependencies[0] == 2 && r->dependencies[1] == 1);
    BB_ASSERT(r->resource_policy && r->resource_policy == p->manifests[1].policy);
    BB_ASSERT(r->resource_policy->roles[0].permissions[0] == 0);
    BB_ASSERT(r->access[BB_WEB_LIST].mode == BB_ACCESS_AUTHENTICATED);
    BB_ASSERT(r->access[BB_WEB_CREATE].mode == BB_ACCESS_AUTHENTICATED);
    BB_ASSERT(r->access[BB_WEB_GET].mode == BB_ACCESS_PUBLIC);
    BB_ASSERT(r->access[BB_WEB_UPDATE].mode == BB_ACCESS_PERMISSION && r->access[BB_WEB_UPDATE].target == 0);
    BB_ASSERT(r->access[BB_WEB_DELETE].mode == BB_ACCESS_DENY);

    /* Legacy direct APIs cannot accidentally emit unguarded resource code. */
    BB_ASSERT(bb_codegen_web_resource_generator.generate(r->manifest, r->path, "must_not_generate") != 0);
    BB_ASSERT(bb_codegen_web_resource_check_project(r->manifest, p->manifests[2].manifest, r->path, "must_not_generate") != 0);
    BB_ASSERT(bb_codegen_register_generator("security.policy", &bb_codegen_security_policy_generator) == 0);
    BB_ASSERT(bb_codegen_run(paths[1], "must_not_generate", 0) != 0);
    bb_codegen_project_destroy(p);
    puts("Security IR test passed");
    return 0;
}

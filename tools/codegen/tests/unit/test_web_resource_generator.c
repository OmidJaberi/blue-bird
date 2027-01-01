#include "generators/web_resource.h"
#include <blue-bird/error/assert.h>
#include <blue-bird/utils/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *read_all(const char *path)
{
    FILE *f=fopen(path,"rb"); BB_ASSERT(f!=NULL);
    BB_ASSERT(fseek(f,0,SEEK_END)==0); long n=ftell(f); BB_ASSERT(n>=0); rewind(f);
    char *p=(char*)malloc((size_t)n+1); BB_ASSERT(p!=NULL);
    size_t got=fread(p,1,(size_t)n,f); fclose(f); BB_ASSERT(got==(size_t)n); p[got]=0; return p;
}
static bb_json_t *resource_manifest(void)
{
    return BB_JSON(OBJ(
        KEY("version",INTV(1)), KEY("kind",TEXTV("web.resource")),
        KEY("name",TEXTV("TaskResource")), KEY("schema",TEXTV("Task")),
        KEY("path",TEXTV("/api/tasks")),
        KEY("operations",ARR(TEXTV("list"),TEXTV("create"),TEXTV("get"),TEXTV("update"),TEXTV("delete")))
    ));
}
static void test_generate_and_check(void)
{
    bb_json_t *m=resource_manifest();
    BB_ASSERT(bb_codegen_web_resource_generator.generate(m,"task.resource.json","test_web_resource_out")==0);
    BB_ASSERT(bb_codegen_web_resource_generator.check(m,"task.resource.json","test_web_resource_out")==0);
    char *h=read_all("test_web_resource_out/TaskResource_resource.generated.h");
    char *c=read_all("test_web_resource_out/TaskResource_resource.generated.c");
    char *o=read_all("test_web_resource_out/TaskResource.openapi.generated.json");
    BB_ASSERT(strstr(h,"TaskResource_list_handler")!=NULL);
    BB_ASSERT(strstr(h,"#include \"Task_schema.generated.h\"")!=NULL);
    BB_ASSERT(strstr(h,"TaskResource_repo_list")!=NULL);
    BB_ASSERT(strstr(h,"TaskResource_repo_create")!=NULL);
    BB_ASSERT(strstr(h,"TaskResource_repo_get")!=NULL);
    BB_ASSERT(strstr(h,"TaskResource_repo_update")!=NULL);
    BB_ASSERT(strstr(h,"TaskResource_repo_delete")!=NULL);
    BB_ASSERT(strstr(c,"bb_server_add_route(server, \"POST\", \"/api/tasks\"")!=NULL);
    BB_ASSERT(strstr(c,"/api/tasks/:id")!=NULL);
    BB_ASSERT(strstr(o,"/api/tasks/{id}")!=NULL);
    BB_ASSERT(strstr(o,"\"openapi\": \"3.0.3\"")!=NULL);
    BB_ASSERT(strstr(o,"TaskResource_delete")!=NULL);
    free(h);free(c);free(o);bb_json_destroy(m);
}

static bb_json_t *task_schema_manifest(void)
{
    return BB_JSON(OBJ(
        KEY("version", INTV(1)), KEY("kind", TEXTV("persist.schema")),
        KEY("name", TEXTV("Task")), KEY("table", TEXTV("tasks")),
        KEY("fields", ARR(
            OBJ(KEY("name", TEXTV("id")), KEY("type", TEXTV("uuid")), KEY("primary_key", BOOLV(1)), KEY("auto_generate", BOOLV(1))),
            OBJ(KEY("name", TEXTV("name")), KEY("type", TEXTV("string")), KEY("size", INTV(64)), KEY("required", BOOLV(1)), KEY("min_length", INTV(3)), KEY("max_length", INTV(63))),
            OBJ(KEY("name", TEXTV("status")), KEY("type", TEXTV("string")), KEY("size", INTV(24)), KEY("default", TEXTV("todo"))),
            OBJ(KEY("name", TEXTV("priority")), KEY("type", TEXTV("int")), KEY("min", INTV(1)), KEY("max", INTV(5)))
        ))
    ));
}

static void test_schema_aware_openapi(void)
{
    bb_json_t *m = resource_manifest();
    bb_json_t *schema = task_schema_manifest();
    BB_ASSERT(bb_codegen_web_resource_generate_project(m, schema, "task.resource.json", "test_web_resource_schema_out") == 0);
    char *o = read_all("test_web_resource_schema_out/TaskResource.openapi.generated.json");
    BB_ASSERT(strstr(o, "TaskCreate") != NULL);
    BB_ASSERT(strstr(o, "TaskUpdate") != NULL);
    BB_ASSERT(strstr(o, "minLength\": 3") != NULL);
    BB_ASSERT(strstr(o, "maximum\": 5") != NULL);
    BB_ASSERT(strstr(o, "default\": \"todo\"") != NULL);
    BB_ASSERT(strstr(o, "format\": \"uuid\"") != NULL);
    BB_ASSERT(strstr(o, "\"required\": [\"name\"]") != NULL);
    BB_ASSERT(strstr(o, "TaskResource_update") != NULL);
    char *update = strstr(o, "\"TaskUpdate\"");
    BB_ASSERT(update != NULL);
    BB_ASSERT(strstr(update, "\"required\"") == NULL);
    BB_ASSERT(strstr(o, "\"204\"") != NULL);
    free(o);
    bb_json_destroy(schema);
    bb_json_destroy(m);
}

static void test_rejects_unsafe_path(void)
{
    bb_json_t *m=resource_manifest();
    bb_json_t *p=bb_json_new_text("/api/tasks;rm");
    BB_ASSERT(p!=NULL);
    BB_ASSERT(!BB_FAILED(bb_json_object_set_value(m,"path",p)));
    BB_ASSERT(bb_codegen_web_resource_generator.generate(m,"bad.resource.json","test_web_resource_bad")!=0);
    bb_json_destroy(m);
}
int main(void)
{
    puts("Running web resource generator tests...");
    test_generate_and_check();
    test_schema_aware_openapi();
    test_rejects_unsafe_path();
    puts("All web resource generator tests passed!");
    return 0;
}
